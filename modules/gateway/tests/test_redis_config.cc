#include <cassert>
#include <fstream>

#include "gateway/trade_gateway/redis_config.h"

int main()
{
    lumin::gw::RedisConnectionSettings settings;
    assert(lumin::gw::detail::parse_redis_url("redis://:secret@127.0.0.1:6380/2", settings));
    assert(settings.host == "127.0.0.1");
    assert(settings.port == 6380);
    assert(settings.password == "secret");
    assert(settings.database == 2);

    assert(lumin::gw::detail::parse_redis_url("redis://[::1]", settings));
    assert(settings.host == "::1");
    assert(settings.port == 6379);
    assert(settings.password.empty());
    assert(settings.database == 0);

    const std::string path = "/tmp/lumin_trade_redis_config_test.toml";
    {
        std::ofstream output(path);
        output << "data_base = \"ignored\" # comment\n";
        output << "redis_url = \"redis://:pw@redis.example:6371/4\"\n";
    }
    assert(lumin::gw::load_redis_settings(path, settings));
    assert(settings.host == "redis.example");
    assert(settings.port == 6371);
    assert(settings.password == "pw");
    assert(settings.database == 4);
    return 0;
}
