// query_gateway 进程入口(锚《通信数据结构设计》§2.4/§2.5):只读消费
// lumin.gw.fanout,重建副本供 BFF/gRPC 查询。默认模式在 trade_gateway
// 未启动时由 subscribe_retry 阻塞等待;SIGINT/SIGTERM 在循环边界优雅停。
// --self-check 自建 fanout 模拟生产者,跑几轮 step 作为冒烟用例。
//
// 启动顺序(框架 §5.3):行情网关 → trade_gateway → query_gateway。
// 本进程可先于 trade 启动:重试订阅会等到 fanout 通道出现。

#include <unistd.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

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

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int)
{
    g_stop.store(true, std::memory_order_relaxed);
}

void log_line(const char* tag, const std::string& message)
{
    std::fprintf(stderr, "[%lld] %s: %s\n", static_cast<long long>(lumin::codec::epoch_ns_now()), tag, message.c_str());
}

void print_help()
{
    std::printf(
        "lumin-query-gw: query_gateway 骨架(只读副本)\n"
        "  subscribe: %s\n"
        "  usage:     lumin-query-gw [--help|--self-check] [--topic-suffix SUFFIX]\n"
        "  defaults:  silence=3000ms retry=100ms\n",
        lumin::gw::kTopicGwFanout);
}

int run_default()
{
    lumin::gw::QueryGwConfig cfg;
    cfg.type = MemoryType::Shared;

    log_line("query-gateway", "starting (Shared; waiting for fanout via subscribe retry)");
    lumin::gw::QueryGwApp app;
    const int init_result = app.init(cfg);
    if (init_result != 0) {
        log_line("query-gateway", "init failed, refusing to start: " + std::to_string(init_result));
        return 1;
    }
    log_line("query-gateway", "ready");

    while (!g_stop.load(std::memory_order_relaxed)) {
        const int step_result = app.step(get_ns_monotonic());
        if (step_result != 0) {
            log_line("query-gateway", "fatal step error, stopping: " + std::to_string(step_result));
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    log_line("query-gateway", "stopped by signal; fills=" + std::to_string(app.fill_count()));
    return 0;
}

// 冒烟:自建 fanout 模拟生产者(Shared),让 subscribe_retry 立即成功;
// 退出前 unlink pid 后缀 shm,避免 /dev/shm 残留累积。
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
        return run_self_check();
    }
    std::string topic_suffix;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--topic-suffix") == 0 && i + 1 < argc) {
            topic_suffix = argv[++i];
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", argv[i]);
            print_help();
            return 2;
        }
    }

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    if (!topic_suffix.empty()) {
        // The process entry points use a small local override so parallel
        // replay runs cannot share a live byte_channel topic by accident.
        return [&topic_suffix]() {
            lumin::gw::QueryGwConfig cfg;
            cfg.type = MemoryType::Shared;
            cfg.topic_suffix = topic_suffix;
            log_line("query-gateway", "starting (Shared; topic suffix=" + topic_suffix + ")");
            lumin::gw::QueryGwApp app;
            const int init_result = app.init(cfg);
            if (init_result != 0) {
                log_line("query-gateway", "init failed, refusing to start: " + std::to_string(init_result));
                return 1;
            }
            log_line("query-gateway", "ready");
            while (!g_stop.load(std::memory_order_relaxed)) {
                const int step_result = app.step(get_ns_monotonic());
                if (step_result != 0) {
                    log_line("query-gateway", "fatal step error, stopping: " + std::to_string(step_result));
                    return 1;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            log_line("query-gateway", "stopped by signal; fills=" + std::to_string(app.fill_count()));
            return 0;
        }();
    }
    return run_default();
}
