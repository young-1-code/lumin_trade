// trade_gateway 进程入口(锚《通信数据结构设计》§2.4 通道拓扑、§2.5 恢复):
// 默认模式建 reports/fanout 通道并等待引擎/行情出现(subscribe_retry 的
// 重试循环天然承担跨进程启动顺序);收到 SIGINT/SIGTERM 后在下一次循环
// 边界优雅退出。--self-check 用带 pid 后缀的 topic 起一对模拟生产者,
// 跑几轮 step 即退出,作为构建树的冒烟用例。
//
// 默认脚本启动顺序为 trade-manager → 行情网关 → strategy-engine →
// trade_gateway → query_gateway；main 不实现跨进程等待，依赖 subscribe_retry
// (锚 §2.5「重试直至出现」)，所以顺序可按部署器调整。

#include <unistd.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <thread>

#include <flux/log.hpp>
#include <flux/macros.hpp>

// byte_channel 是只读依赖(独立仓库):-Wsign-compare 静默圈定在 include 处。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/codec/time.h"
#include "gateway/common/frame_publisher.h"
#include "gateway/common/topics.h"
#include "gateway/trade_gateway/child_bridge.h"
#include "gateway/trade_gateway/reservation_ledger.h"
#include "gateway/trade_gateway/trade_gw_app.h"
#include "lumin/config/env.hpp"
#include "trade_gateway/adapter/stock/stock.hpp"
#include "trade_gateway/core/account_manager.hpp"
#ifdef LUMIN_GATEWAY_WITH_LDP
#include "trade_gateway/business/stock/ldp/ldp.hpp"
#endif
#ifdef LUMIN_GATEWAY_WITH_CTP
#include "trade_gateway/business/futures/ctp/ctp.hpp"
#endif
#include "trade_gateway/core/core.hpp"
#include "trade_gateway/state/state.hpp"
#ifdef LUMIN_GATEWAY_HAS_REDIS
#include "lumin/redis/hiredis_client.hpp"
#include "lumin/redis/redis_cache.hpp"
#endif
namespace {

std::atomic<bool> g_stop{false};

void on_signal(int)
{
    g_stop.store(true, std::memory_order_relaxed);
}

void log_line(const char* tag, const std::string& message)
{
    auto& logger = flux::get(tag);
    FLUX_INFO(logger, "{}: {}", tag, message);
}

void print_help()
{
    std::printf(
        "lumin-trade-gw: trade_gateway 骨架(双进程拆分)\n"
        "  subscribe: %s, %s\n"
        "  publish:   %s, %s\n"
        "  usage:     lumin-trade-gw --config FILE\n"
        "  defaults:  heartbeat=1000ms silence=3000ms push_timeout=200ms retry=100ms\n",
        lumin::gw::kTopicEngEvt, lumin::gw::kTopicMdSnapshot, lumin::gw::kTopicGwReports, lumin::gw::kTopicGwFanout);
}

bool load_runtime_config(const std::string& path, std::string& topic_suffix, bool& demo,
                         std::string& env_file, bool& use_memory_state,
                         bool& t0_enabled,
                         std::string& ldp_runtime_path, std::string& ldp_sdk_version,
                         std::string& ctp_runtime_path, std::string& ctp_sdk_version,
                         lumin::gw::Timing& timing, std::string& error)
{
    auto document = lumin::config::load_document(path, &error);
    if (!document) return false;
    const std::string mode = lumin::config::string_value(*document, "mode", "shared");
    if (mode != "shared") {
        error = "trade_gateway mode must be shared";
        return false;
    }
    topic_suffix = lumin::config::string_value(*document, "topic_suffix");
    demo = lumin::config::boolean_value(*document, "demo_mode", false);
    t0_enabled = lumin::config::boolean_value(*document, "t0_enabled", false);
    env_file = lumin::config::string_value(*document, "env_file", "config/env.toml");
    if (const auto* sdk = lumin::config::table_value(*document, "sdk")) {
        if (const auto* ldp = lumin::config::table_value(*sdk, "ldp")) {
            ldp_runtime_path = lumin::config::string_value(*ldp, "runtime_path");
            ldp_sdk_version = lumin::config::string_value(*ldp, "version", "ldp");
        }
        if (const auto* ctp = lumin::config::table_value(*sdk, "ctp")) {
            ctp_runtime_path = lumin::config::string_value(*ctp, "runtime_path");
            ctp_sdk_version = lumin::config::string_value(*ctp, "version", "ctp");
        }
    }
    // Redis is the durable production backend. Keep the explicit memory switch
    // for local smoke runs, but default to Redis when the option is omitted.
    use_memory_state = lumin::config::boolean_value(*document, "memory_state", false);
    if (const auto* table = lumin::config::table_value(*document, "timing")) {
        timing.heartbeat_ms = lumin::config::integer_value(*table, "heartbeat_ms", timing.heartbeat_ms);
        timing.silence_ms = lumin::config::integer_value(*table, "silence_ms", timing.silence_ms);
        timing.push_timeout_ms = lumin::config::integer_value(*table, "push_timeout_ms", timing.push_timeout_ms);
        timing.retry_ms = lumin::config::integer_value(*table, "retry_ms", timing.retry_ms);
        timing.probe_silence_ms = lumin::config::integer_value(*table, "probe_silence_ms", timing.probe_silence_ms);
    }
    if (!timing.valid()) {
        error = "timing values must be positive";
        return false;
    }
    return true;
}

void init_logging()
{
    flux::Config config;
    config.sinks = {flux::make_stdout_sink(stderr)};
    flux::init(std::move(config));
}

int run_default(const std::string& topic_suffix, bool demo, const std::string& env_file,
                bool use_memory_state, bool t0_enabled,
                const std::string& ldp_runtime_path, const std::string& ldp_sdk_version,
                const std::string& ctp_runtime_path, const std::string& ctp_sdk_version,
                const lumin::gw::Timing& timing)
{
    lumin::gw::TradeGwConfig cfg;
    cfg.type = MemoryType::Shared;
    cfg.topic_suffix = topic_suffix;
    cfg.demo_mode = demo;
    cfg.t0_enabled = t0_enabled;
    cfg.resequence_external_reports = true;
    cfg.timing = timing;

    log_line("trade-gateway", "starting (Shared; waiting for engine/md via subscribe retry)" +
                                  (topic_suffix.empty() ? std::string{} : " suffix=" + topic_suffix));
    lumin::gw::TradeGwApp app;
    const int init_result = app.init(cfg);
    if (init_result != 0) {
        log_line("trade-gateway", "init failed, refusing to start: " + std::to_string(init_result));
        return 1;
    }

    std::shared_ptr<lumin::trade_gateway::IStateStore> child_state =
        std::make_shared<lumin::trade_gateway::MemoryStateStore>();
#ifdef LUMIN_GATEWAY_HAS_REDIS
    std::unique_ptr<lumin::redis::HiredisClient> redis_client;
    std::unique_ptr<lumin::redis::RedisCache> redis_cache;
    std::shared_ptr<lumin::trade_gateway::RedisStateStore> redis_child_state;
#endif
    if (!use_memory_state) {
        std::ifstream config_probe(env_file);
        if (!config_probe.good()) {
            log_line("trade-gateway", "Redis state requested but env file is unavailable: " + env_file);
            return 2;
        }
        const auto config = lumin::config::load_env(env_file);
        if (!config) {
            log_line("trade-gateway", "invalid Redis env config: " + env_file);
            return 2;
        }
        const auto& settings = config->redis;
#ifdef LUMIN_GATEWAY_HAS_REDIS
            lumin::redis::HiredisConfig redis_config;
            redis_config.host = settings.host;
            redis_config.port = settings.port;
            redis_config.password = settings.password;
            redis_config.database = settings.database;
            redis_client = std::make_unique<lumin::redis::HiredisClient>(std::move(redis_config));
            if (!redis_client->ping()) {
                log_line("trade-gateway", "Redis connection failed; refusing stateful startup");
                return 1;
            }
            redis_cache = std::make_unique<lumin::redis::RedisCache>(*redis_client, "lumin:gateway:");
            if (!redis_cache->durable_load_ok() || !redis_client->ping()) {
                log_line("trade-gateway", "Redis state scan failed or connection lost; refusing stateful startup");
                return 1;
            }
            redis_child_state = std::make_shared<lumin::trade_gateway::RedisStateStore>(*redis_cache, "state");
            child_state = redis_child_state;
            log_line("trade-gateway", "Redis state backend ready at " + settings.host + ":" +
                                      std::to_string(settings.port));
#else
            (void)settings;
            log_line("trade-gateway", "Redis state requested but hiredis is unavailable");
            return 2;
#endif
    }
    auto stock_runtime = std::make_shared<lumin::trade_gateway::FakeStockRuntime>();
    if (demo) stock_runtime->set_place_mode(lumin::trade_gateway::FakeStockRuntime::PlaceMode::kFill);
    auto account_manager = std::make_shared<lumin::trade_gateway::AccountAdapterManager>();
    if (!account_manager->register_stock_runtime(lumin::trade_gateway::Vendor::kMock, stock_runtime).ok()) {
        log_line("trade-gateway", "failed to register stock runtime");
        return 1;
    }
#ifdef LUMIN_GATEWAY_WITH_LDP
    (void)lumin::trade_gateway::register_ldp_runtime(*account_manager);
#endif
#ifdef LUMIN_GATEWAY_WITH_CTP
    (void)lumin::trade_gateway::register_ctp_runtime(*account_manager);
#endif
    if (demo) {
        lumin::trade_gateway::AccountLoginRequest login;
        login.account = {lumin::trade_gateway::AssetClass::kStock, lumin::gw::TradeGwApp::kDemoAccountId};
        login.vendor = lumin::trade_gateway::Vendor::kMock;
        login.sdk_version = "fake-mock-v1";
        login.stock.account = login.account;
        login.stock.user_id = "demo";
        login.stock.password = "demo";
        if (!account_manager->login(login).ok()) {
            log_line("trade-gateway", "demo account login failed");
            return 1;
        }
    }
    auto child_core = std::make_unique<lumin::trade_gateway::GatewayCore>(account_manager, child_state);
    if (!child_core->persistence_healthy()) {
        log_line("trade-gateway", "order state recovery failed; refusing startup");
        return 1;
    }
    child_core->start();
    lumin::gw::ReservationLedger reservations;
#ifdef LUMIN_GATEWAY_HAS_REDIS
    // Reservation balances and idempotency keys live outside GatewayCore's
    // order snapshot, so restore them before wiring child-order handlers.
    // The ledger callback commits every successful mutation synchronously;
    // a restart therefore cannot replay a reserve request against stale
    // in-memory balances.
    if (redis_cache) {
        std::string reservation_snapshot;
        if (redis_cache->get("reservations", reservation_snapshot)) {
            if (!reservations.restore(reservation_snapshot)) {
                log_line("trade-gateway", "invalid reservation snapshot; refusing stateful startup");
                return 1;
            }
        }
        reservations.set_persist_callback([cache = redis_cache.get(), &reservations] {
            if (!cache->put_sync("reservations", reservations.serialize())) {
                // A reservation mutation without a durable snapshot is unsafe:
                // stop the process before accepting another child order.
                log_line("trade-gateway", "reservation snapshot commit failed; stopping stateful gateway");
                g_stop.store(true, std::memory_order_relaxed);
            }
        });
    }
#endif
    lumin::gw::ChildOrderBridge child_bridge(app, *child_core, &reservations);
    app.set_child_order_handler([&child_bridge](const lumin::wire::ChildOrderMsg& child) {
        return child_bridge.on_child_order(child);
    });
    app.set_child_cancel_handler([&child_bridge](const lumin::wire::ChildCancelMsg& child) {
        return child_bridge.on_child_cancel(child);
    });
    app.set_reservation_handler([&reservations](const lumin::wire::ResvRequest& request,
                                                lumin::wire::ResvEvent& event) {
        return reservations.apply(request, event);
    });
    app.set_account_login_handler([&account_manager, &ldp_runtime_path, &ldp_sdk_version,
                                   &ctp_runtime_path, &ctp_sdk_version](const lumin::wire::TradeAccountLoginCommand& command,
                                                                        lumin::wire::GatewayAccountSessionReport& report) {
        lumin::trade_gateway::AccountLoginRequest login;
        login.account = {static_cast<lumin::trade_gateway::AssetClass>(command.asset_class), command.fund_account_id};
        login.vendor = static_cast<lumin::trade_gateway::Vendor>(command.vendor);
        login.request_id = command.request_id;
        if (login.account.asset_class == lumin::trade_gateway::AssetClass::kStock) {
            login.sdk_version = ldp_sdk_version;
            login.runtime_path = ldp_runtime_path;
        } else {
            login.sdk_version = ctp_sdk_version;
            login.runtime_path = ctp_runtime_path;
        }
        if (login.sdk_version.empty()) login.sdk_version = "external";
        login.stock.account = login.account;
        login.stock.request_id = command.request_id;
        login.stock.user_id.assign(command.user_id, strnlen(command.user_id, sizeof(command.user_id)));
        login.stock.password.assign(command.password, strnlen(command.password, sizeof(command.password)));
        login.stock.branch_id.assign(command.branch_id, strnlen(command.branch_id, sizeof(command.branch_id)));
        login.stock.server.assign(command.server, strnlen(command.server, sizeof(command.server)));
        login.stock.auth_code.assign(command.auth_code, strnlen(command.auth_code, sizeof(command.auth_code)));
        login.futures.account = login.account;
        login.futures.request_id = command.request_id;
        login.futures.user_id = login.stock.user_id;
        login.futures.password = login.stock.password;
        login.futures.broker_id = command.broker_id;
        login.futures.server = login.stock.server;
        login.futures.auth_code = login.stock.auth_code;
        const auto result = account_manager->login(login);
        report.state = result.ok() ? static_cast<uint8_t>(lumin::trade_gateway::AdapterState::kConnected)
                                   : static_cast<uint8_t>(lumin::trade_gateway::AdapterState::kDisconnected);
        report.result_code = static_cast<uint32_t>(result.code);
        report.vendor_error_code = result.vendor_error_code;
        std::strncpy(report.message, result.message.c_str(), sizeof(report.message) - 1);
        return 0;
    });
    app.set_account_logout_handler([&account_manager](const lumin::wire::TradeAccountLogoutCommand& command,
                                                      lumin::wire::GatewayAccountSessionReport& report) {
        const auto account = lumin::trade_gateway::FundAccountKey{
            static_cast<lumin::trade_gateway::AssetClass>(command.asset_class), command.fund_account_id};
        const auto result = account_manager->logout(account);
        report.state = static_cast<uint8_t>(lumin::trade_gateway::AdapterState::kDisconnected);
        report.result_code = static_cast<uint32_t>(result.code);
        report.vendor_error_code = result.vendor_error_code;
        std::strncpy(report.message, result.message.c_str(), sizeof(report.message) - 1);
        return 0;
    });
    log_line("trade-gateway", "ready");
    // SPSC readers align to the producer's current write position on attach.
    // Wait for the strategy heartbeat before publishing demo controls so the
    // create/start pair cannot be skipped during process startup.
    bool demo_pending = demo;
    uint64_t demo_not_before_mono_ns = 0;

    while (!g_stop.load(std::memory_order_relaxed)) {
        const int step_result = app.step(get_ns_monotonic());
        if (step_result != 0) {
            log_line("trade-gateway", "fatal step error, stopping: " + std::to_string(step_result));
            return 1;
        }
        if (demo_pending && app.engine_boot_id() != 0) {
            // Allow the strategy process a short scheduling window after its
            // first heartbeat to finish entering its run loop. This protects
            // against a heartbeat observed while the child is still flushing
            // startup state, while keeping the demo deterministic on macOS.
            if (demo_not_before_mono_ns == 0) {
                demo_not_before_mono_ns = get_ns_monotonic() + 300'000'000ULL;
            }
        }
        if (demo_pending && demo_not_before_mono_ns != 0 &&
            get_ns_monotonic() >= demo_not_before_mono_ns) {
            const int demo_result = app.start_demo(lumin::codec::epoch_ns_now());
            if (demo_result != 0) {
                log_line("trade-gateway", "demo control injection failed: " + std::to_string(demo_result));
                return 1;
            }
            demo_pending = false;
            log_line("trade-gateway", "demo order injected");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    log_line("trade-gateway", "stopped by signal; md_frames=" + std::to_string(app.md_frame_count()) +
                                  " engine_messages=" + std::to_string(app.engine_msg_count()) +
                                  " demo_orders=" + std::to_string(app.demo_order_count()) +
                                  " demo_reports=" + std::to_string(app.demo_report_count()) +
                                  " reservation_events=" + std::to_string(app.reservation_event_count()));
    child_core->stop();
    return 0;
}

// 冒烟:自建引擎/行情模拟生产者(Shared),让 subscribe_retry 立即成功。
// 退出前 unlink 本次 pid 后缀的全部 Shared 文件,避免残留累积。
int run_self_check()
{
    const std::string suffix = "--pid-" + std::to_string(::getpid());
    const std::string engine_topic = std::string(lumin::gw::kTopicEngEvt) + suffix;
    const std::string md_topic = std::string(lumin::gw::kTopicMdSnapshot) + suffix;

    int result = 0;
    {
        SpscPublisher engine_producer;
        Pulisher md_producer;
        SpscPublisher manager_producer;
        if (engine_producer.create(lumin::gw::kCapEngEvt, engine_topic, MemoryType::Shared) != channel_status::kOk ||
            md_producer.create(lumin::gw::kCapMdSnapshot, md_topic, MemoryType::Shared) != channel_status::kOk ||
            manager_producer.create(lumin::gw::kCapTmGatewayCmd,
                                    std::string(lumin::gw::kTopicTmGatewayCmd) + suffix,
                                    MemoryType::Shared) != channel_status::kOk) {
            log_line("trade-gateway", "self-check: failed to create simulated producers");
            return 1;
        }

        lumin::gw::TradeGwConfig cfg;
        cfg.type = MemoryType::Shared;
        cfg.topic_suffix = suffix;
        lumin::gw::TradeGwApp app;
        result = app.init(cfg);
        if (result == 0) {
            for (int i = 0; i < 3 && result == 0; ++i) {
                result = app.step(get_ns_monotonic());
            }
        }
    }

    for (const char* base : {lumin::gw::kTopicEngEvt, lumin::gw::kTopicGwReports, lumin::gw::kTopicGwFanout,
                             lumin::gw::kTopicMdSnapshot, lumin::gw::kTopicTmGatewayCmd}) {
        const std::string topic = std::string(base) + suffix;
        ::unlink(lumin::gw::detail::shared_path_for_topic(topic).c_str());
    }

    if (result != 0) {
        log_line("trade-gateway", "self-check failed: " + std::to_string(result));
        return 1;
    }
    log_line("trade-gateway", "self-check ok");
    return 0;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && std::strcmp(argv[1], "--help") == 0) {
        print_help();
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "--self-check") == 0) {
        init_logging();
        const int result = run_self_check();
        flux::shutdown();
        return result;
    }
    init_logging();
    std::string config_file = "config/trade_gateway.toml";
    if (argc == 3 && std::strcmp(argv[1], "--config") == 0) config_file = argv[2];
    else if (argc != 1) {
        print_help();
        flux::shutdown();
        return 2;
    }
    std::string topic_suffix;
    bool demo = false;
    std::string env_file;
    bool use_memory_state = false;
    bool t0_enabled = false;
    std::string ldp_runtime_path;
    std::string ldp_sdk_version;
    std::string ctp_runtime_path;
    std::string ctp_sdk_version;
    lumin::gw::Timing timing;
    std::string config_error;
    if (!load_runtime_config(config_file, topic_suffix, demo, env_file, use_memory_state, t0_enabled,
                             ldp_runtime_path, ldp_sdk_version, ctp_runtime_path, ctp_sdk_version,
                             timing, config_error)) {
        FLUX_ERROR(flux::get("trade-gateway"), "invalid config {}: {}", config_file, config_error);
        flux::shutdown();
        return 2;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    const int result = run_default(topic_suffix, demo, env_file, use_memory_state, t0_enabled,
                                   ldp_runtime_path, ldp_sdk_version, ctp_runtime_path, ctp_sdk_version, timing);
    flux::shutdown();
    return result;
}
