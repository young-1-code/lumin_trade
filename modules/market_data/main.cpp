#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#include <flux/log.hpp>
#include <flux/macros.hpp>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/codec/time.h"
#include "lumin/config/env.hpp"
#include "gateway/common/frame_publisher.h"
#include "market_data/replay/replay_gateway.h"

namespace {
std::atomic<bool> stop{false};
void handle_signal(int) { stop.store(true, std::memory_order_relaxed); }

void init_logging()
{
    flux::Config config;
    config.sinks = {flux::make_stdout_sink(stderr)};
    flux::init(std::move(config));
}

void usage()
{
    std::cout << "lumin-market-data --config FILE\n"
                 "  --self-check runs a built-in Thread-mode fixture\n";
}

bool load_config(const std::string& path, lumin::market_data::ReplayConfig& config, std::string& error)
{
    auto document = lumin::config::load_document(path, &error);
    if (!document) return false;
    config.snapshot_path = lumin::config::string_value(*document, "snapshot_file");
    config.signal_path = lumin::config::string_value(*document, "signal_file");
    const std::string mode = lumin::config::string_value(*document, "mode", "shared");
    // Thread mode is reserved for the in-process self-check. The deployed
    // market-data process must publish over Shared byte_channel so strategy,
    // gateway and query processes can subscribe to the same topics.
    if (mode != "shared") {
        error = "market_data mode must be shared";
        return false;
    }
    config.type = MemoryType::Shared;
    const std::string suffix = lumin::config::string_value(*document, "topic_suffix");
    config.snapshot_topic = std::string(lumin::gw::kTopicMdSnapshot) + suffix;
    config.signal_topic = std::string(lumin::gw::kTopicMdSignal) + suffix;
    config.interval_ms = static_cast<int>(lumin::config::integer_value(*document, "interval_ms", config.interval_ms));
    config.start_delay_ms = static_cast<int>(lumin::config::integer_value(*document, "start_delay_ms", config.start_delay_ms));
    config.once = lumin::config::boolean_value(*document, "once", config.once);
    if (const auto* bars = lumin::config::table_value(*document, "bars")) {
        if (lumin::config::boolean_value(*bars, "enabled", false)) {
            config.bars.journal_file = lumin::config::string_value(*bars, "journal_file");
            const auto mode = lumin::config::string_value(*bars, "timestamp_mode", "utc");
            if (config.bars.journal_file.empty() || (mode != "utc" && mode != "shanghai-local")) {
                error = "bars requires journal_file and timestamp_mode=utc|shanghai-local";
                return false;
            }
            config.bars.legacy_local_timestamps = mode == "shanghai-local";
            config.bars.wall_clock = lumin::config::boolean_value(*bars, "wall_clock", false);
            config.bars.close_delay_ms = lumin::config::integer_value(*bars, "close_delay_ms", 2000);
            if (config.bars.close_delay_ms < 0 || config.bars.close_delay_ms > 60'000) {
                error = "bars.close_delay_ms must be between 0 and 60000";
                return false;
            }
            if (const auto* holidays = (*bars)["holidays"].as_array()) {
                for (const auto& holiday : *holidays) {
                    const auto day = holiday.value<std::string>();
                    if (!day) {
                        error = "bars.holidays must contain date strings";
                        return false;
                    }
                    config.bars.holidays.insert(*day);
                }
            }
        }
    }
    if (const auto* timing = lumin::config::table_value(*document, "timing")) {
        config.timing.heartbeat_ms = lumin::config::integer_value(*timing, "heartbeat_ms", config.timing.heartbeat_ms);
        config.timing.silence_ms = lumin::config::integer_value(*timing, "silence_ms", config.timing.silence_ms);
        config.timing.push_timeout_ms = lumin::config::integer_value(*timing, "push_timeout_ms", config.timing.push_timeout_ms);
        config.timing.retry_ms = lumin::config::integer_value(*timing, "retry_ms", config.timing.retry_ms);
        config.timing.probe_silence_ms = lumin::config::integer_value(*timing, "probe_silence_ms", config.timing.probe_silence_ms);
    }
    if (!config.timing.valid()) {
        error = "timing values must be positive";
        return false;
    }
    if (config.snapshot_path.empty()) {
        error = "snapshot_file is required";
        return false;
    }
    if (config.interval_ms < 0 || config.start_delay_ms < 0) {
        error = "interval_ms and start_delay_ms must be non-negative";
        return false;
    }
    return true;
}

int run_self_check()
{
    const std::string snapshot = "/tmp/lumin-md-self-check.csv";
    const std::string signals = "/tmp/lumin-md-self-check.jsonl";
    {
        std::ofstream out(snapshot);
        out << "symbol,ts_ns,open,high,low,last,pre_close,total_volume,total_amount\n"
               "600519,1730000000000000000,1700,1720,1690,1710,1695,100000,171000000\n";
    }
    {
        std::ofstream out(signals);
        out << "{\"signal_id\":\"00112233445566778899aabbccddeeff\",\"symbol\":\"600519\",\"ts_ns\":1730000000000000000,\"direction\":1,\"confidence_ppm\":900000,\"score\":0.8,\"model_version\":\"fixture-v1\",\"source\":\"timing\"}\n";
    }
    lumin::market_data::ReplayConfig config;
    config.type = MemoryType::Thread;
    config.snapshot_path = snapshot;
    config.signal_path = signals;
    config.snapshot_topic = "md-self-check-snapshot";
    config.signal_topic = "md-self-check-signal";
    config.timing.heartbeat_ms = 60'000;
    lumin::market_data::ReplayGateway<SpscPublisher, SpscSubscriber, SpscPublisher, SpscSubscriber> app;
    std::string error;
    if (app.init(config, &error) != 0) {
        FLUX_ERROR(flux::get("market-data"), "self-check init failed: {}", error);
        return 1;
    }
    SpscSubscriber snapshot_sub;
    SpscSubscriber signal_sub;
    if (snapshot_sub.subscribe(app.snapshot_shm()) != channel_status::kOk ||
        signal_sub.subscribe(app.signal_shm()) != channel_status::kOk) {
        return 1;
    }
    if (app.step(get_ns_monotonic()) != 0 || !app.done()) return 1;
    std::remove(snapshot.c_str());
    std::remove(signals.c_str());
    FLUX_INFO(flux::get("market-data"), "self-check ok: snapshots={} signals={}", app.snapshot_count(),
              app.signal_count());
    return 0;
}

int run(const lumin::market_data::ReplayConfig& config)
{
    lumin::market_data::ReplayGateway<Pulisher, Subscriber, Pulisher, Subscriber> app;
    std::string error;
    if (app.init(config, &error) != 0) {
        FLUX_ERROR(flux::get("market-data"), "{}", error);
        return 1;
    }
    while (!stop.load(std::memory_order_relaxed)) {
        const int result = app.step(get_ns_monotonic());
        if (result != 0) {
            FLUX_ERROR(flux::get("market-data"), "publish failed: {}", result);
            return 1;
        }
        if (app.done() && config.once) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(config.interval_ms));
    }
    return app.finish_bars();
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc == 2 && std::strcmp(argv[1], "--help") == 0) {
        usage();
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--self-check") == 0) {
        init_logging();
        const int result = run_self_check();
        flux::shutdown();
        return result;
    }
    std::string config_path = "config/market_data.toml";
    if (argc == 3 && std::strcmp(argv[1], "--config") == 0) config_path = argv[2];
    else if (argc != 1) { usage(); return 2; }
    // Initialise the shared logger before parsing the deployment config so
    // configuration failures are emitted through the same sink as runtime
    // diagnostics.  The --help/usage paths intentionally remain plain CLI
    // output and return before this point.
    init_logging();
    lumin::market_data::ReplayConfig config;
    std::string error;
    if (!load_config(config_path, config, error)) {
        FLUX_ERROR(flux::get("market-data"), "invalid config {}: {}", config_path, error);
        flux::shutdown();
        return 2;
    }
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    const int result = run(config);
    flux::shutdown();
    return result;
}
