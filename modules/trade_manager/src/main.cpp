#include "lumin/trade_manager/ipc.h"
#include "lumin/config/env.hpp"

#include <cstring>
#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <csignal>
#include <string>
#include <thread>

#ifdef LUMIN_TRADE_MANAGER_HAS_GRPC
#include <grpcpp/grpcpp.h>

#include "lumin/trade_manager/grpc_service.h"
#endif

namespace {

using lumin::trade_manager::CommandAck;
using lumin::trade_manager::MemoryTradeRepository;
using lumin::trade_manager::OutboxRecord;
using lumin::trade_manager::OutboxTransport;
using lumin::trade_manager::TradeManagerCore;

std::atomic<bool> g_stop{false};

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
int serve_grpc(const std::string& address, const lumin::trade_manager::IpcConfig& config)
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeManagerCore manager(repository);
    lumin::trade_manager::IpcTransport transport;
    if (transport.init(config) != 0) return 1;
    lumin::trade_manager::IpcEventConsumer event_consumer;
    if (event_consumer.init(config) != 0) return 1;
    lumin::trade_manager::TradeProjector projector(repository);

    lumin::trade_manager::TradeManagerGrpcService service(manager);
    grpc::ServerBuilder builder;
    builder.AddListeningPort(address, grpc::InsecureServerCredentials());
    builder.RegisterService(&service);
    std::unique_ptr<grpc::Server> server = builder.BuildAndStart();
    if (server == nullptr) return 1;
    std::atomic<bool> stop{false};
    std::thread dispatcher([&]() {
        while (!stop.load(std::memory_order_acquire)) {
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
               lumin::trade_manager::IpcTransport& transport)
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeManagerCore manager(repository);
    lumin::trade_manager::IpcEventConsumer event_consumer;
    if (event_consumer.init(config) != 0) return 1;
    lumin::trade_manager::TradeProjector projector(repository);

    while (!g_stop.load(std::memory_order_acquire)) {
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
        (void)manager.dispatch_once(now, 100'000'000, transport);
        (void)event_consumer.poll(projector, 1024);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return 0;
}

bool load_config(const std::string& path, lumin::trade_manager::IpcConfig& config,
                std::string& grpc_addr, std::string& error)
{
    auto document = lumin::config::load_document(path, &error);
    if (!document) return false;
    if (lumin::config::string_value(*document, "mode", "shared") != "shared") {
        error = "trade_manager mode must be shared";
        return false;
    }
    config.topic_suffix = lumin::config::string_value(*document, "topic_suffix");
    grpc_addr = lumin::config::string_value(*document, "grpc_addr");
    if (const auto* table = lumin::config::table_value(*document, "timing")) {
        config.timing.heartbeat_ms = lumin::config::integer_value(*table, "heartbeat_ms", config.timing.heartbeat_ms);
        config.timing.silence_ms = lumin::config::integer_value(*table, "silence_ms", config.timing.silence_ms);
        config.timing.push_timeout_ms = lumin::config::integer_value(*table, "push_timeout_ms", config.timing.push_timeout_ms);
        config.timing.retry_ms = lumin::config::integer_value(*table, "retry_ms", config.timing.retry_ms);
        config.timing.probe_silence_ms = lumin::config::integer_value(*table, "probe_silence_ms", config.timing.probe_silence_ms);
    }
    return true;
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
    lumin::trade_manager::IpcConfig config;
    std::string grpc_addr;
    std::string error;
    if (!load_config(config_file, config, grpc_addr, error)) {
        std::cerr << "invalid trade-manager config " << config_file << ": " << error << '\n';
        return 2;
    }
    lumin::trade_manager::IpcTransport transport;
    if (transport.init(config) != 0) {
        std::cerr << "trade-manager IPC init failed\n";
        return 1;
    }
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
#ifdef LUMIN_TRADE_MANAGER_HAS_GRPC
    if (!grpc_addr.empty()) return serve_grpc(grpc_addr, config);
#endif
    return run_worker(config, transport);
}
