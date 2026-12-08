#include "trade_manager/persistence/mysql_repository.h"
#include "trade_manager/command/manager.h"
#include "trade_manager/projection/projector.h"
#include "comm/id_registry.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <atomic>
#include <thread>
#include <vector>

namespace {

using namespace lumin::trade_manager;
using namespace lumin;

uint64_t test_id(uint64_t base, uint64_t offset)
{
    return base + offset;
}

int fail(const char* message, int code = 1)
{
    std::cerr << "trade-manager MySQL integration failed: " << message << '\n';
    return code;
}

}  // namespace

int main()
{
    const char* url = std::getenv("LUMIN_TRADE_MANAGER_MYSQL_URL");
    if (url == nullptr || *url == '\0') {
        std::cout << "trade-manager MySQL integration skipped: set LUMIN_TRADE_MANAGER_MYSQL_URL\n";
        return 77;
    }

    // Keep every invocation isolated even when CTest launches this binary
    // immediately after another invocation. Millisecond-derived IDs can
    // collide in that case and make an otherwise healthy outbox claim look
    // like a storage failure.
    const uint64_t base = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    MysqlTradeRepository::Config config;
    config.url = url;
    std::string error;
    auto repository = MysqlTradeRepository::open(config, error);
    if (!repository) return fail(error.c_str());

    TradeManagerCore manager(repository);
    wire::TradeOrderCommand command{};
    command.command_id = test_id(base, 1);
    command.order_id = test_id(base, 2);
    command.client_order_id = test_id(base, 3);
    command.request_id = test_id(base, 4);
    command.idempotency_hash = test_id(base, 5);
    command.acct_id = 7;
    command.prod_id = 1;
    std::strncpy(command.symbol, "600519", sizeof(command.symbol) - 1);
    command.biz = static_cast<uint8_t>(wire::Biz::kSpot);
    command.side = static_cast<uint8_t>(wire::Side::kBuy);
    command.type = static_cast<uint8_t>(wire::OrdType::kLimit);
    command.price = 1'688'000;
    command.qty = 100;
    command.ts_ns = static_cast<int64_t>(test_id(base, 6));

    // A failed run can leave a pending/retry row in the shared integration
    // schema. Drain those rows first so claim_outbox below is deterministic;
    // this only affects the dedicated test database.
    for (;;) {
        OutboxRecord stale{};
        const int result = repository->claim_outbox(std::numeric_limits<int64_t>::max(), stale);
        if (result == kTmErrNoData) break;
        if (result != 0 || repository->mark_outbox_dispatched(stale.outbox_id, command.ts_ns) != 0) {
            return fail("drain stale outbox");
        }
    }

    CommandAck ack{};
    if (manager.submit_order(command, ack) != 0 || ack.state != CommandState::kDispatchPending) {
        return fail("persist command/order/outbox");
    }
    CommandAck duplicate{};
    if (manager.submit_order(command, duplicate) != 0 || duplicate.duplicate == 0) {
        return fail("command idempotency");
    }

    OutboxRecord outbox{};
    if (repository->claim_outbox(command.ts_ns + 1, outbox) != 0 || outbox.command_id != command.command_id) {
        return fail("claim outbox");
    }
    if (repository->mark_outbox_retry(outbox.outbox_id, 70001, command.ts_ns + 2) != 0 ||
        repository->claim_outbox(command.ts_ns + 2, outbox) != 0) {
        return fail("outbox retry");
    }
    if (repository->mark_outbox_dispatched(outbox.outbox_id, command.ts_ns + 3) != 0) {
        return fail("mark outbox dispatched");
    }
    CommandAck dispatched_ack{};
    if (!repository->get_command_ack(command.command_id, dispatched_ack) ||
        dispatched_ack.state != CommandState::kDispatched) {
        return fail("command state after outbox dispatch");
    }

    TradeProjector projector(repository);
    wire::ExecutionReport report{};
    report.client_order_id = command.client_order_id;
    // The gateway's physical cl_ord_id is distinct from the manager order_id;
    // projection must resolve the existing row via client_order_id.
    report.cl_ord_id = test_id(base, 30);
    report.acct_id = command.acct_id;
    report.prod_id = command.prod_id;
    std::strncpy(report.symbol, "600519", sizeof(report.symbol) - 1);
    report.biz = command.biz;
    report.side = command.side;
    report.report_seq = 1;
    report.rpt_type = static_cast<uint8_t>(wire::RptType::kFill);
    report.price = command.price;
    report.qty = command.qty;
    report.filled_qty = command.qty;
    report.avg_fill_price = command.price;
    report.fill_no = test_id(base, 7);
    report.ts_ns = command.ts_ns + 4;
    bool applied = false;
    if (projector.apply_execution_report(report, test_id(base, 8), applied) != 0 || !applied) {
        return fail("execution report projection");
    }
    if (projector.apply_execution_report(report, test_id(base, 8), applied) != 0 || applied) {
        return fail("execution report idempotency");
    }

    TradeOrder order{};
    if (!repository->get_order(command.order_id, order) || order.state != OrderState::kFilled ||
        order.filled_qty != command.qty || order.cl_ord_id != report.cl_ord_id) {
        return fail("order current projection");
    }
    std::vector<TradeOrder> orders;
    std::vector<TradeFill> fills;
    if (repository->list_orders(command.acct_id, 0, 100, orders) != 0 ||
        repository->list_fills(command.acct_id, command.order_id, 100, fills) != 0 || fills.empty()) {
        return fail("history query");
    }

    StreamCheckpoint checkpoint{};
    checkpoint.stream_name = "lumin.gw.reports";
    checkpoint.source_id = 0;
    checkpoint.boot_id = test_id(base, 9);
    checkpoint.last_seq = 10;
    checkpoint.holes = 1;
    checkpoint.updated_ts_ns = command.ts_ns + 5;
    if (repository->save_checkpoint(checkpoint) != 0) return fail("save checkpoint");
    repository.reset();
    auto reopened = MysqlTradeRepository::open(config, error);
    if (!reopened) return fail(error.c_str());
    StreamCheckpoint loaded{};
    if (reopened->load_checkpoint(checkpoint.stream_name, checkpoint.source_id, loaded) != 0 ||
        loaded.boot_id != checkpoint.boot_id || loaded.last_seq != checkpoint.last_seq) {
        return fail("load checkpoint after reconnect");
    }
    CommandAck after_restart{};
    TradeManagerCore restarted_manager(reopened);
    if (restarted_manager.submit_order(command, after_restart) != 0 || after_restart.duplicate == 0) {
        return fail("command idempotency after reconnect");
    }

    // Exercise the unique-key race with independent connections. The losing
    // transactions must reload the committed ACK instead of returning zeros.
    TradeCommand race_metadata{};
    race_metadata.command_id = test_id(base, 20);
    race_metadata.request_id = test_id(base, 21);
    race_metadata.idempotency_hash = test_id(base, 22);
    race_metadata.order_id = test_id(base, 23);
    race_metadata.kind = TradeCommandKind::kOrder;
    race_metadata.route = TradeRoute::kGateway;
    race_metadata.created_ts_ns = command.ts_ns + 20;
    TradeOrder race_order{};
    race_order.order_id = race_metadata.order_id;
    race_order.client_order_id = test_id(base, 24);
    race_order.acct_id = command.acct_id;
    race_order.prod_id = command.prod_id;
    race_order.symbol = "600519";
    race_order.kind = OrderKind::kOrdinary;
    race_order.side = command.side;
    race_order.type = command.type;
    race_order.price = command.price;
    race_order.qty = command.qty;
    race_order.created_ts_ns = race_metadata.created_ts_ns;
    race_order.updated_ts_ns = race_metadata.created_ts_ns;
    OutboxRecord race_outbox{};
    race_outbox.kind = TradeCommandKind::kOrder;
    race_outbox.route = TradeRoute::kGateway;
    race_outbox.msg_type = static_cast<uint16_t>(comm::MsgType::kTradeOrderCommand);
    race_outbox.payload_size = sizeof(command);
    std::memcpy(race_outbox.payload.data(), &command, sizeof(command));
    std::atomic<int> created{0};
    std::atomic<int> duplicates{0};
    std::atomic<int> failures{0};
    std::vector<std::thread> racers;
    for (int i = 0; i < 8; ++i) {
        racers.emplace_back([&]() {
            std::string open_error;
            auto connection = MysqlTradeRepository::open(config, open_error);
            if (!connection) {
                ++failures;
                return;
            }
            CommandAck race_ack{};
            const int result = connection->persist_command(race_metadata, race_order, race_outbox, race_ack, nullptr);
            if (result == 0 && race_ack.command_id == race_metadata.command_id) {
                ++created;
            } else if (result == kTmErrDuplicate && race_ack.duplicate != 0 && race_ack.command_id != 0 &&
                       race_ack.order_id == race_order.order_id) {
                ++duplicates;
            } else {
                ++failures;
            }
        });
    }
    for (auto& racer : racers) racer.join();
    if (created != 1 || duplicates != 7 || failures != 0) return fail("concurrent idempotency race");

    std::cout << "trade-manager MySQL integration passed commands=" << reopened->command_count()
              << " orders=" << orders.size() << " fills=" << fills.size() << '\n';
    return 0;
}
