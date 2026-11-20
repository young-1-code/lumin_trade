// query_gateway 进程入口(锚《通信数据结构设计》§2.4/§2.5):只读消费
// lumin.gw.fanout,重建副本供 BFF/gRPC 查询。默认模式在 trade_gateway
// 未启动时由 subscribe_retry 阻塞等待;SIGINT/SIGTERM 在循环边界优雅停。
// --self-check 自建 fanout 模拟生产者,跑几轮 step 作为冒烟用例。
//
// 默认脚本启动顺序为 trade-manager → 行情网关 → strategy-engine →
// trade_gateway → query_gateway；本进程可先于 trade 启动，重试订阅会等到
// fanout 通道出现。

#include <unistd.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include <flux/log.hpp>
#include <flux/macros.hpp>

#ifdef LUMIN_GATEWAY_HAS_GRPC_QUERY
#include <grpcpp/grpcpp.h>

#include <memory>

#include "gateway/query_gateway/grpc_query_service.h"
#endif

// byte_channel 是只读依赖(独立仓库):-Wsign-compare 静默圈定在 include 处。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/codec/time.h"
#include "gateway/common/frame_publisher.h"
#include "gateway/common/topics.h"
#include "gateway/query_gateway/query_gw_app.h"
#include "lumin/config/env.hpp"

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
        "lumin-query-gw: query_gateway 骨架(只读副本)\n"
        "  subscribe: %s\n"
        "  usage:     lumin-query-gw --config FILE\n"
        "  defaults:  silence=3000ms retry=100ms\n",
        lumin::gw::kTopicGwFanout);
}

bool load_runtime_config(const std::string& path, std::string& topic_suffix, std::string& grpc_addr, std::string& grpc_token,
                         lumin::gw::Timing& timing, std::string& error)
{
    auto document = lumin::config::load_document(path, &error);
    if (!document) return false;
    if (lumin::config::string_value(*document, "mode", "shared") != "shared") {
        error = "query_gateway mode must be shared";
        return false;
    }
    topic_suffix = lumin::config::string_value(*document, "topic_suffix");
    grpc_addr = lumin::config::string_value(*document, "grpc_addr");
    grpc_token = lumin::config::string_value(*document, "grpc_token");
    if (const char* token = std::getenv("LUMIN_QUERY_GATEWAY_GRPC_TOKEN"); token != nullptr) {
        grpc_token = token;
    }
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

bool grpc_address_is_loopback(const std::string& address)
{
    const auto separator = address.rfind(':');
    std::string host = separator == std::string::npos ? address : address.substr(0, separator);
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
    return host == "127.0.0.1" || host == "localhost" || host == "::1";
}

int run_default(const std::string& topic_suffix, const std::string& grpc_addr, const std::string& grpc_token,
                const lumin::gw::Timing& timing)
{
    if (!grpc_addr.empty() && !grpc_address_is_loopback(grpc_addr) && grpc_token.empty()) {
        log_line("query-gateway", "refusing non-loopback gRPC without grpc_token");
        return 2;
    }
    lumin::gw::QueryGwConfig cfg;
    cfg.type = MemoryType::Shared;
    cfg.topic_suffix = topic_suffix;
    cfg.timing = timing;

    log_line("query-gateway", "starting (Shared; waiting for fanout via subscribe retry)" +
                                  (topic_suffix.empty() ? std::string{} : " suffix=" + topic_suffix));
    lumin::gw::QueryGwApp app;
    const int init_result = app.init(cfg);
    if (init_result != 0) {
        log_line("query-gateway", "init failed, refusing to start: " + std::to_string(init_result));
        return 1;
    }
    log_line("query-gateway", "ready");

#ifdef LUMIN_GATEWAY_HAS_GRPC_QUERY
    std::unique_ptr<lumin::gw::QueryGatewayReportService> grpc_service;
    std::unique_ptr<lumin::gw::QueryGatewayQueryService> grpc_query_service;
    std::unique_ptr<grpc::Server> grpc_server;
    if (!grpc_addr.empty()) {
        grpc_service = std::make_unique<lumin::gw::QueryGatewayReportService>(app, grpc_token);
        grpc_query_service = std::make_unique<lumin::gw::QueryGatewayQueryService>(app, grpc_token);
        grpc::ServerBuilder builder;
        builder.AddListeningPort(grpc_addr, grpc::InsecureServerCredentials());
        builder.RegisterService(grpc_service.get());
        builder.RegisterService(grpc_query_service.get());
        grpc_server = builder.BuildAndStart();
        if (!grpc_server) {
            log_line("query-gateway", "gRPC server failed to bind: " + grpc_addr);
            return 1;
        }
        log_line("query-gateway", "ReportStream gRPC ready at " + grpc_addr);
    }
#else
    if (!grpc_addr.empty()) {
        log_line("query-gateway", "gRPC support is not compiled into this build");
        return 2;
    }
#endif

    while (!g_stop.load(std::memory_order_relaxed)) {
        const int step_result = app.step(get_ns_monotonic());
        if (step_result != 0) {
            log_line("query-gateway", "fatal step error, stopping: " + std::to_string(step_result));
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    log_line("query-gateway", "stopped by signal; fills=" + std::to_string(app.fill_count()));
#ifdef LUMIN_GATEWAY_HAS_GRPC_QUERY
    if (grpc_server) grpc_server->Shutdown();
#endif
    return 0;
}

// 冒烟:自建 fanout 模拟生产者(Shared),让 subscribe_retry 立即成功;
// 退出前 unlink pid 后缀的 Shared 文件,避免残留累积。
int run_self_check()
{
    const std::string suffix = "--pid-" + std::to_string(::getpid());
    const std::string fanout_topic = std::string(lumin::gw::kTopicGwFanout) + suffix;

    int result = 0;
    {
        Pulisher fanout_producer;
        if (fanout_producer.create(lumin::gw::kCapGwFanout, fanout_topic, MemoryType::Shared) != channel_status::kOk) {
            log_line("query-gateway", "self-check: failed to create simulated fanout producer");
            return 1;
        }

        lumin::gw::QueryGwConfig cfg;
        cfg.type = MemoryType::Shared;
        cfg.topic_suffix = suffix;
        lumin::gw::QueryGwApp app;
        result = app.init(cfg);
        if (result == 0) {
            for (int i = 0; i < 3 && result == 0; ++i) {
                result = app.step(get_ns_monotonic());
            }
        }
    }
    ::unlink(lumin::gw::detail::shared_path_for_topic(fanout_topic).c_str());

    if (result != 0) {
        log_line("query-gateway", "self-check failed: " + std::to_string(result));
        return 1;
    }
    log_line("query-gateway", "self-check ok");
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
    std::string config_file = "config/query_gateway.toml";
    if (argc == 3 && std::strcmp(argv[1], "--config") == 0) config_file = argv[2];
    else if (argc != 1) {
        print_help();
        flux::shutdown();
        return 2;
    }
    std::string topic_suffix;
    std::string grpc_addr;
    std::string grpc_token;
    lumin::gw::Timing timing;
    std::string config_error;
    if (!load_runtime_config(config_file, topic_suffix, grpc_addr, grpc_token, timing, config_error)) {
        FLUX_ERROR(flux::get("query-gateway"), "invalid config {}: {}", config_file, config_error);
        flux::shutdown();
        return 2;
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    const int result = run_default(topic_suffix, grpc_addr, grpc_token, timing);
    flux::shutdown();
    return result;
}
