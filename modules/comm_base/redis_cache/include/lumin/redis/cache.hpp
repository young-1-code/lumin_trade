#pragma once

#include "lumin/redis/client.hpp"
#include "lumin/redis/key.hpp"
#include "lumin/redis/mpsc_queue.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lumin::redis {

class RedisCache {
 public:
    enum class CommandType { Set, Del, IncrBy, Expire, HSet, HDel, HIncrBy };
    struct Command {
        CommandType type = CommandType::Set;
        std::string key;
        std::string field;
        std::string value;
        std::int64_t number = 0;
    };
    struct Options {
        // 分片数应为 2 的幂；分片锁让不同 key 的交易线程互不阻塞。
        std::size_t shards = 64;
        // 异步队列容量；0 使用默认 65536。队列满时不阻塞业务线程。
        std::size_t max_pending_writes = 0;
    };
    struct Stats {
        std::size_t local_hits = 0;
        std::size_t redis_hits = 0;
        std::size_t misses = 0;
        std::size_t writes = 0;
        std::size_t write_failures = 0;
    };

    explicit RedisCache(Client& client, std::string key_prefix = {})
        : RedisCache(client, std::move(key_prefix), Options{})
    {}

    RedisCache(Client& client, std::string key_prefix, Options options)
        : client_(client),
          key_prefix_(std::move(key_prefix)),
          options_(options),
          shards_(options_.shards == 0 ? 1 : options_.shards),
          writes_(options_.max_pending_writes == 0 ? 65536 : options_.max_pending_writes)
    {
        start();
    }

    RedisCache(const RedisCache&) = delete;
    RedisCache& operator=(const RedisCache&) = delete;

    ~RedisCache() { stop(); }

    // Probe the backing client without changing the local cache.  Stateful
    // recovery paths use this to distinguish an absent key from a Redis read
    // failure; a failed GET must never be treated as an empty durable state.
    bool ping() { return client_.ping(); }

    // The initial keyspace scan is the source for local recovery.  A failed
    // scan must stay distinguishable from an empty namespace so state owners
    // can fail closed instead of starting with an incomplete snapshot.
    bool initial_scan_ok() const { return initial_scan_ok_.load(std::memory_order_acquire); }
    // Name used by durable state owners; kept alongside initial_scan_ok for
    // callers that want to describe the recovery boundary directly.
    bool durable_load_ok() const { return initial_scan_ok(); }

    // 启动后台写线程，并从 Redis 加载前缀下的所有数据到本地。
    // 应在进程接受请求前调用；重复调用是安全的。
    void start()
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (running_) return;
        std::vector<std::pair<std::string, std::string>> entries;
        const bool scan_ok = client_.scan_checked(key_prefix_, entries);
        initial_scan_ok_.store(scan_ok, std::memory_order_release);
        for (const auto& entry : entries) {
            auto stored = std::make_shared<const std::string>(entry.second);
            auto& shard = shard_for(entry.first);
            std::unique_lock<std::shared_mutex> cache_lock(shard.mutex);
            shard.local.emplace(entry.first, std::move(stored));
        }
        running_ = true;
        worker_ = std::thread(&RedisCache::run, this);
    }

    // 停止前等待已入队写入完成，保证正常重启不会丢失本地最新值。
    void stop()
    {
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (!running_ && !worker_.joinable()) return;
            stopping_ = true;
        }
        queue_cv_.notify_one();
        if (worker_.joinable()) worker_.join();
        std::lock_guard<std::mutex> lock(queue_mutex_);
        running_ = false;
        stopping_ = false;
    }

    // 低延迟读接口：本地命中时只复制 shared_ptr，不复制 value 字节。
    std::shared_ptr<const std::string> get_shared(std::string_view key)
    {
        const std::string full_key = make_key(key);
        {
            auto& shard = shard_for(full_key);
            std::shared_lock<std::shared_mutex> lock(shard.mutex);
            const auto it = shard.local.find(full_key);
            if (it != shard.local.end()) {
                stats_.local_hits.fetch_add(1, std::memory_order_relaxed);
                return it->second;
            }
        }
        std::string value;
        if (client_.get(full_key, value)) {
            auto stored = std::make_shared<const std::string>(value);
            auto& shard = shard_for(full_key);
            std::unique_lock<std::shared_mutex> lock(shard.mutex);
            shard.local[full_key] = std::move(stored);
            stats_.redis_hits.fetch_add(1, std::memory_order_relaxed);
            return shard.local[full_key];
        }
        {
            stats_.misses.fetch_add(1, std::memory_order_relaxed);
        }
        return {};
    }

    // 兼容需要写入调用方缓冲区的接口。
    bool get(std::string_view key, std::string& value)
    {
        auto result = get_shared(key);
        if (!result) return false;
        value = *result;
        return true;
    }

    template <typename Key, std::enable_if_t<!std::is_convertible_v<Key, std::string_view>, int> = 0>
    bool get(const Key& key, std::string& value)
    {
        return get(normalize_key(key), value);
    }

    // 先更新本地缓存，再异步写 Redis；调用方不被 Redis 延迟阻塞。
    void put(std::string_view key, std::string_view value)
    {
        const std::string full_key = make_key(key);
        auto stored = std::make_shared<const std::string>(value);
        auto& shard = shard_for(full_key);
        {
            std::unique_lock<std::shared_mutex> lock(shard.mutex);
            shard.local[full_key] = stored;
        }
        // 生产者不获取互斥锁；队列满时只丢弃 Redis 持久化任务，本地值仍然有效。
        if (!enqueue({CommandType::Set, full_key, {}, std::string(value), 0})) {
            return;
        }
    }

    // 同步写入一个值并在成功后更新本地缓存。业务状态提交需要用这个入口，
    // 以便把 Redis 的成功响应作为状态迁移的提交点；普通缓存仍应使用 put()。
    bool put_sync(std::string_view key, std::string_view value)
    {
        const std::string full_key = make_key(key);
        if (!client_.set(full_key, value)) return false;
        auto stored = std::make_shared<const std::string>(value);
        auto& shard = shard_for(full_key);
        std::unique_lock<std::shared_mutex> lock(shard.mutex);
        shard.local[full_key] = std::move(stored);
        return true;
    }

    template <typename Key, typename Value, std::enable_if_t<!std::is_convertible_v<Key, std::string_view>, int> = 0>
    void put(const Key& key, const Value& value)
    {
        put(normalize_key(key), normalize_key(value));
    }

    // 仅提交 SET 命令，不修改字符串缓存；供 TypedCache 保存 T 后异步持久化。
    bool enqueue_set(std::string_view key, std::string_view value)
    {
        return enqueue({CommandType::Set, make_key(key), {}, std::string(value), 0});
    }

    bool enqueue(Command command)
    {
        if (!writes_.try_push(std::move(command))) {
            dropped_writes_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        pending_writes_.fetch_add(1, std::memory_order_release);
        queue_cv_.notify_one();
        return true;
    }

    bool del(std::string_view key)
    {
        const std::string full_key = make_key(key);
        auto& shard = shard_for(full_key);
        {
            std::unique_lock<std::shared_mutex> lock(shard.mutex);
            shard.local.erase(full_key);
            shard.hashes.erase(full_key);
        }
        return enqueue({CommandType::Del, full_key, {}, {}, 0});
    }

    template <typename Key, std::enable_if_t<!std::is_convertible_v<Key, std::string_view>, int> = 0>
    bool del(const Key& key)
    {
        return del(normalize_key(key));
    }

    bool exists(std::string_view key) { return get_shared(key) != nullptr; }
    bool mget(const std::vector<std::string>& keys, std::vector<std::string>& values)
    {
        values.clear();
        values.reserve(keys.size());
        for (const auto& key : keys) {
            std::string value;
            get(key, value);
            values.emplace_back(std::move(value));
        }
        return true;
    }
    void mset(const std::vector<std::pair<std::string, std::string>>& values)
    {
        for (const auto& entry : values)
            put(entry.first, entry.second);
    }
    bool incr(std::string_view key, std::int64_t delta, std::int64_t& value)
    {
        const std::string full_key = make_key(key);
        auto& shard = shard_for(full_key);
        std::unique_lock<std::shared_mutex> lock(shard.mutex);
        auto& stored = shard.local[full_key];
        value = stored ? std::stoll(*stored) + delta : delta;
        stored = std::make_shared<const std::string>(std::to_string(value));
        lock.unlock();
        return enqueue({CommandType::IncrBy, full_key, {}, {}, delta});
    }
    bool expire(std::string_view key, std::int64_t seconds)
    {
        return enqueue({CommandType::Expire, make_key(key), {}, {}, seconds});
    }
    std::int64_t ttl(std::string_view key) { return client_.ttl(make_key(key)); }
    bool hget(std::string_view key, std::string_view field, std::string& value)
    {
        const auto full_key = make_key(key);
        auto& shard = shard_for(full_key);
        {
            std::shared_lock<std::shared_mutex> lock(shard.mutex);
            auto i = shard.hashes.find(full_key);
            if (i != shard.hashes.end()) {
                auto f = i->second.find(std::string(field));
                if (f != i->second.end()) {
                    value = *f->second;
                    return true;
                }
            }
        }
        if (!client_.hget(full_key, field, value)) return false;
        {
            std::unique_lock<std::shared_mutex> lock(shard.mutex);
            shard.hashes[full_key][std::string(field)] = std::make_shared<const std::string>(value);
        }
        return true;
    }
    bool hset(std::string_view key, std::string_view field, std::string_view value)
    {
        const auto full_key = make_key(key);
        auto& shard = shard_for(full_key);
        {
            std::unique_lock<std::shared_mutex> lock(shard.mutex);
            shard.hashes[full_key][std::string(field)] = std::make_shared<const std::string>(value);
        }
        return enqueue({CommandType::HSet, full_key, std::string(field), std::string(value), 0});
    }
    bool hdel(std::string_view key, std::string_view field)
    {
        const auto full_key = make_key(key);
        auto& shard = shard_for(full_key);
        {
            std::unique_lock<std::shared_mutex> lock(shard.mutex);
            shard.hashes[full_key].erase(std::string(field));
        }
        return enqueue({CommandType::HDel, full_key, std::string(field), {}, 0});
    }
    bool hexists(std::string_view key, std::string_view field)
    {
        std::string value;
        return hget(key, field, value);
    }
    bool hgetall(std::string_view key, std::vector<std::pair<std::string, std::string>>& values)
    {
        const auto full_key = make_key(key);
        auto& shard = shard_for(full_key);
        {
            std::shared_lock<std::shared_mutex> lock(shard.mutex);
            auto i = shard.hashes.find(full_key);
            if (i != shard.hashes.end()) {
                values.clear();
                for (const auto& f : i->second)
                    values.emplace_back(f.first, *f.second);
                return true;
            }
        }
        return client_.hgetall(full_key, values);
    }
    bool hincrby(std::string_view key, std::string_view field, std::int64_t delta, std::int64_t& value)
    {
        const auto full_key = make_key(key);
        auto& shard = shard_for(full_key);
        std::unique_lock<std::shared_mutex> lock(shard.mutex);
        auto& stored = shard.hashes[full_key][std::string(field)];
        value = stored ? std::stoll(*stored) + delta : delta;
        stored = std::make_shared<const std::string>(std::to_string(value));
        lock.unlock();
        return enqueue({CommandType::HIncrBy, full_key, std::string(field), {}, delta});
    }

    // 方便测试/监控读取本地快照；返回值不暴露内部容器。
    std::vector<std::pair<std::string, std::string>> local_snapshot() const
    {
        std::vector<std::pair<std::string, std::string>> result;
        for (const auto& shard : shards_) {
            std::shared_lock<std::shared_mutex> lock(shard.mutex);
            for (const auto& entry : shard.local)
                result.emplace_back(entry.first, *entry.second);
        }
        return result;
    }

    Stats stats() const
    {
        Stats result;
        result.local_hits = stats_.local_hits.load(std::memory_order_relaxed);
        result.redis_hits = stats_.redis_hits.load(std::memory_order_relaxed);
        result.misses = stats_.misses.load(std::memory_order_relaxed);
        result.writes = stats_.writes.load(std::memory_order_relaxed);
        result.write_failures = stats_.write_failures.load(std::memory_order_relaxed);
        return result;
    }

    std::size_t dropped_writes() const { return dropped_writes_.load(std::memory_order_relaxed); }
    std::string_view key_prefix() const { return key_prefix_; }

 private:
    std::string make_key(std::string_view key) const { return key_prefix_ + std::string(key); }
    struct Shard {
        mutable std::shared_mutex mutex;
        std::unordered_map<std::string, std::shared_ptr<const std::string>> local;
        std::unordered_map<std::string, std::unordered_map<std::string, std::shared_ptr<const std::string>>> hashes;
    };
    Shard& shard_for(const std::string& key) const
    {
        return const_cast<Shard&>(shards_[std::hash<std::string>{}(key) % shards_.size()]);
    }

    void run()
    {
        for (;;) {
            Command write;
            {
                std::unique_lock<std::mutex> lock(queue_mutex_);
                queue_cv_.wait(lock,
                               [this] { return stopping_ || pending_writes_.load(std::memory_order_acquire) != 0; });
                if (stopping_ && pending_writes_.load(std::memory_order_acquire) == 0) return;
                const bool popped = writes_.try_pop(write);
                if (!popped) {
                    // 仅可能发生在生产者已预留槽位但尚未发布数据的极短窗口；
                    // 释放锁后重新等待，避免消费者忙等。
                    continue;
                }
                pending_writes_.fetch_sub(1, std::memory_order_release);
            }
            bool ok = false;
            switch (write.type) {
                case CommandType::Set:
                    ok = client_.set(write.key, write.value);
                    break;
                case CommandType::Del:
                    ok = client_.del(write.key);
                    break;
                case CommandType::IncrBy: {
                    std::int64_t ignored = 0;
                    ok = client_.incr(write.key, write.number, ignored);
                    break;
                }
                case CommandType::Expire:
                    ok = client_.expire(write.key, write.number);
                    break;
                case CommandType::HSet:
                    ok = client_.hset(write.key, write.field, write.value);
                    break;
                case CommandType::HDel:
                    ok = client_.hdel(write.key, write.field);
                    break;
                case CommandType::HIncrBy: {
                    std::int64_t ignored = 0;
                    ok = client_.hincrby(write.key, write.field, write.number, ignored);
                    break;
                }
            }
            if (ok)
                stats_.writes.fetch_add(1, std::memory_order_relaxed);
            else
                stats_.write_failures.fetch_add(1, std::memory_order_relaxed);
        }
    }

    Client& client_;
    const std::string key_prefix_;
    const Options options_;
    mutable std::deque<Shard> shards_;
    mutable std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    MpscQueue<Command> writes_;
    std::thread worker_;
    bool running_ = false;
    bool stopping_ = false;
    std::atomic<bool> initial_scan_ok_{true};
    std::atomic<std::size_t> pending_writes_{0};
    struct AtomicStats {
        std::atomic<std::size_t> local_hits{0}, redis_hits{0}, misses{0}, writes{0}, write_failures{0};
    } stats_;
    std::atomic<std::size_t> dropped_writes_{0};
};

}  // namespace lumin::redis
