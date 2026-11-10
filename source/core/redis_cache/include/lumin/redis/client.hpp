#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lumin::redis {

// 同步 Redis 命令接口。网络客户端只需实现此接口，缓存编排层不依赖 hiredis。
class Client {
 public:
    virtual ~Client() = default;
    virtual bool get(std::string_view key, std::string& value) = 0;
    virtual bool set(std::string_view key, std::string_view value) = 0;
    virtual bool del(std::string_view key) = 0;
    virtual bool exists(std::string_view key) = 0;
    virtual bool incr(std::string_view key, std::int64_t delta, std::int64_t& value) = 0;
    virtual bool expire(std::string_view key, std::int64_t seconds) = 0;
    virtual std::int64_t ttl(std::string_view key) = 0;
    virtual std::vector<std::pair<std::string, std::string>> scan(std::string_view prefix) = 0;
    virtual bool hget(std::string_view key, std::string_view field, std::string& value) = 0;
    virtual bool hset(std::string_view key, std::string_view field, std::string_view value) = 0;
    virtual bool hdel(std::string_view key, std::string_view field) = 0;
    virtual bool hexists(std::string_view key, std::string_view field) = 0;
    virtual bool hgetall(std::string_view key, std::vector<std::pair<std::string, std::string>>& values) = 0;
    virtual bool hincrby(std::string_view key, std::string_view field, std::int64_t delta, std::int64_t& value) = 0;

    virtual bool mget(const std::vector<std::string>& keys, std::vector<std::string>& values)
    {
        values.clear();
        values.reserve(keys.size());
        for (const auto& key : keys) {
            std::string value;
            values.emplace_back(get(key, value) ? std::move(value) : std::string{});
        }
        return true;
    }

    virtual bool mset(const std::vector<std::pair<std::string, std::string>>& values)
    {
        for (const auto& entry : values) {
            if (!set(entry.first, entry.second)) return false;
        }
        return true;
    }
};

}  // namespace lumin::redis
