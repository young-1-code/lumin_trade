#include <cassert>
#include <fstream>
#include <string>

#include "lumin/config/env.hpp"

int main()
{
    lumin::config::RedisSettings settings;
    assert(lumin::config::detail::parse_redis_url("redis://:secret@127.0.0.1:6380/2", settings));
    assert(settings.host == "127.0.0.1");
    assert(settings.port == 6380);
    assert(settings.password == "secret");
    assert(settings.database == 2);

    assert(lumin::config::detail::parse_redis_url("redis://[::1]", settings));
    assert(settings.host == "::1");
    assert(settings.port == 6379);
    assert(settings.password.empty());
    assert(settings.database == 0);

    const std::string path = "/tmp/lumin_trade_env_config_test.toml";
    {
        std::ofstream output(path);
        output << "data_base = \"mysql://user:pw@127.0.0.1:3306/trade\" # comment\n";
        output << "redis_url = \"redis://:pw@redis.example:6371/4\"\n";
    }
    const auto config = lumin::config::load_env(path);
    assert(config.has_value());
    assert(config->data_base == "mysql://user:pw@127.0.0.1:3306/trade");
    assert(config->redis.host == "redis.example");
    assert(config->redis.port == 6371);
    assert(config->redis.password == "pw");
    assert(config->redis.database == 4);

    assert(!lumin::config::load_env("/tmp/lumin_trade_env_config_missing.toml").has_value());
    {
        std::ofstream output(path);
        output << "redis_url = \"not-a-redis-url\"\n";
    }
    assert(!lumin::config::load_env(path).has_value());
    return 0;
}
