#include "lumin/t0_strategy/process.hpp"
#include "lumin/t0_strategy/shared_transport.hpp"
#include "lumin/config/env.hpp"
#ifdef LUMIN_T0_HAS_REDIS
#include "lumin/redis/hiredis_client.hpp"
#endif

#include <flux/log.hpp>
#include <flux/macros.hpp>

#include <csignal>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>

namespace {
lumin::t0::T0Process* g_process = nullptr;

void init_logging()
{
    flux::Config config;
    config.sinks = {flux::make_stdout_sink(stderr)};
    flux::init(std::move(config));
}

void handle_signal(int) {
    if (g_process != nullptr) g_process->request_stop();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << "lumin_t0_strategy_process --config FILE\n";
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--self-check") return 0;
    init_logging();
    std::string config_file = "config/t0_strategy.toml";
    if (argc == 3 && std::strcmp(argv[1], "--config") == 0) config_file = argv[2];
    else if (argc != 1) {
        FLUX_ERROR(flux::get("t0-strategy"), "only --config FILE is accepted");
        flux::shutdown();
        return 2;
    }
    std::string error;
    auto document = lumin::config::load_document(config_file, &error);
    if (!document) {
        FLUX_ERROR(flux::get("t0-strategy"), "invalid config {}: {}", config_file, error);
        flux::shutdown();
        return 2;
    }
    if (lumin::config::string_value(*document, "mode", "shared") != "shared") {
        FLUX_ERROR(flux::get("t0-strategy"), "only shared mode is supported");
        flux::shutdown();
        return 2;
    }
    lumin::t0::SharedTransport::Config transport_config;
    transport_config.topic_suffix = lumin::config::string_value(*document, "topic_suffix");
    if (const auto* timing = lumin::config::table_value(*document, "timing")) {
        transport_config.timing.heartbeat_ms = lumin::config::integer_value(*timing, "heartbeat_ms", transport_config.timing.heartbeat_ms);
        transport_config.timing.silence_ms = lumin::config::integer_value(*timing, "silence_ms", transport_config.timing.silence_ms);
        transport_config.timing.push_timeout_ms = lumin::config::integer_value(*timing, "push_timeout_ms", transport_config.timing.push_timeout_ms);
        transport_config.timing.retry_ms = lumin::config::integer_value(*timing, "retry_ms", transport_config.timing.retry_ms);
        transport_config.timing.probe_silence_ms = lumin::config::integer_value(*timing, "probe_silence_ms", transport_config.timing.probe_silence_ms);
    }
    auto transport = std::make_unique<lumin::t0::SharedTransport>(transport_config);
    if (transport->init(&error) != 0) {
        FLUX_ERROR(flux::get("t0-strategy"), "shared transport init failed: {}", error);
        flux::shutdown();
        return 1;
    }
    lumin::t0::T0Process process(std::move(transport));
    const bool recover = lumin::config::boolean_value(*document, "recover", true);
    const std::string wal_path = lumin::config::string_value(*document, "wal_path");
    const bool redis_state = lumin::config::boolean_value(*document, "redis_state", false);
    const std::string redis_key = lumin::config::string_value(*document, "redis_key", "t0/wal");
#ifdef LUMIN_T0_HAS_REDIS
    std::unique_ptr<lumin::redis::HiredisClient> redis_client;
    std::unique_ptr<lumin::redis::RedisCache> redis_cache;
    std::unique_ptr<lumin::t0::RedisJournal> redis_journal;
#endif
    if (redis_state) {
#ifdef LUMIN_T0_HAS_REDIS
        const std::string env_file = lumin::config::string_value(*document, "env_file", "config/env.toml");
        const auto env = lumin::config::load_env(env_file);
        if (!env) {
            FLUX_ERROR(flux::get("t0-strategy"), "cannot load Redis environment {}", env_file);
            flux::shutdown();
            return 2;
        }
        lumin::redis::HiredisConfig redis_config;
        redis_config.host = env->redis.host;
        redis_config.port = env->redis.port;
        redis_config.password = env->redis.password;
        redis_config.database = env->redis.database;
        redis_client = std::make_unique<lumin::redis::HiredisClient>(redis_config);
        if (!redis_client->ping()) {
            FLUX_ERROR(flux::get("t0-strategy"), "Redis state probe failed; refusing startup");
            flux::shutdown();
            return 1;
        }
        redis_cache = std::make_unique<lumin::redis::RedisCache>(*redis_client, "lumin:t0:");
        redis_journal = std::make_unique<lumin::t0::RedisJournal>(*redis_cache, redis_key);
        if (!process.configure_redis(redis_journal.get(), recover, &error)) {
            FLUX_ERROR(flux::get("t0-strategy"), "Redis WAL recovery failed: {}", error);
            flux::shutdown();
            return 1;
        }
#else
        FLUX_ERROR(flux::get("t0-strategy"), "redis_state=true but this build has no hiredis support");
        flux::shutdown();
        return 2;
#endif
    } else if (!wal_path.empty() && !process.configure_wal(wal_path, recover, &error)) {
        FLUX_ERROR(flux::get("t0-strategy"), "WAL recovery failed: {}", error);
        flux::shutdown();
        return 1;
    }
    g_process = &process;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    const int result = process.run();
    if (result != 0) FLUX_ERROR(flux::get("t0-strategy"), "process stopped with error {}", result);
    flux::shutdown();
    return result;
}
