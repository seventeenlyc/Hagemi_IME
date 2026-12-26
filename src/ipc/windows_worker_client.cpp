#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "ipc/windows_worker_client.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <sstream>
#include <utility>

namespace hagemi::ipc {
namespace {
class Handle {
    HANDLE value_{nullptr};
public:
    Handle() = default;
    explicit Handle(HANDLE h) : value_(h) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE get() const { return value_; }
    HANDLE* put() { reset(); return &value_; }
    explicit operator bool() const { return value_ && value_ != INVALID_HANDLE_VALUE; }
    void reset(HANDLE h = nullptr) {
        if (*this) CloseHandle(value_);
        value_ = h;
    }
};
class AttrList {
    std::vector<unsigned char> storage_;
public:
    LPPROC_THREAD_ATTRIBUTE_LIST raw = nullptr;
    AttrList() {
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (!bytes) return;
        storage_.resize(bytes);
        auto candidate = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if (InitializeProcThreadAttributeList(candidate, 1, 0, &bytes)) raw = candidate;
    }
    ~AttrList() { if (raw) DeleteProcThreadAttributeList(raw); }
};
bool pipe_pair(Handle& parent, Handle& child, bool parent_reads) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    if (!(parent_reads ? CreatePipe(parent.put(), child.put(), &sa, 4096)
                       : CreatePipe(child.put(), parent.put(), &sa, 4096))) return false;
    return SetHandleInformation(parent.get(), HANDLE_FLAG_INHERIT, 0) != FALSE;
}
bool pinyin_ok(const std::string& s) {
    return !s.empty() && s.size() <= 64 &&
        std::all_of(s.begin(), s.end(), [](unsigned char c) { return c >= 'a' && c <= 'z'; });
}
int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
std::optional<std::string> decode_hex(const std::string& s) {
    if (s.empty() || s.size() > 512 || s.size() % 2) return std::nullopt;
    std::string out;
    for (std::size_t i = 0; i < s.size(); i += 2) {
        const int hi = hex_digit(s[i]), lo = hex_digit(s[i + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        const auto c = static_cast<unsigned char>(hi * 16 + lo);
        if (c < 0x20 || c == 0x7f) return std::nullopt;
        out.push_back(static_cast<char>(c));
    }
    // Strict UTF-8 validity before rendering or handing to host text conversion.
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, out.data(),
                             static_cast<int>(out.size()), nullptr, 0)) return std::nullopt;
    return out;
}
}
WindowsWorkerClient::WindowsWorkerClient(std::filesystem::path exe) : exe_(std::move(exe)) {
    thread_ = std::thread([this] { run(); });
}
WindowsWorkerClient::~WindowsWorkerClient() {
    stopping_.store(true);
    serial_.fetch_add(1);
    cv_.notify_all();
    if (thread_.joinable()) thread_.join(); // outside IME event callback
}
void WindowsWorkerClient::cancel() noexcept {
    serial_.fetch_add(1);
}
bool WindowsWorkerClient::try_submit(std::uint64_t seq, std::uint64_t epoch,
                                     const std::string& pinyin,
                                     const ai::InputPrivacyContext& context, bool enabled) {
    // Reject before copying potentially sensitive text to the worker queue.
    if (!enabled || context.should_block_ai() || !pinyin_ok(pinyin)) {
        cancel();
        return false;
    }
    const auto generation = serial_.fetch_add(1) + 1;
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || stopping_.load()) return false;
    pending_ = Job{generation, seq, epoch, pinyin};
    ready_.reset();
    lock.unlock();
    cv_.notify_one();
    return true;
}
std::optional<WindowsWorkerClient::Result> WindowsWorkerClient::try_take() {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) return std::nullopt;
    if (ready_serial_ != serial_.load()) ready_.reset();
    auto result = std::move(ready_);
    ready_.reset();
    return result;
}
void WindowsWorkerClient::run() {
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return stopping_.load() || pending_.has_value(); });
            if (stopping_.load()) return;
            job = std::move(*pending_);
            pending_.reset();
        }
        if (serial_.load() != job.serial) continue;
        auto result = run_one(job);
        if (!result || serial_.load() != job.serial || stopping_.load()) continue;
        {
            std::unique_lock lock(mutex_);
            if (serial_.load() == job.serial) {
                ready_serial_ = job.serial;
                ready_ = std::move(result);
            }
        }
    }
}
std::optional<WindowsWorkerClient::Result> WindowsWorkerClient::run_one(const Job& job) {
    try {
        if (!exe_.is_absolute() || !std::filesystem::is_regular_file(exe_)) return std::nullopt;
        Handle input, child_input, output, child_output;
        if (!pipe_pair(input, child_input, false) || !pipe_pair(output, child_output, true))
            return std::nullopt;
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        Handle child_error(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!child_error) return std::nullopt;
        AttrList attributes;
        std::array<HANDLE, 3> inherited{child_input.get(), child_output.get(), child_error.get()};
        if (!attributes.raw ||
            !UpdateProcThreadAttribute(attributes.raw, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                      inherited.data(), sizeof(inherited), nullptr, nullptr)) return std::nullopt;
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = child_input.get();
        si.StartupInfo.hStdOutput = child_output.get();
        si.StartupInfo.hStdError = child_error.get();
        si.lpAttributeList = attributes.raw;
        PROCESS_INFORMATION pi{};
        std::wstring cmd = L"\"" + exe_.wstring() + L"\"";
        if (!CreateProcessW(exe_.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                            EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                            nullptr, exe_.parent_path().c_str(), &si.StartupInfo, &pi))
            return std::nullopt;
        Handle process(pi.hProcess), primary_thread(pi.hThread);
        child_input.reset(); child_output.reset(); child_error.reset();
        // Child is an app-owned mock executable in the package. Never search PATH.
        const std::string id = "r" + std::to_string(job.serial);
        const std::string header = id + " " + std::to_string(job.seq) + " " + std::to_string(job.epoch);
        const std::string request = "S " + header + " public " + job.pinyin + "\n";
        DWORD written = 0;
        bool ok = serial_.load() == job.serial && !stopping_.load() && WriteFile(input.get(), request.data(), static_cast<DWORD>(request.size()), &written, nullptr)
                  && written == request.size();
        input.reset(); // signal EOF; worker exits after this one request
        std::string response;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        while (ok && std::chrono::steady_clock::now() < deadline &&
               serial_.load() == job.serial && !stopping_.load()) {
            DWORD available = 0;
            if (!PeekNamedPipe(output.get(), nullptr, 0, nullptr, &available, nullptr)) break;
            if (available) {
                char buf[1024]; DWORD received = 0;
                if (!ReadFile(output.get(), buf, std::min<DWORD>(available, sizeof(buf)), &received, nullptr)) break;
                response.append(buf, received);
                if (response.size() > 8192) { ok = false; break; }
                if (response.find('\n') != std::string::npos) break;
            } else {
                if (WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        if (WaitForSingleObject(process.get(), 20) != WAIT_OBJECT_0) {
            TerminateProcess(process.get(), 1); // only the just-created app-owned process
            WaitForSingleObject(process.get(), 50);
        }
        if (!ok || serial_.load() != job.serial || stopping_.load()) return std::nullopt;
        const std::string prefix = "OK " + header + " ";
        if (!response.starts_with(prefix) || response.empty() || response.back() != '\n' ||
            response.find('\n') != response.size() - 1) return std::nullopt;
        response.pop_back();
        if (!response.empty() && response.back() == '\r') response.pop_back();
        std::istringstream in(response.substr(prefix.size()));
        std::string field;
        if (!std::getline(in, field, '\t') || field.size() != 1 ||
            field.front() < '0' || field.front() > '8') return std::nullopt;
        const std::size_t count = static_cast<std::size_t>(field.front() - '0');
        Result result{job.seq, job.epoch, {}};
        for (std::size_t i = 0; i < count; ++i) {
            if (!std::getline(in, field, '\t')) return std::nullopt;
            auto text = decode_hex(field);
            if (!text) return std::nullopt;
            result.candidates.push_back(std::move(*text));
        }
        if (std::getline(in, field, '\t')) return std::nullopt;
        return result;
    } catch (...) { return std::nullopt; }
}
}
#endif
