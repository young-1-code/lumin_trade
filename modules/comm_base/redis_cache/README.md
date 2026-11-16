# Redis 两级缓存

这个模块提供 Redis 客户端抽象、本地缓存和异步持久化队列。业务线程优先读本地缓存；写操作先更新本地值，再把带命令类型的任务投递到后台线程，由后台线程调用 Redis 客户端。

## 模块结构

* `include/lumin/redis/client.hpp`：Redis 命令接口，生产环境实现此接口即可接入 hiredis、redis-plus-plus 或连接池。
  `ConnectionPool` 和 `PooledClient` 可将连接池适配为 `Client`；后台命令执行时自动借还连接。
* `include/lumin/redis/key.hpp`：统一 key 规范化，支持字符串和整数 key。
* `include/lumin/redis/cache.hpp`：字符串缓存、Hash 缓存和异步命令分发。
* `include/lumin/redis/typed_cache.hpp`：类型化 Key-Value 缓存，本地 Map 直接保存 `T`。
* `include/lumin/redis/local_map_cache.hpp`：统一的业务 Map Redis 同步封装，模板控制是否加锁和分片数。
* `include/lumin/redis/mpsc_queue.hpp`：有界 MPSC 无锁环形队列。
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

key 可以使用字符串或整数，不要求业务层先手动转换。整型 key 支持 `int`、`uint32_t`、`int64_t`、`uint64_t` 以及其他 C++ 整型：

```cpp
cache.put(42, "open");
std::string value;
cache.get(42, value);
```

需要把 Redis 成功响应作为业务状态提交点时使用 `put_sync`：它等待
`Client::set` 返回成功后才更新本地缓存。普通缓存写入继续使用 `put`，由
后台队列异步持久化。

```cpp
if (!cache.put_sync("state", encoded_snapshot)) {
    // Redis 未确认，调用方不能提交对应的内存状态变更
}
```

整数 key 会按 `std::to_string` 转换后参与本地 Map 和 Redis 命令。字符串 key 和整数 key 的规范化规则一致，建议在同一命名空间内保持 key 类型约定。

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

## 单线程本地 Map

如果业务线程独占一个 Map，可以使用默认无锁模式：

```cpp
lumin::redis::LocalMapCache<MyType> orders(cache, encode, decode);
orders.put("order:42", MyType{42, "open"});
MyType order;
orders.get("order:42", order);
```

`LocalMapCache` 使用一个 Redis Hash 保存整个本地 Map：Map 的 key 是 Hash field，Map 的 value 是序列化后的 field value。构造时通过一次 `HGETALL` 恢复本地 Map，不需要 `SCAN`；后续 `put/get/erase` 分别使用 `HSET/HGET/HDEL`。模板参数默认是 `LocalMapCache<T, Codec, false, 1>`：单线程无锁、一个分片。多线程共享时显式配置 `LocalMapCache<T, Codec, true, 64>`，使用 64 个带读写锁的分片。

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

连接池接入示例：

```cpp
class MyPool : public lumin::redis::ConnectionPool {
    // acquire/release 内部实现连接池借还和故障连接剔除
};

MyPool pool;
lumin::redis::PooledClient redis_client(pool);
lumin::redis::RedisCache cache(redis_client, "lumin:order:");
```

`PooledClient` 的每个 Redis 命令都会执行 `acquire -> command -> release`。连接归还放在异常处理路径中，避免命令失败或客户端抛异常时泄漏连接。当前缓存写入由单后台线程串行消费；如果需要多个 Redis 连接并行执行，应在上层扩展多个消费者线程并共享同一个 `ConnectionPool`。

## 构建测试

```bash
cmake -S modules/comm_base/redis_cache -B build/redis_cache \
  -DLUMIN_REDIS_CACHE_BUILD_TESTS=ON
cmake --build build/redis_cache -j
ctest --test-dir build/redis_cache --output-on-failure
```
