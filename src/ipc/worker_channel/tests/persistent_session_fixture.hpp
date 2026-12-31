#pragma once

// Test-only controller protocol. The sole authenticated parent is trusted to
// assert synthetic focus and initiate reloads. Production must establish
// separate trusted roles, not reuse these controller verbs for arbitrary IPC.
#include "ai_worker/provider_runtime_fixture.hpp"

#include <charconv>
#include <sstream>
#include <stdexcept>

namespace hagemi::ipc::worker_channel::test {
namespace ai = hagemi::ai;
namespace pr = hagemi::provider_runtime;
namespace pw = hagemi::provider_wire;
namespace cs = hagemi::config_store;
namespace as = hagemi::app_settings;

inline std::shared_ptr<cs::InMemoryConfigStore> synthetic_credentials() {
    auto store = std::make_shared<cs::InMemoryConfigStore>();
    const auto seed = [&](const char* provider, const char* key) {
        auto secret = cs::SecretBuffer::from_string(key);
        if (store->write({provider, "api_key"}, secret).status != cs::StoreStatus::Ok)
            throw std::runtime_error("synthetic store failure");
    };
    seed("openai", ai::fixture::kOpenAiFixtureKey);
    seed("gemini", ai::fixture::kGeminiFixtureKey);
    return store;
}

inline bool parse_id(const std::string& s, std::uint64_t& n) {
    if (s.empty() || s.size() > 20) return false;
    const auto parsed = std::from_chars(s.data(), s.data() + s.size(), n);
    return parsed.ec == std::errc{} && parsed.ptr == s.data() + s.size() && n > 0;
}

class PersistentFixture {
public:
    explicit PersistentFixture(const std::filesystem::path& root)
        : settings_(root, root / "settings.cfg"),
          session_(settings_, synthetic_credentials(), std::make_shared<ai::fixture::RealWire>(),
                   std::make_shared<ai::fixture::FixtureTransport>(&calls_)) {}

    std::string handle(const std::string& request) {
        // Test-only commands are bounded separately from the transport.
        if (request.empty() || request.size() > 256 ||
            request.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_ -")
                != std::string::npos) return "ERR protocol";
        if (request == "RELOAD") {
            switch (session_.reload()) {
                case ai::WorkerReloadStatus::Applied: return "APPLIED";
                case ai::WorkerReloadStatus::Disabled: return "DISABLED";
                case ai::WorkerReloadStatus::SettingsUnavailable: return "SETTINGS_UNAVAILABLE";
                case ai::WorkerReloadStatus::InvalidConfig: return "INVALID_CONFIG";
                case ai::WorkerReloadStatus::RuntimeRejected: return "RUNTIME_REJECTED";
                case ai::WorkerReloadStatus::InternalError: return "INTERNAL_ERROR";
            }
            return "ERR unknown reload status";
        }
        if (request == "FOCUS")
            return session_.update_host_context({1, 1, true, pw::ContextAuthState::AuthorizedMinimal})
                ? "FOCUS OK" : "FOCUS ERR";
        if (request == "INVALIDATE") { session_.invalidate_host_context(); return "INVALIDATED"; }
        if (request == "CALLS") return std::to_string(calls_);
        if (request == "STAMP") {
            const auto view = session_.current_view();
            if (!view.enabled || !view.stamp.complete()) return "OFF";
            return std::to_string(view.stamp.instance_id) + " " +
                std::to_string(view.stamp.config_generation) + " " +
                std::to_string(view.stamp.context_generation);
        }
        std::istringstream input(request);
        std::string verb, instance, generation, context, session, revision, sequence, id, pinyin, extra;
        ai::WorkerSuggestionRequest parsed;
        if (!(input >> verb >> instance >> generation >> context >> session >> revision >>
              sequence >> id >> pinyin) || input >> extra || verb != "S" ||
            !parse_id(instance, parsed.stamp.instance_id) ||
            !parse_id(generation, parsed.stamp.config_generation) ||
            !parse_id(context, parsed.stamp.context_generation) ||
            !parse_id(session, parsed.session_id) || !parse_id(revision, parsed.revision_id) ||
            !parse_id(sequence, parsed.request_seq)) return "ERR protocol";
        parsed.request_id = id;
        parsed.pinyin = pinyin;
        const auto result = session_.execute(parsed);
        if (!result.ok) return "ERR " + result.error_category;
        if (!session_.can_display_result(result, pr::detail::steady_now_ms())) return "ERR late";
        std::string response = "OK " + std::to_string(result.candidates.size());
        for (const auto& candidate : result.candidates) response += "\t" + candidate;
        return response;
    }

private:
    as::AppSettingsStore settings_;
    unsigned calls_ = 0;
    ai::ProviderWorkerSession session_;
};
} // namespace hagemi::ipc::worker_channel::test
