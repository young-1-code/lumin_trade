#pragma once

#include "lumin/redis/cache.hpp"
#include "lumin/redis/key.hpp"
#include "lumin/redis/typed_cache.hpp"

#include <deque>
#include <functional>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace lumin::redis {

// 默认是单线程、无锁、单分片；多线程时显式开启 ThreadSafe 并设置 ShardCount。
template <typename T, typename Codec = RedisCodec<T>, bool ThreadSafe = false, std::size_t ShardCount = 1>
class LocalMapCache {
    static_assert(ShardCount > 0, "ShardCount must be greater than zero");

 public:
    using Encoder = std::function<std::string(const T&)>;
    using Decoder = std::function<bool(std::string_view, T&)>;
    explicit LocalMapCache(RedisCache& redis) : redis_(redis), shards_(ShardCount) { recover(); }
    LocalMapCache(RedisCache& redis, Encoder encoder, Decoder decoder)
        : redis_(redis), encoder_(std::move(encoder)), decoder_(std::move(decoder)), shards_(ShardCount)
    {
        recover();
    }

    bool get(std::string_view key, T& value)
    {
        auto& shard = shard_for(key);
        ReadGuard guard(shard.mutex);
        auto it = shard.values.find(std::string(key));
        if (it != shard.values.end()) {
            value = it->second;
            return true;
        }
        guard.unlock();
        std::string encoded;
        if (!redis_.get(key, encoded) || !decode(encoded, value)) return false;
        WriteGuard write_guard(shard.mutex);
        shard.values[std::string(key)] = value;
        return true;
    }
    template <typename Key, std::enable_if_t<!std::is_convertible_v<Key, std::string_view>, int> = 0>
    bool get(const Key& key, T& value)
    {
        return get(normalize_key(key), value);
    }

    void put(std::string_view key, const T& value)
    {
        auto& shard = shard_for(key);
        {
            WriteGuard guard(shard.mutex);
            shard.values[std::string(key)] = value;
        }
        redis_.enqueue_set(key, encode(value));
    }
    template <typename Key, std::enable_if_t<!std::is_convertible_v<Key, std::string_view>, int> = 0>
    void put(const Key& key, const T& value)
    {
        put(normalize_key(key), value);
    }

    bool erase(std::string_view key)
    {
        auto& shard = shard_for(key);
        bool removed = false;
        {
            WriteGuard guard(shard.mutex);
            removed = shard.values.erase(std::string(key)) != 0;
        }
        redis_.del(key);
        return removed;
    }
    template <typename Key, std::enable_if_t<!std::is_convertible_v<Key, std::string_view>, int> = 0>
    bool erase(const Key& key)
    {
        return erase(normalize_key(key));
    }

    std::size_t size() const
    {
        std::size_t result = 0;
        for (const auto& shard : shards_) {
            ReadGuard guard(shard.mutex);
            result += shard.values.size();
        }
        return result;
    }

 private:
    using Map = std::unordered_map<std::string, T>;
    struct NoopMutex {
        void lock() {}
        void unlock() {}
        void lock_shared() {}
        void unlock_shared() {}
    };
    using Mutex = std::conditional_t<ThreadSafe, std::shared_mutex, NoopMutex>;
    struct Shard {
        mutable Mutex mutex;
        Map values;
    };
    struct ReadGuard {
        explicit ReadGuard(Mutex& mutex) : mutex_(mutex) { mutex_.lock_shared(); }
        ~ReadGuard()
        {
            if (locked_) mutex_.unlock_shared();
        }
        void unlock()
        {
            if (locked_) {
                mutex_.unlock_shared();
                locked_ = false;
            }
        }
        Mutex& mutex_;
        bool locked_ = true;
    };
    struct WriteGuard {
        explicit WriteGuard(Mutex& mutex) : mutex_(mutex) { mutex_.lock(); }
        ~WriteGuard() { mutex_.unlock(); }
        Mutex& mutex_;
    };
    Shard& shard_for(std::string_view key) { return shards_[std::hash<std::string_view>{}(key) % ShardCount]; }
    const Shard& shard_for(std::string_view key) const
    {
        return shards_[std::hash<std::string_view>{}(key) % ShardCount];
    }
    std::string encode(const T& value) const
    {
        if (encoder_) return encoder_(value);
        if constexpr (has_codec<Codec, T>::value) return Codec::encode(value);
        return {};
    }
    bool decode(std::string_view text, T& value) const
    {
        if (decoder_) return decoder_(text, value);
        if constexpr (has_codec<Codec, T>::value) return Codec::decode(text, value);
        return false;
    }
    void recover()
    {
        const auto prefix = redis_.key_prefix();
        for (const auto& entry : redis_.local_snapshot()) {
            if (entry.first.compare(0, prefix.size(), prefix) != 0) continue;
            T value{};
            if (!decode(entry.second, value)) continue;
            auto key = entry.first.substr(prefix.size());
            shard_for(key).values.emplace(std::move(key), std::move(value));
        }
    }
    RedisCache& redis_;
    Encoder encoder_;
    Decoder decoder_;
    std::deque<Shard> shards_;
};

}  // namespace lumin::redis
