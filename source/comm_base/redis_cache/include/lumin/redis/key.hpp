#pragma once

#include <string>
#include <string_view>
#include <type_traits>

namespace lumin::redis {

inline std::string normalize_key(std::string_view key)
{
    return std::string(key);
}
inline std::string normalize_key(const std::string& key)
{
    return key;
}
inline std::string normalize_key(const char* key)
{
    return key == nullptr ? std::string{} : std::string(key);
}

template <typename T, std::enable_if_t<std::is_integral_v<T> || std::is_floating_point_v<T>, int> = 0>
std::string normalize_key(T key)
{
    return std::to_string(key);
}

}  // namespace lumin::redis
