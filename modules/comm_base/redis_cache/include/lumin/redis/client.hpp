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
    // Connectivity probe used by process startup. Lightweight in-memory
    // clients may keep the default implementation.
    virtual bool ping() { return true; }
    virtual bool get(std::string_view key, std::string& value) = 0;
    virtual bool set(std::string_view key, std::string_view value) = 0;
    virtual bool del(std::string_view key) = 0;
    virtual bool exists(std::string_view key) = 0;
    virtual bool incr(std::string_view key, std::int64_t delta, std::int64_t& value) = 0;
    virtual bool expire(std::string_view key, std::int64_t seconds) = 0;
    virtual std::int64_t ttl(std::string_view key) = 0;
    virtual std::vector<std::pair<std::string, std::string>> scan(std::string_view prefix) = 0;
    // Checked variant used during durable state recovery.  The legacy vector
    // API cannot distinguish an empty keyspace from a failed SCAN, so network
    // clients should override this method and return false on transport or
    // malformed-reply errors.  Existing lightweight clients remain source
    // compatible through the default adapter.
    virtual bool scan_checked(std::string_view prefix,
                              std::vector<std::pair<std::string, std::string>>& out)
    {
        out = scan(prefix);
        return true;
    }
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

// 连接池由业务/Redis 客户端适配层实现。acquire 返回的连接只在一次命令调用期间使用。
class ConnectionPool {
 public:
    virtual ~ConnectionPool() = default;
    virtual Client& acquire() = 0;
    virtual void release(Client& connection) = 0;
};

// 将连接池适配为 Client。RedisCache 的后台线程调用此对象时，每条命令都会借还一次连接。
class PooledClient final : public Client {
 public:
    explicit PooledClient(ConnectionPool& pool) : pool_(pool) {}

    bool ping() override { return call([&](Client& c) { return c.ping(); }); }
    bool get(std::string_view key, std::string& value) override
    {
        return call([&](Client& c) { return c.get(key, value); });
    }
    bool set(std::string_view key, std::string_view value) override
    {
        return call([&](Client& c) { return c.set(key, value); });
    }
    bool del(std::string_view key) override
    {
        return call([&](Client& c) { return c.del(key); });
    }
    bool exists(std::string_view key) override
    {
        return call([&](Client& c) { return c.exists(key); });
    }
    bool incr(std::string_view key, std::int64_t delta, std::int64_t& value) override
    {
        return call([&](Client& c) { return c.incr(key, delta, value); });
    }
    bool expire(std::string_view key, std::int64_t seconds) override
    {
        return call([&](Client& c) { return c.expire(key, seconds); });
    }
    std::int64_t ttl(std::string_view key) override
    {
        return call([&](Client& c) { return c.ttl(key); }, static_cast<std::int64_t>(-2));
    }
    std::vector<std::pair<std::string, std::string>> scan(std::string_view prefix) override
    {
        return call([&](Client& c) { return c.scan(prefix); }, std::vector<std::pair<std::string, std::string>>{});
    }
    bool scan_checked(std::string_view prefix,
                      std::vector<std::pair<std::string, std::string>>& out) override
    {
        return call([&](Client& c) { return c.scan_checked(prefix, out); });
    }
    bool hget(std::string_view key, std::string_view field, std::string& value) override
    {
        return call([&](Client& c) { return c.hget(key, field, value); });
    }
    bool hset(std::string_view key, std::string_view field, std::string_view value) override
    {
        return call([&](Client& c) { return c.hset(key, field, value); });
    }
    bool hdel(std::string_view key, std::string_view field) override
    {
        return call([&](Client& c) { return c.hdel(key, field); });
    }
    bool hexists(std::string_view key, std::string_view field) override
    {
        return call([&](Client& c) { return c.hexists(key, field); });
    }
    bool hgetall(std::string_view key, std::vector<std::pair<std::string, std::string>>& values) override
    {
        return call([&](Client& c) { return c.hgetall(key, values); });
    }
    bool hincrby(std::string_view key, std::string_view field, std::int64_t delta, std::int64_t& value) override
    {
        return call([&](Client& c) { return c.hincrby(key, field, delta, value); });
    }

 private:
    template <typename Function>
    auto call(Function&& function) -> decltype(function(std::declval<Client&>()))
    {
        Client& connection = pool_.acquire();
        try {
            auto result = function(connection);
            pool_.release(connection);
            return result;
        } catch (...) {
            pool_.release(connection);
            throw;
        }
    }

    template <typename Function, typename Result>
    Result call(Function&& function, Result fallback)
    {
        (void)fallback;
        Client& connection = pool_.acquire();
        try {
            auto result = function(connection);
            pool_.release(connection);
            return result;
        } catch (...) {
            pool_.release(connection);
            throw;
        }
    }

    ConnectionPool& pool_;
};

}  // namespace lumin::redis
