#include "lumin/redis/redis_cache.hpp"

#include <cassert>
#include <chrono>
#include <thread>
#include <vector>

struct MyType {
    std::int64_t id = 0;
    std::string name;
};

int main()
{
    lumin::redis::InMemoryClient redis;
    redis.set("orders:old", "from-redis");
    {
        lumin::redis::RedisCache cache(redis, "orders:");
        std::string value;
        assert(cache.get("old", value) && value == "from-redis");
        cache.put("new", "local-first");
        assert(cache.get("new", value) && value == "local-first");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        assert(redis.get("orders:new", value) && value == "local-first");
    }
    // 新实例代表重启：构造时从 Redis 重新预热。
    lumin::redis::RedisCache restarted(redis, "orders:");
    std::string value;
    assert(restarted.get("new", value) && value == "local-first");
    restarted.put(1001, "integer-key");
    assert(restarted.get(1001, value) && value == "integer-key");
    const int int_key = 11;
    const std::uint32_t u32_key = 12;
    const std::int64_t i64_key = 13;
    const std::uint64_t u64_key = 14;
    restarted.put(int_key, "int");
    restarted.put(u32_key, "u32");
    restarted.put(i64_key, "i64");
    restarted.put(u64_key, "u64");
    assert(restarted.get(int_key, value) && value == "int");
    assert(restarted.get(u32_key, value) && value == "u32");
    assert(restarted.get(i64_key, value) && value == "i64");
    assert(restarted.get(u64_key, value) && value == "u64");
    assert(restarted.hset("hash", "field", "local"));
    assert(restarted.hget("hash", "field", value) && value == "local");
    std::int64_t number = 0;
    assert(redis.incr("orders:counter", 2, number) && number == 2);
    assert(redis.expire("orders:counter", 1));
    assert(redis.ttl("orders:counter") >= 0);
    assert(redis.exists("orders:counter"));
    assert(redis.del("orders:counter"));
    assert(!redis.exists("orders:counter"));
    assert(redis.hset("orders:meta", "status", "open"));
    assert(redis.hset("orders:meta", "side", "buy"));
    assert(redis.hget("orders:meta", "status", value) && value == "open");
    assert(redis.hexists("orders:meta", "side"));
    std::vector<std::pair<std::string, std::string>> fields;
    assert(redis.hgetall("orders:meta", fields) && fields.size() == 2);
    assert(redis.hdel("orders:meta", "side"));
    assert(!redis.hexists("orders:meta", "side"));
    assert(redis.hincrby("orders:meta", "count", 3, number) && number == 3);
    {
        lumin::redis::TypedCache<std::int64_t> typed(restarted);
        typed.put("typed-counter", 42);
        std::int64_t typed_value = 0;
        assert(typed.get("typed-counter", typed_value) && typed_value == 42);
    }
    {
        lumin::redis::TypedCache<MyType> typed(
            restarted, [](const MyType& item) { return std::to_string(item.id) + ":" + item.name; },
            [](std::string_view text, MyType& item) {
                const auto separator = text.find(':');
                if (separator == std::string_view::npos) return false;
                try {
                    item.id = std::stoll(std::string(text.substr(0, separator)));
                } catch (...) {
                    return false;
                }
                item.name = text.substr(separator + 1);
                return true;
            });
        typed.put("typed-object", MyType{7, "order"});
        MyType item;
        assert(typed.get("typed-object", item));
        assert(item.id == 7 && item.name == "order");
        typed.put(7, MyType{7, "integer-key"});
        assert(typed.get(7, item) && item.name == "integer-key");
    }
    {
        lumin::redis::LocalMapCache<MyType> local(
            restarted, [](const MyType& item) { return std::to_string(item.id) + ":" + item.name; },
            [](std::string_view text, MyType& item) {
                const auto separator = text.find(':');
                if (separator == std::string_view::npos) return false;
                item.id = std::stoll(std::string(text.substr(0, separator)));
                item.name = text.substr(separator + 1);
                return true;
            });
        local.put("local-order", MyType{8, "closed"});
        MyType item;
        assert(local.get("local-order", item));
        assert(item.id == 8 && item.name == "closed");
    }
    {
        lumin::redis::LocalMapCache<MyType, lumin::redis::RedisCodec<MyType>, true, 8> shared(
            restarted, [](const MyType& item) { return std::to_string(item.id) + ":" + item.name; },
            [](std::string_view text, MyType& item) {
                const auto separator = text.find(':');
                if (separator == std::string_view::npos) return false;
                item.id = std::stoll(std::string(text.substr(0, separator)));
                item.name = text.substr(separator + 1);
                return true;
            });
        shared.put(9, MyType{9, "sharded"});
        MyType item;
        assert(shared.get(9, item) && item.name == "sharded");
    }
    {
        lumin::redis::RedisCache::Options options;
        options.max_pending_writes = 4096;
        lumin::redis::RedisCache concurrent(redis, "concurrent:", options);
        std::vector<std::thread> producers;
        for (int n = 0; n < 4; ++n) {
            producers.emplace_back([&concurrent, n] {
                for (int i = 0; i < 500; ++i)
                    concurrent.put(std::to_string(n) + ":" + std::to_string(i), "v");
            });
        }
        for (auto& producer : producers)
            producer.join();
    }
    return 0;
}
