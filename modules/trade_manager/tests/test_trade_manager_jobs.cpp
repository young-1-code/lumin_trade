#include "trade_manager/jobs/jobs.h"
#include "trade_manager/command/manager.h"
#include "trade_manager/projection/projector.h"

#include <cassert>
#include <cstring>
#include <memory>

namespace {

using lumin::trade_manager::CommandAck;
using lumin::trade_manager::MemoryTradeRepository;
using lumin::trade_manager::OrderState;
using lumin::trade_manager::PerformanceInput;
using lumin::trade_manager::TradeLifecycleJobs;
using lumin::trade_manager::TradeManagerCore;

lumin::wire::TradeOrderCommand make_order()
{
    lumin::wire::TradeOrderCommand command{};
    command.acct_id = 7;
    command.prod_id = 1;
    std::strncpy(command.symbol, "600519", sizeof(command.symbol) - 1);
    command.biz = static_cast<uint8_t>(lumin::wire::Biz::kSpot);
    command.side = static_cast<uint8_t>(lumin::wire::Side::kBuy);
    command.type = static_cast<uint8_t>(lumin::wire::OrdType::kLimit);
    command.price = 100;
    command.qty = 10;
    command.ts_ns = 1;
    return command;
}

void test_settlement_performance_and_reconciliation()
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeManagerCore manager(repository);
    auto command = make_order();
    CommandAck ack{};
    assert(manager.submit_order(command, ack) == 0);

    lumin::trade_manager::TradeProjector projector(repository);
    lumin::wire::ExecutionReport report{};
    report.client_order_id = ack.order_id;
    report.cl_ord_id = ack.order_id;
    report.acct_id = command.acct_id;
    report.prod_id = command.prod_id;
    std::strncpy(report.symbol, "600519", sizeof(report.symbol) - 1);
    report.biz = command.biz;
    report.side = command.side;
    report.report_seq = 1;
    report.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    report.price = command.price;
    report.qty = command.qty;
    report.filled_qty = command.qty;
    report.avg_fill_price = command.price;
    report.fill_no = 7001;
    report.ts_ns = 2;
    bool applied = false;
    assert(projector.apply_execution_report(report, 8001, applied) == 0 && applied);

    TradeLifecycleJobs jobs(repository);
    lumin::trade_manager::SettlementInput settlement;
    settlement.account_id = command.acct_id;
    settlement.trading_day = "2026-11-18";
    settlement.from_ts_ns = 1;
    settlement.to_ts_ns = 3;
    settlement.opening_cash_e4 = 100'000;
    settlement.mark_price_e4["600519"] = 120;
    lumin::trade_manager::AccountSnapshot account;
    assert(jobs.settle(settlement, account) == 0);
    assert(account.cash_e4 == 99'000);
    assert(account.positions.at("600519") == 10);
    assert(account.position_value_e4 == 1'200);
    assert(account.total_asset_e4 == 100'200);
    assert(account.turnover_e4 == 1'000);

    PerformanceInput performance_input;
    performance_input.settlement = settlement;
    performance_input.opening_asset_e4 = 100'000;
    lumin::trade_manager::PerformanceSnapshot performance;
    assert(jobs.performance(performance_input, performance) == 0);
    assert(performance.realized_pnl_e4 == 0);
    assert(performance.unrealized_pnl_e4 == 200);
    assert(performance.net_pnl_e4 == 200);
    assert(performance.return_ppm == 2'000);

    lumin::trade_manager::BrokerOrderFact broker_order;
    broker_order.order_key = ack.order_id;
    broker_order.state = OrderState::kFilled;
    broker_order.qty = command.qty;
    broker_order.filled_qty = command.qty;
    broker_order.avg_fill_price = command.price;
    lumin::trade_manager::BrokerFillFact broker_fill;
    broker_fill.fill_key = report.fill_no;
    broker_fill.order_key = ack.order_id;
    broker_fill.acct_id = command.acct_id;
    broker_fill.symbol = "600519";
    broker_fill.side = command.side;
    broker_fill.price = command.price;
    broker_fill.qty = command.qty;
    lumin::trade_manager::ReconciliationBatch batch;
    assert(jobs.reconcile(settlement, {broker_order}, {broker_fill}, 9001, batch) == 0);
    assert(batch.matched && batch.items.empty());

    broker_fill.qty = 9;
    assert(jobs.reconcile(settlement, {broker_order}, {broker_fill}, 9002, batch) == 0);
    assert(!batch.matched && batch.items.size() == 1);
}

}  // namespace

int main()
{
    test_settlement_performance_and_reconciliation();
    return 0;
}
