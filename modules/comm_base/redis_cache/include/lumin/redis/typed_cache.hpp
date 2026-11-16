#pragma once

#include "lumin/redis/cache.hpp"

#include <charconv>
#include <deque>
#include <functional>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace lumin::redis {

// 默认编码支持算术类型和 std::string。复杂类型可特化 RedisCodec<T>，或使用
// TypedCache<T>(cache, encode, decode) 注入自定义序列化函数。
template <typename T, typename Enable = void>
struct RedisCodec;

template <typename T>
struct RedisCodec<T, std::enable_if_t<std::is_arithmetic_v<T>>> {
    static std::string encode(T value) { return std::to_string(value); }
    static bool decode(std::string_view text, T& value)
    {
        T parsed{};
        const char* begin = text.data();
        const char* end = begin + text.size();
        if constexpr (std::is_floating_point_v<T>) {
            try {
                value = static_cast<T>(std::stold(std::string(text)));
                return true;
            } catch (...) {
                return false;
            }
        } else {
            auto result = std::from_chars(begin, end, parsed);
            if (result.ec != std::errc{} || result.ptr != end) return false;
            value = parsed;
            return true;
        }
    }
};

template <>
struct RedisCodec<std::string> {
    static std::string encode(const std::string& value) { return value; }
    static bool decode(std::string_view text, std::string& value)
    {
        value.assign(text);
        return true;
    }
};

template <typename Codec, typename T, typename = void>
struct has_codec : std::false_type {};
template <typename Codec, typename T>
struct has_codec<Codec, T,
                 std::void_t<decltype(Codec::encode(std::declval<const T&>())),
                             decltype(Codec::decode(std::declval<std::string_view>(), std::declval<T&>()))>>
    : std::true_type {};

template <typename T, typename Codec = RedisCodec<T>>
class TypedCache {
 public:
    using Encoder = std::function<std::string(const T&)>;
    using Decoder = std::function<bool(std::string_view, T&)>;

    explicit TypedCache(RedisCache& cache) : cache_(cache) {}

    TypedCache(RedisCache& cache, Encoder encoder, Decoder decoder)
        : cache_(cache), encoder_(std::move(encoder)), decoder_(std::move(decoder))
    {}

    bool get(std::string_view key, T& value)
    {
        const auto full_key = std::string(key);
        auto& shard = shard_for(full_key);
        {
            std::shared_lock<std::shared_mutex> lock(shard.mutex);
            auto it = shard.values.find(full_key);
            if (it != shard.values.end()) {
                value = *it->second;
                return true;
            }
        }
        std::string encoded;
        if (!cache_.get(full_key, encoded) || !decoder()(encoded, value)) return false;
        {
            std::unique_lock<std::shared_mutex> lock(shard.mutex);
            shard.values[full_key] = std::make_shared<const T>(value);
        }
        return true;
    }

    template <typename Key, std::enable_if_t<!std::is_convertible_v<Key, std::string_view>, int> = 0>
    bool get(const Key& key, T& value)
    {
        return get(normalize_key(key), value);
    }

    void put(std::string_view key, const T& value)
    {
        const auto full_key = std::string(key);
        auto& shard = shard_for(full_key);
        {
            std::unique_lock<std::shared_mutex> lock(shard.mutex);
            shard.values[full_key] = std::make_shared<const T>(value);
        }
        cache_.enqueue_set(full_key, encoder()(value));
    }

    template <typename Key, std::enable_if_t<!std::is_convertible_v<Key, std::string_view>, int> = 0>
    void put(const Key& key, const T& value)
    {
        put(normalize_key(key), value);
    }

 private:
    struct Shard {
        mutable std::shared_mutex mutex;
        std::unordered_map<std::string, std::shared_ptr<const T>> values;
    };
    Shard& shard_for(const std::string& key) { return shards_[std::hash<std::string>{}(key) % shards_.size()]; }

    RedisCache& cache_;
    Encoder encoder_;
    Decoder decoder_;
    std::deque<Shard> shards_{64};

    Encoder& encoder()
    {
        if (!encoder_) {
            if constexpr (has_codec<Codec, T>::value) encoder_ = [](const T& value) { return Codec::encode(value); };
        }
        return encoder_;
    }
    Decoder& decoder()
    {
        if (!decoder_) {
            if constexpr (has_codec<Codec, T>::value)
                decoder_ = [](std::string_view text, T& value) { return Codec::decode(text, value); };
        }
        return decoder_;
    }
};

}  // namespace lumin::redis
