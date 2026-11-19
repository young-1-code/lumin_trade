#include "lumin/t0_strategy/process.hpp"
#include "lumin/t0_strategy/shared_transport.hpp"
#include "lumin/config/env.hpp"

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
    g_process = &process;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    const int result = process.run();
    if (result != 0) FLUX_ERROR(flux::get("t0-strategy"), "process stopped with error {}", result);
    flux::shutdown();
    return result;
}
