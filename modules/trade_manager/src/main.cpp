#include "lumin/trade_manager/ipc.h"

#include <cstring>
#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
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
int serve_grpc(const std::string& address)
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeManagerCore manager(repository);
    lumin::trade_manager::IpcTransport transport;
    lumin::trade_manager::IpcConfig config;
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
    server->Wait();
    stop.store(true, std::memory_order_release);
    dispatcher.join();
    return 0;
}
#endif

}  // namespace

int main(int argc, char** argv)
{
    if (argc > 1 && std::string(argv[1]) == "--self-check") return self_check();
    if (argc > 1 && std::string(argv[1]) == "--shared") {
        lumin::trade_manager::IpcTransport transport;
        lumin::trade_manager::IpcConfig config;
        if (argc > 2) config.topic_suffix = argv[2];
        const int result = transport.init(config);
        if (result != 0) {
            std::cerr << "trade-manager IPC init failed: " << result << '\n';
            return 1;
        }
        std::cout << "lumin-trade-manager IPC command publishers ready\n";
        return 0;
    }
#ifdef LUMIN_TRADE_MANAGER_HAS_GRPC
    if (argc > 1 && std::string(argv[1]) == "--grpc-addr") {
        const std::string address = argc > 2 ? argv[2] : "127.0.0.1:19992";
        return serve_grpc(address);
    }
#endif
    std::cout << "usage: lumin-trade-manager --self-check | --shared [topic_suffix]"
#ifdef LUMIN_TRADE_MANAGER_HAS_GRPC
              << " | --grpc-addr [host:port]"
#endif
              << '\n';
    return 0;
}
