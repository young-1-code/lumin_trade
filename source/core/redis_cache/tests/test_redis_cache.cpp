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
