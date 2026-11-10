#pragma once

#include "lumin/redis/client.hpp"

#include <chrono>
#include <mutex>
#include <unordered_map>

namespace lumin::redis {

class InMemoryClient final : public Client {
 public:
    bool get(std::string_view key, std::string& value) override;
    bool set(std::string_view key, std::string_view value) override;
    bool del(std::string_view key) override;
    bool exists(std::string_view key) override;
    bool incr(std::string_view key, std::int64_t delta, std::int64_t& value) override;
    bool expire(std::string_view key, std::int64_t seconds) override;
    std::int64_t ttl(std::string_view key) override;
    std::vector<std::pair<std::string, std::string>> scan(std::string_view prefix) override;
    bool hget(std::string_view key, std::string_view field, std::string& value) override;
    bool hset(std::string_view key, std::string_view field, std::string_view value) override;
    bool hdel(std::string_view key, std::string_view field) override;
    bool hexists(std::string_view key, std::string_view field) override;
    bool hgetall(std::string_view key, std::vector<std::pair<std::string, std::string>>& values) override;
    bool hincrby(std::string_view key, std::string_view field, std::int64_t delta, std::int64_t& value) override;

 private:
    struct Entry {
        std::string value;
        std::chrono::steady_clock::time_point expiry{};
    };
    bool alive(Entry& entry) const;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, Entry> values_;
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> hashes_;
};

}  // namespace lumin::redis
