#include <cassert>
#include <fstream>
#include <string>

#include "lumin/config/env.hpp"
#include "lumin/config/grpc_security.hpp"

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

    toml::table grpc_document;
    grpc_document.insert("grpc_tls_cert_file", path);
    grpc_document.insert("grpc_tls_key_file", path);
    grpc_document.insert("grpc_tls_client_ca_file", path);
    grpc_document.insert("grpc_tls_require_client_cert", true);
    {
        std::ofstream output(path);
        output << "-----BEGIN CERTIFICATE-----\ncertificate\n-----END CERTIFICATE-----\n"
               << "-----BEGIN PRIVATE KEY-----\nkey\n-----END PRIVATE KEY-----\n";
    }
    std::string grpc_error;
    lumin::config::GrpcServerSecurity grpc_security;
    assert(lumin::config::load_grpc_server_security(grpc_document, "127.0.0.1:55052", "token",
                                                    grpc_security, grpc_error));
    assert(grpc_security.tls_enabled());
    assert(grpc_security.require_client_certificate);
    toml::table remote_plaintext;
    assert(!lumin::config::load_grpc_server_security(remote_plaintext, "0.0.0.0:55052", "token",
                                                     grpc_security, grpc_error));
    return 0;
}
