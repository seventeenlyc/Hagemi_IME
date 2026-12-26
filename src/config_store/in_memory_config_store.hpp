#pragma once

#include "config_store_types.hpp"

#include <mutex>
#include <string>
#include <unordered_map>

namespace hagemi::config_store {

// Thread-safe in-memory implementation for offline testing and isolated CI.
// Never touches OS credential stores or real user configurations.
class InMemoryConfigStore final : public IConfigStore {
public:
    InMemoryConfigStore() = default;

    InMemoryConfigStore(const InMemoryConfigStore&) = delete;
    InMemoryConfigStore& operator=(const InMemoryConfigStore&) = delete;

    ~InMemoryConfigStore() override {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& kv : entries_) {
            kv.second.clear();
        }
        entries_.clear();
    }

    ConfigOpResult write(const ConfigKey& key, const SecretBuffer& value) override {
        std::string target;
        if (!build_namespaced_target(key, target) || !is_valid_value(value)) {
            return {StoreStatus::InvalidInput, 0};
        }
        SecretBuffer copy;
        if (!SecretBuffer::try_from_bytes(value.data(), value.size(), copy)) {
            return {StoreStatus::BackendError, 0};
        }
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries_.find(target);
        if (it != entries_.end()) {
            // Explicitly wipe previous value before overwrite.
            it->second.clear();
            it->second = std::move(copy);
        } else {
            entries_.emplace(std::move(target), std::move(copy));
        }
        return {StoreStatus::Ok, 0};
    }

    ConfigReadResult read(const ConfigKey& key) const override {
        ConfigReadResult res;
        std::string target;
        if (!build_namespaced_target(key, target)) {
            res.status = StoreStatus::InvalidInput;
            return res;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries_.find(target);
        if (it == entries_.end()) {
            res.status = StoreStatus::NotFound;
            return res;
        }
        if (!is_valid_value(it->second) || !SecretBuffer::try_from_bytes(it->second.data(), it->second.size(), res.value)) {
            res.status = StoreStatus::BackendError;
            return res;
        }
        res.status = StoreStatus::Ok;
        return res;
    }

    ConfigOpResult remove(const ConfigKey& key) override {
        std::string target;
        if (!build_namespaced_target(key, target)) {
            return {StoreStatus::InvalidInput, 0};
        }
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries_.find(target);
        if (it != entries_.end()) {
            it->second.clear();
            entries_.erase(it);
        }
        // Idempotent delete: absent key still returns Ok.
        return {StoreStatus::Ok, 0};
    }

    ConfigStatusResult query_status(const ConfigKey& key) const override {
        std::string target;
        if (!build_namespaced_target(key, target)) {
            return {StoreStatus::InvalidInput, false, 0};
        }
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = entries_.find(target);
        if (it == entries_.end()) {
            return {StoreStatus::Ok, false, 0};
        }
        if (!is_valid_value(it->second)) {
            return {StoreStatus::BackendError, false, 0};
        }
        return {StoreStatus::Ok, true, 0};
    }

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, SecretBuffer> entries_;
};

} // namespace hagemi::config_store
