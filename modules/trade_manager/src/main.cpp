#include "lumin/trade_manager/ipc.h"
#include "lumin/trade_manager/mysql_repository.h"
#include "lumin/config/env.hpp"
#include "lumin/config/grpc_security.hpp"

#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <csignal>
#include <string>
#include <thread>

#include <flux/log.hpp>
#include <flux/macros.hpp>

#ifdef LUMIN_TRADE_MANAGER_HAS_GRPC
#include <grpcpp/grpcpp.h>

#include "lumin/trade_manager/grpc_service.h"
#include "../../gateway/common/grpc_server_credentials.h"
#endif

namespace {

using lumin::trade_manager::CommandAck;
using lumin::trade_manager::MemoryTradeRepository;
using lumin::trade_manager::OutboxRecord;
using lumin::trade_manager::OutboxTransport;
using lumin::trade_manager::TradeManagerCore;
using lumin::trade_manager::TradeRepository;

std::atomic<bool> g_stop{false};

void init_logging()
{
    flux::Config config;
    config.sinks = {flux::make_stdout_sink(stderr)};
    flux::init(std::move(config));
}

void handle_signal(int) { g_stop.store(true, std::memory_order_release); }

class SelfCheckTransport final : public OutboxTransport {
public:
    int send(const OutboxRecord& outbox) override
    {
        ++sent;
        last = outbox;
        return 0;
    }

    int sent = 0;
    OutboxRecord last{};
};

int self_check()
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeManagerCore manager(repository);

    lumin::wire::TradeOrderCommand command{};
    command.command_id = 1;
    command.order_id = 1001;
    command.request_id = 9001;
    command.idempotency_hash = 0x1234;
    command.acct_id = 7;
    command.prod_id = 1;
    std::strncpy(command.symbol, "600519", sizeof(command.symbol) - 1);
    command.biz = static_cast<uint8_t>(lumin::wire::Biz::kSpot);
    command.side = static_cast<uint8_t>(lumin::wire::Side::kBuy);
    command.type = static_cast<uint8_t>(lumin::wire::OrdType::kLimit);
    command.price = 1'688'000;
    command.qty = 100;
    command.ts_ns = 1;

    CommandAck ack{};
    if (manager.submit_order(command, ack) != 0 || ack.command_id != command.command_id) return 1;
    if (repository->command_count() != 1 || repository->outbox_count() != 1) return 2;

    CommandAck duplicate{};
    if (manager.submit_order(command, duplicate) != 0 || duplicate.duplicate == 0) return 3;
    if (repository->command_count() != 1 || repository->pending_outbox_count() != 1) return 4;

    SelfCheckTransport transport;
    if (manager.dispatch_once(2, 100, transport) != 0 || transport.sent != 1) return 5;
    if (repository->pending_outbox_count() != 0) return 6;

    lumin::trade_manager::TradeProjector projector(repository);
    lumin::wire::ExecutionReport report{};
    report.client_order_id = command.client_order_id;
    report.cl_ord_id = command.order_id;
    report.parent_id = 0;
    report.report_seq = 10;
    report.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    report.qty = 100;
    report.filled_qty = 100;
    report.price = command.price;
    report.avg_fill_price = command.price;
    report.fill_no = 11;
    bool applied = false;
    if (projector.apply_execution_report(report, 2, applied) != 0 || !applied) return 7;
    if (projector.apply_execution_report(report, 2, applied) != 0 || applied) return 8;
    if (repository->fill_count() != 1) return 9;
    return 0;
}

#ifdef LUMIN_TRADE_MANAGER_HAS_GRPC
int serve_grpc(const std::string& address,
               const lumin::trade_manager::IpcConfig& config,
               lumin::trade_manager::IpcTransport& transport,
               std::shared_ptr<TradeRepository> repository,
               const std::string& auth_token,
               const lumin::config::GrpcServerSecurity& security)
{
    TradeManagerCore manager(repository);
    lumin::trade_manager::IpcEventConsumer event_consumer;
    lumin::trade_manager::TradeProjector projector(repository);

    lumin::trade_manager::TradeManagerGrpcService service(manager, auth_token);
    lumin::trade_manager::TradeHistoryGrpcService history_service(repository, auth_token);
    lumin::trade_manager::TradeAccountQueryGrpcService account_query_service(repository, auth_token);
    lumin::trade_manager::TradeOperationalQueryGrpcService operational_query_service(repository, auth_token);
    grpc::ServerBuilder builder;
    builder.AddListeningPort(address, lumin::gw::grpc_server_credentials(security));
    builder.RegisterService(&service);
    builder.RegisterService(&history_service);
    builder.RegisterService(&account_query_service);
    builder.RegisterService(&operational_query_service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (server == nullptr) {
        FLUX_ERROR(flux::get("trade-manager"), "gRPC server failed to bind at {}", address);
        return 1;
    }
    FLUX_INFO(flux::get("trade-manager"), "gRPC command/history/account-query/operational-query services ready at {}", address);
    std::atomic<bool> stop{false};
    std::thread dispatcher([&]() {
        while (!stop.load(std::memory_order_acquire)) {
            if (!event_consumer.initialized()) {
                if (event_consumer.try_init(config) != 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(std::max<int64_t>(config.timing.retry_ms, 1)));
                    continue;
                }
                FLUX_INFO(flux::get("trade-manager"), "downstream Shared event channels ready");
            }
            const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
            (void)manager.dispatch_once(now, 100'000'000, transport);
            (void)event_consumer.poll(projector, 1024);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    std::thread shutdown_watcher([&]() {
        while (!g_stop.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        server->Shutdown();
    });
    server->Wait();
    g_stop.store(true, std::memory_order_release);
    stop.store(true, std::memory_order_release);
    dispatcher.join();
    if (shutdown_watcher.joinable()) shutdown_watcher.join();
    return 0;
}
#endif

int run_worker(const lumin::trade_manager::IpcConfig& config,
               lumin::trade_manager::IpcTransport& transport,
               std::shared_ptr<TradeRepository> repository)
{
    TradeManagerCore manager(repository);
    lumin::trade_manager::IpcEventConsumer event_consumer;
    lumin::trade_manager::TradeProjector projector(repository);

    while (!g_stop.load(std::memory_order_acquire)) {
        if (!event_consumer.initialized()) {
            if (event_consumer.try_init(config) != 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(std::max<int64_t>(config.timing.retry_ms, 1)));
                continue;
            }
            FLUX_INFO(flux::get("trade-manager"), "downstream Shared event channels ready");
        }
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
        (void)manager.dispatch_once(now, 100'000'000, transport);
        (void)event_consumer.poll(projector, 1024);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return 0;
}

struct RuntimeConfig {
    lumin::trade_manager::IpcConfig ipc;
    std::string grpc_addr;
    std::string grpc_token;
    lumin::config::GrpcServerSecurity grpc_security;
    std::string storage_mode = "memory";
    std::string env_file = "config/env.toml";
    bool require_persistent_storage = false;
};

bool load_config(const std::string& path, RuntimeConfig& runtime, std::string& error)
{
    auto document = lumin::config::load_document(path, &error);
    if (!document) return false;
    if (lumin::config::string_value(*document, "mode", "shared") != "shared") {
        error = "trade_manager mode must be shared";
        return false;
    }
    runtime.ipc.topic_suffix = lumin::config::string_value(*document, "topic_suffix");
    runtime.ipc.enable_t0 = lumin::config::boolean_value(*document, "t0_enabled", false);
    runtime.grpc_addr = lumin::config::string_value(*document, "grpc_addr");
    runtime.grpc_token = lumin::config::string_value(*document, "grpc_token");
    if (const char* token = std::getenv("LUMIN_TRADE_MANAGER_GRPC_TOKEN"); token != nullptr) {
        runtime.grpc_token = token;
    }
    if (!lumin::config::load_grpc_server_security(*document, runtime.grpc_addr, runtime.grpc_token,
                                                  runtime.grpc_security, error)) return false;
    runtime.storage_mode = lumin::config::string_value(*document, "storage_mode", "memory");
    runtime.env_file = lumin::config::string_value(*document, "env_file", "config/env.toml");
    runtime.require_persistent_storage = lumin::config::boolean_value(*document, "require_persistent_storage", false);
    if (runtime.storage_mode != "memory" && runtime.storage_mode != "mysql") {
        error = "storage_mode must be memory or mysql";
        return false;
    }
    if (const auto* table = lumin::config::table_value(*document, "timing")) {
        runtime.ipc.timing.heartbeat_ms = lumin::config::integer_value(*table, "heartbeat_ms", runtime.ipc.timing.heartbeat_ms);
        runtime.ipc.timing.silence_ms = lumin::config::integer_value(*table, "silence_ms", runtime.ipc.timing.silence_ms);
        runtime.ipc.timing.push_timeout_ms = lumin::config::integer_value(*table, "push_timeout_ms", runtime.ipc.timing.push_timeout_ms);
        runtime.ipc.timing.retry_ms = lumin::config::integer_value(*table, "retry_ms", runtime.ipc.timing.retry_ms);
        runtime.ipc.timing.probe_silence_ms = lumin::config::integer_value(*table, "probe_silence_ms", runtime.ipc.timing.probe_silence_ms);
    }
    if (!runtime.ipc.timing.valid()) {
        error = "timing values must be positive";
        return false;
    }
    return true;
}

std::shared_ptr<TradeRepository> open_repository(const RuntimeConfig& runtime, std::string& error)
{
    if (runtime.storage_mode == "memory") {
        if (runtime.require_persistent_storage) {
            error = "require_persistent_storage=true cannot use storage_mode=memory";
            return {};
        }
        return std::make_shared<MemoryTradeRepository>();
    }
    const auto env = lumin::config::load_env(runtime.env_file);
    if (!env || env->data_base.empty()) {
        error = "storage_mode=mysql requires a valid env_file data_base URL: " + runtime.env_file;
        return {};
    }
    lumin::trade_manager::MysqlTradeRepository::Config mysql;
    mysql.url = env->data_base;
    auto repository = lumin::trade_manager::MysqlTradeRepository::open(mysql, error);
    if (!repository) return {};
    return repository;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && std::string(argv[1]) == "--self-check") return self_check();
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << "lumin-trade-manager --config FILE\n";
        return 0;
    }
    std::string config_file = "config/trade_manager.toml";
    if (argc == 3 && std::string(argv[1]) == "--config") config_file = argv[2];
    else if (argc != 1) {
        std::cerr << "usage: lumin-trade-manager --config FILE\n";
        return 2;
    }
    RuntimeConfig runtime;
    std::string error;
    if (!load_config(config_file, runtime, error)) {
        init_logging();
        FLUX_ERROR(flux::get("trade-manager"), "invalid config {}: {}", config_file, error);
        flux::shutdown();
        return 2;
    }
    auto repository = open_repository(runtime, error);
    if (!repository) {
        init_logging();
        FLUX_ERROR(flux::get("trade-manager"), "storage initialization failed: {}", error);
        flux::shutdown();
        return 2;
    }
    init_logging();
    FLUX_INFO(flux::get("trade-manager"), "starting with config {} storage_mode={}", config_file, runtime.storage_mode);
    lumin::trade_manager::IpcTransport transport;
    if (transport.init(runtime.ipc) != 0) {
        FLUX_ERROR(flux::get("trade-manager"), "IPC initialization failed");
        flux::shutdown();
        return 1;
    }
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
#ifndef LUMIN_TRADE_MANAGER_HAS_GRPC
    // A configured gRPC address is part of the northbound contract.  Do not
    // silently fall back to a worker-only process when this build lacks the
    // gRPC runtime: the BFF would otherwise see a healthy process while every
    // order request fails at the connection boundary.
    if (!runtime.grpc_addr.empty()) {
        FLUX_ERROR(flux::get("trade-manager"),
                   "gRPC address {} is configured but this build has no gRPC support",
                   runtime.grpc_addr);
        flux::shutdown();
        return 2;
    }
#endif
#ifdef LUMIN_TRADE_MANAGER_HAS_GRPC
    if (!runtime.grpc_addr.empty()) {
        const int result = serve_grpc(runtime.grpc_addr, runtime.ipc, transport, repository, runtime.grpc_token, runtime.grpc_security);
        flux::shutdown();
        return result;
    }
#endif
    FLUX_INFO(flux::get("trade-manager"), "worker ready; gRPC command service disabled");
    const int result = run_worker(runtime.ipc, transport, repository);
    FLUX_INFO(flux::get("trade-manager"), "worker stopped");
    flux::shutdown();
    return result;
}
