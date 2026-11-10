# Redis 两级缓存

这个模块提供 Redis 客户端抽象、本地缓存和异步持久化队列。业务线程优先读本地缓存；写操作先更新本地值，再把带命令类型的任务投递到后台线程，由后台线程调用 Redis 客户端。

## 模块结构

* `include/lumin/redis/client.hpp`：Redis 命令接口，生产环境实现此接口即可接入 hiredis、redis-plus-plus 或连接池。
* `include/lumin/redis/cache.hpp`：字符串缓存、Hash 缓存和异步命令分发。
* `include/lumin/redis/typed_cache.hpp`：类型化 Key-Value 缓存，本地 Map 直接保存 `T`。
* `include/lumin/redis/mpsc_queue.hpp`：有界 MPSC 无锁环形队列。
* `include/lumin/redis/in_memory_client.hpp`、`src/in_memory_client.cpp`：线程安全的内存客户端，用于测试和本地开发。
* `include/lumin/redis/redis_cache.hpp`：兼容性聚合头，包含上述公共头文件。

## 基本用法

```cpp
lumin::redis::RedisCache cache(redis_client, "lumin:order:");
cache.put("42", "open");

std::string status;
if (cache.get("42", status)) {
    // status == "open"
}
```

缓存会自动给 key 添加前缀，上例实际使用的 Redis key 是 `lumin:order:42`。

## 类型化缓存

整数、浮点数和 `std::string` 可以直接使用默认编码：

```cpp
lumin::redis::TypedCache<std::int64_t> counters(cache);
counters.put("retry_count", 3);
std::int64_t count = 0;
counters.get("retry_count", count);
```

自定义类型直接把 `T` 作为模板参数，并注入编码、解码函数：

```cpp
struct MyType { std::int64_t id = 0; std::string name; };

lumin::redis::TypedCache<MyType> objects(
    cache,
    [](const MyType& value) { return std::to_string(value.id) + ":" + value.name; },
    [](std::string_view text, MyType& value) {
        const auto separator = text.find(':');
        if (separator == std::string_view::npos) return false;
        try { value.id = std::stoll(std::string(text.substr(0, separator))); }
        catch (...) { return false; }
        value.name = text.substr(separator + 1);
        return true;
    });

objects.put("order", MyType{42, "open"});
MyType order;
objects.get("order", order);
```

本地命中时直接返回 `T`，不会进行字符串转换。只有异步写 Redis 时才执行编码；Redis miss 时解码一次并回填本地 `T` 缓存。

## 支持的命令

`Client` 抽象了以下常用命令：

* String：`GET`、`SET`、`DEL`、`EXISTS`、`INCRBY`、`EXPIRE`、`TTL`、`MGET`、`MSET`、`SCAN`。
* Hash：`HGET`、`HSET`、`HDEL`、`HEXISTS`、`HGETALL`、`HINCRBY`。

`SET`、`DEL`、`INCRBY`、`EXPIRE`、`HSET`、`HDEL`、`HINCRBY` 会先更新本地缓存，再投递命令。后台线程根据命令类型调用对应的 Redis 方法。

## 并发和生命周期

本地缓存按分片使用读写锁，默认 64 个分片；`get_shared()` 命中时只复制 `shared_ptr`，适合大 value 的低延迟读取。统计计数使用 relaxed atomic，不进入缓存读写热路径。

异步写入使用有界 MPSC 无锁队列。多个业务线程可以并发入队，后台线程单独出队。队列为空时后台线程通过条件变量休眠，不占用空载 CPU；队列满时不阻塞业务线程，只丢弃 Redis 持久化任务并保留本地最新值，可通过 `dropped_writes()` 监控。

```cpp
lumin::redis::RedisCache::Options options;
options.max_pending_writes = 65536;
lumin::redis::RedisCache cache(redis_client, "lumin:order:", options);
```

构造时会按前缀扫描 Redis 并预热本地字符串缓存。析构或调用 `stop()` 时会等待已入队任务排空；Redis 连接、重试和连接池策略由 `Client` 实现负责。

## 构建测试

```bash
cmake -S source/core/redis_cache -B build/redis_cache \
  -DLUMIN_REDIS_CACHE_BUILD_TESTS=ON
cmake --build build/redis_cache -j
ctest --test-dir build/redis_cache --output-on-failure
```
