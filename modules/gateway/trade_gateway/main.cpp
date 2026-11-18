// trade_gateway 进程入口(锚《通信数据结构设计》§2.4 通道拓扑、§2.5 恢复):
// 默认模式建 reports/fanout 通道并等待引擎/行情出现(subscribe_retry 的
// 重试循环天然承担跨进程启动顺序);收到 SIGINT/SIGTERM 后在下一次循环
// 边界优雅退出。--self-check 用带 pid 后缀的 topic 起一对模拟生产者,
// 跑几轮 step 即退出,作为构建树的冒烟用例。
//
// 启动顺序(框架 §5.3):行情网关 → trade_gateway → query_gateway。
// main 不实现跨进程等待,依赖 subscribe_retry(锚 §2.5「重试直至出现」)。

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
#include "trade_gateway/adapter/adapter.hpp"
#include "trade_gateway/core/core.hpp"
#include "trade_gateway/state/state.hpp"
#ifdef LUMIN_GATEWAY_HAS_REDIS
#include "lumin/redis/hiredis_client.hpp"
#include "lumin/redis/redis_cache.hpp"
#endif
#ifdef LUMIN_GATEWAY_HAS_GRPC
#include <grpcpp/grpcpp.h>

#include <memory>

#include "gateway/trade_gateway/grpc_service.h"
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
                         std::string& grpc_addr, std::string& env_file, bool& memory_state,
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
    grpc_addr = lumin::config::string_value(*document, "grpc_addr");
    env_file = lumin::config::string_value(*document, "env_file", "config/env.toml");
    memory_state = lumin::config::boolean_value(*document, "memory_state", true);
    if (const auto* table = lumin::config::table_value(*document, "timing")) {
        timing.heartbeat_ms = lumin::config::integer_value(*table, "heartbeat_ms", timing.heartbeat_ms);
        timing.silence_ms = lumin::config::integer_value(*table, "silence_ms", timing.silence_ms);
        timing.push_timeout_ms = lumin::config::integer_value(*table, "push_timeout_ms", timing.push_timeout_ms);
        timing.retry_ms = lumin::config::integer_value(*table, "retry_ms", timing.retry_ms);
        timing.probe_silence_ms = lumin::config::integer_value(*table, "probe_silence_ms", timing.probe_silence_ms);
    }
    return true;
}

void init_logging()
{
    flux::Config config;
    config.sinks = {flux::make_stdout_sink(stderr)};
    flux::init(std::move(config));
}

int run_default(const std::string& topic_suffix, bool demo, const std::string& grpc_addr,
                const std::string& config_path, bool force_memory, const lumin::gw::Timing& timing)
{
    lumin::gw::TradeGwConfig cfg;
    cfg.type = MemoryType::Shared;
    cfg.topic_suffix = topic_suffix;
    cfg.demo_mode = demo;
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
    std::shared_ptr<lumin::trade_gateway::IStateStore> rpc_state =
        std::make_shared<lumin::trade_gateway::MemoryStateStore>();
#ifdef LUMIN_GATEWAY_HAS_REDIS
    std::unique_ptr<lumin::redis::HiredisClient> redis_client;
    std::unique_ptr<lumin::redis::RedisCache> redis_cache;
    std::shared_ptr<lumin::trade_gateway::RedisStateStore> redis_child_state;
    std::shared_ptr<lumin::trade_gateway::RedisStateStore> redis_rpc_state;
#endif
    if (!force_memory) {
        if (std::ifstream config_probe(config_path); config_probe.good()) {
            const auto config = lumin::config::load_env(config_path);
            if (!config) {
                log_line("trade-gateway", "invalid config: " + config_path);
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
            if (!redis_client->ping()) {
                log_line("trade-gateway", "Redis connection lost while loading state cache");
                return 1;
            }
            redis_child_state = std::make_shared<lumin::trade_gateway::RedisStateStore>(*redis_cache, "state");
            redis_rpc_state = std::make_shared<lumin::trade_gateway::RedisStateStore>(*redis_cache, "rpc_state");
            child_state = redis_child_state;
            rpc_state = redis_rpc_state;
            log_line("trade-gateway", "Redis state backend ready at " + settings.host + ":" +
                                      std::to_string(settings.port));
#else
            (void)settings;
            log_line("trade-gateway", "Redis config found but hiredis is unavailable; using memory state");
#endif
        }
    }
    auto child_adapter = std::make_shared<lumin::trade_gateway::MockAdapter>();
    if (demo) child_adapter->set_place_mode(lumin::trade_gateway::MockAdapter::PlaceMode::kFill);
    auto child_core = std::make_unique<lumin::trade_gateway::GatewayCore>(child_adapter, child_state);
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
    log_line("trade-gateway", "ready");
    // SPSC readers align to the producer's current write position on attach.
    // Wait for the strategy heartbeat before publishing demo controls so the
    // create/start pair cannot be skipped during process startup.
    bool demo_pending = demo;
    uint64_t demo_not_before_mono_ns = 0;

#ifdef LUMIN_GATEWAY_HAS_GRPC
    std::shared_ptr<lumin::trade_gateway::MockAdapter> grpc_adapter;
    std::unique_ptr<lumin::trade_gateway::GatewayCore> grpc_core;
    std::unique_ptr<lumin::gw::TradeGatewayGrpcService> grpc_service;
    std::unique_ptr<grpc::Server> grpc_server;
    if (!grpc_addr.empty()) {
        grpc_adapter = std::make_shared<lumin::trade_gateway::MockAdapter>();
        grpc_core = std::make_unique<lumin::trade_gateway::GatewayCore>(grpc_adapter, rpc_state);
        grpc_core->start();
        grpc_service = std::make_unique<lumin::gw::TradeGatewayGrpcService>(
            *grpc_core, [&app](const lumin::wire::ExecutionReport& report) {
                return app.enqueue_external_report(report);
            }, [&app](const lumin::wire::EntityCtrl& control) {
                return app.enqueue_entity_control(control);
            });
        grpc::ServerBuilder builder;
        builder.AddListeningPort(grpc_addr, grpc::InsecureServerCredentials());
        // The implementation serves two generated services, each with its
        // own grpc::Service base subobject.
        builder.RegisterService(static_cast<lumin::trading::v1::OrderService::Service*>(grpc_service.get()));
        builder.RegisterService(static_cast<lumin::trading::v1::ParentOrderService::Service*>(grpc_service.get()));
        grpc_server = builder.BuildAndStart();
        if (!grpc_server) {
            log_line("trade-gateway", "gRPC server failed to bind: " + grpc_addr);
            return 1;
        }
        log_line("trade-gateway", "gRPC write ingress ready at " + grpc_addr);
    }
#else
    if (!grpc_addr.empty()) {
        log_line("trade-gateway", "gRPC support is not compiled into this build");
        return 2;
    }
#endif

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
#ifdef LUMIN_GATEWAY_HAS_GRPC
    if (grpc_server) grpc_server->Shutdown();
    if (grpc_core) grpc_core->stop();
#endif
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
    std::string grpc_addr;
    std::string env_file;
    bool force_memory = true;
    lumin::gw::Timing timing;
    std::string config_error;
    if (!load_runtime_config(config_file, topic_suffix, demo, grpc_addr, env_file, force_memory, timing, config_error)) {
        FLUX_ERROR(flux::get("trade-gateway"), "invalid config {}: {}", config_file, config_error);
        flux::shutdown();
        return 2;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    const int result = run_default(topic_suffix, demo, grpc_addr, env_file, force_memory, timing);
    flux::shutdown();
    return result;
}
