#include "lumin/redis/in_memory_client.hpp"

#include <cstdlib>

namespace lumin::redis {

bool InMemoryClient::alive(Entry& entry) const
{
    if (entry.expiry.time_since_epoch().count() == 0) return true;
    if (std::chrono::steady_clock::now() < entry.expiry) return true;
    entry.value.clear();
    entry.expiry = {};
    return false;
}

bool InMemoryClient::get(std::string_view key, std::string& value)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = values_.find(std::string(key));
    if (it == values_.end() || !alive(it->second)) return false;
    value = it->second.value;
    return true;
}

bool InMemoryClient::set(std::string_view key, std::string_view value)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto& entry = values_[std::string(key)];
    entry.value = value;
    entry.expiry = {};
    return true;
}

bool InMemoryClient::del(std::string_view key)
{
    std::lock_guard<std::mutex> lock(mutex_);
    return values_.erase(std::string(key)) != 0;
}

bool InMemoryClient::exists(std::string_view key)
{
    std::string value;
    return get(key, value);
}

bool InMemoryClient::incr(std::string_view key, std::int64_t delta, std::int64_t& value)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto& entry = values_[std::string(key)];
    if (!alive(entry) || entry.value.empty()) entry.value = "0";
    char* end = nullptr;
    const auto current = std::strtoll(entry.value.c_str(), &end, 10);
    if (end == entry.value.c_str() || *end != '\0') return false;
    value = current + delta;
    entry.value = std::to_string(value);
    return true;
}

bool InMemoryClient::expire(std::string_view key, std::int64_t seconds)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = values_.find(std::string(key));
    if (it == values_.end() || !alive(it->second)) return false;
    it->second.expiry = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    return true;
}

std::int64_t InMemoryClient::ttl(std::string_view key)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = values_.find(std::string(key));
    if (it == values_.end() || !alive(it->second)) return -2;
    if (it->second.expiry.time_since_epoch().count() == 0) return -1;
    return std::chrono::duration_cast<std::chrono::seconds>(it->second.expiry - std::chrono::steady_clock::now())
        .count();
}

std::vector<std::pair<std::string, std::string>> InMemoryClient::scan(std::string_view prefix)
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::pair<std::string, std::string>> result;
    for (auto& entry : values_) {
        if (entry.first.compare(0, prefix.size(), prefix) == 0 && alive(entry.second))
            result.emplace_back(entry.first, entry.second.value);
    }
    return result;
}

bool InMemoryClient::hget(std::string_view key, std::string_view field, std::string& value)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto key_it = hashes_.find(std::string(key));
    if (key_it == hashes_.end()) return false;
    auto it = key_it->second.find(std::string(field));
    if (it == key_it->second.end()) return false;
    value = it->second;
    return true;
}

bool InMemoryClient::hset(std::string_view key, std::string_view field, std::string_view value)
{
    std::lock_guard<std::mutex> lock(mutex_);
    hashes_[std::string(key)][std::string(field)] = std::string(value);
    return true;
}

bool InMemoryClient::hdel(std::string_view key, std::string_view field)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = hashes_.find(std::string(key));
    if (it == hashes_.end()) return false;
    const bool removed = it->second.erase(std::string(field)) != 0;
    if (it->second.empty()) hashes_.erase(it);
    return removed;
}

bool InMemoryClient::hexists(std::string_view key, std::string_view field)
{
    std::string value;
    return hget(key, field, value);
}

bool InMemoryClient::hgetall(std::string_view key, std::vector<std::pair<std::string, std::string>>& values)
{
    std::lock_guard<std::mutex> lock(mutex_);
    values.clear();
    auto it = hashes_.find(std::string(key));
    if (it == hashes_.end()) return true;
    values.reserve(it->second.size());
    for (const auto& field : it->second)
        values.push_back(field);
    return true;
}

bool InMemoryClient::hincrby(std::string_view key, std::string_view field, std::int64_t delta, std::int64_t& value)
{
    std::lock_guard<std::mutex> lock(mutex_);
    auto& stored = hashes_[std::string(key)][std::string(field)];
    char* end = nullptr;
    const auto current = stored.empty() ? 0 : std::strtoll(stored.c_str(), &end, 10);
    if (!stored.empty() && (end == stored.c_str() || *end != '\0')) return false;
    value = current + delta;
    stored = std::to_string(value);
    return true;
}

}  // namespace lumin::redis
