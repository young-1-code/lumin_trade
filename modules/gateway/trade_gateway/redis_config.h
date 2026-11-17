#pragma once

#include <charconv>
#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

namespace lumin::gw {

struct RedisConnectionSettings {
    std::string host = "127.0.0.1";
    int port = 6379;
    std::string password;
    int database = 0;
};

namespace detail {

inline std::string trim(std::string value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

inline std::string toml_string(std::string value)
{
    value = trim(std::move(value));
    if (value.size() < 2 || (value.front() != '"' && value.front() != '\'')) return {};
    const char quote = value.front();
    const auto end = value.find(quote, 1);
    if (end == std::string::npos) return {};
    return value.substr(1, end - 1);
}

inline void strip_comment(std::string& value)
{
    char quote = 0;
    bool escaped = false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        const char current = value[i];
        if (escaped) {
            escaped = false;
            continue;
        }
        if (quote != 0 && current == '\\') {
            escaped = true;
            continue;
        }
        if ((current == '"' || current == '\'') && (quote == 0 || quote == current)) {
            quote = quote == 0 ? current : 0;
            continue;
        }
        if (current == '#' && quote == 0) {
            value.resize(i);
            return;
        }
    }
}

inline bool parse_integer(std::string_view value, int& result)
{
    const auto end = value.find_first_of("?# \t\r\n");
    value = value.substr(0, end);
    if (value.empty()) return false;
    int parsed = 0;
    const auto conversion = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (conversion.ec != std::errc{} || conversion.ptr != value.data() + value.size() || parsed <= 0 || parsed > 65535)
        return false;
    result = parsed;
    return true;
}

inline bool parse_redis_url(std::string_view url, RedisConnectionSettings& result)
{
    constexpr std::string_view scheme = "redis://";
    if (url.substr(0, scheme.size()) != scheme) return false;
    result = RedisConnectionSettings{};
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
    if (!port_text.empty() && !parse_integer(port_text, result.port)) return false;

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

inline bool load_redis_settings(const std::string& path, RedisConnectionSettings& result)
{
    std::ifstream input(path);
    if (!input) return false;
    std::string line;
    while (std::getline(input, line)) {
        detail::strip_comment(line);
        line = detail::trim(std::move(line));
        if (line.empty()) continue;
        const auto equal = line.find('=');
        if (equal == std::string::npos) continue;
        if (detail::trim(line.substr(0, equal)) != "redis_url") continue;
        const auto value = detail::toml_string(line.substr(equal + 1));
        return !value.empty() && detail::parse_redis_url(value, result);
    }
    return false;
}

}  // namespace lumin::gw
