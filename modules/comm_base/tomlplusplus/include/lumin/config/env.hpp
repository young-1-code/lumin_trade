#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <toml++/toml.hpp>

namespace lumin::config {

inline std::optional<toml::table> load_document(const std::string& path, std::string* error = nullptr)
{
    try {
        return toml::parse_file(path);
    } catch (const toml::parse_error& exception) {
        if (error != nullptr) *error = exception.description();
        return std::nullopt;
    }
}

inline std::string string_value(const toml::table& document, std::string_view key, std::string fallback = {})
{
    if (auto value = document[key].value<std::string>()) return *value;
    return fallback;
}

inline int64_t integer_value(const toml::table& document, std::string_view key, int64_t fallback)
{
    if (auto value = document[key].value<int64_t>()) return *value;
    return fallback;
}

inline bool boolean_value(const toml::table& document, std::string_view key, bool fallback)
{
    if (auto value = document[key].value<bool>()) return *value;
    return fallback;
}

inline const toml::table* table_value(const toml::table& document, std::string_view key)
{
    return document[key].as_table();
}

struct RedisSettings {
    std::string host = "127.0.0.1";
    int port = 6379;
    std::string password;
    int database = 0;
};

// Deployment settings shared by every C++ process. Keys match config/env.toml.
struct EnvConfig {
    std::string data_base;
    RedisSettings redis;
};

namespace detail {

inline bool parse_port(std::string_view value, int& result)
{
    if (value.empty()) return false;
    int parsed = 0;
    const auto conversion = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (conversion.ec != std::errc{} || conversion.ptr != value.data() + value.size() || parsed <= 0 || parsed > 65535)
        return false;
    result = parsed;
    return true;
}

// redis://[:password@]host[:port][/database], or redis://[:password@][ipv6][:port][/database].
inline bool parse_redis_url(std::string_view url, RedisSettings& result)
{
    constexpr std::string_view scheme = "redis://";
    if (url.substr(0, scheme.size()) != scheme) return false;
    result = RedisSettings{};
    url.remove_prefix(scheme.size());
    const auto slash = url.find('/');
    const auto authority = url.substr(0, slash == std::string_view::npos ? url.size() : slash);
    if (authority.empty()) return false;

    std::string_view host_port = authority;
    const auto at = authority.rfind('@');
    if (at != std::string_view::npos) {
        const auto userinfo = authority.substr(0, at);
        host_port = authority.substr(at + 1);
        const auto colon = userinfo.find(':');
        result.password = std::string(userinfo.substr(colon == std::string_view::npos ? 0 : colon + 1));
    }
    if (host_port.empty()) return false;

    std::string port_text;
    if (host_port.front() == '[') {
        const auto close = host_port.find(']');
        if (close == std::string_view::npos) return false;
        result.host = std::string(host_port.substr(1, close - 1));
        if (close + 1 < host_port.size()) {
            if (host_port[close + 1] != ':') return false;
            port_text = std::string(host_port.substr(close + 2));
        }
    } else {
        const auto colon = host_port.rfind(':');
        if (colon == std::string_view::npos) result.host = std::string(host_port);
        else {
            result.host = std::string(host_port.substr(0, colon));
            port_text = std::string(host_port.substr(colon + 1));
        }
    }
    if (result.host.empty()) return false;
    if (!port_text.empty() && !parse_port(port_text, result.port)) return false;

    result.database = 0;
    if (slash != std::string_view::npos) {
        auto database = url.substr(slash + 1);
        database = database.substr(0, database.find_first_of("?#"));
        if (!database.empty()) {
            int parsed = 0;
            const auto conversion = std::from_chars(database.data(), database.data() + database.size(), parsed);
            if (conversion.ec != std::errc{} || conversion.ptr != database.data() + database.size() || parsed < 0)
                return false;
            result.database = parsed;
        }
    }
    return true;
}

}  // namespace detail

// Missing file or a malformed document returns nullopt. A present but unusable
// redis_url is also a failure; an absent redis_url leaves RedisSettings at its defaults.
inline std::optional<EnvConfig> load_env(const std::string& path)
{
    auto parsed = load_document(path);
    if (!parsed) return std::nullopt;
    toml::table document = std::move(*parsed);

    EnvConfig config;
    if (auto value = document["data_base"].value<std::string>()) config.data_base = std::move(*value);

    if (document.contains("redis_url")) {
        const auto value = document["redis_url"].value<std::string>();
        if (!value || !detail::parse_redis_url(*value, config.redis)) return std::nullopt;
    }
    return config;
}

}  // namespace lumin::config
