#include "lumin/trade_manager/jobs.h"

#include <algorithm>
#include <limits>
#include <unordered_map>

namespace lumin::trade_manager {
namespace {

template <typename T>
bool add_i64(T left, T right, int64_t& output)
{
    const __int128 value = static_cast<__int128>(left) + static_cast<__int128>(right);
    if (value > std::numeric_limits<int64_t>::max() || value < std::numeric_limits<int64_t>::min()) return false;
    output = static_cast<int64_t>(value);
    return true;
}

bool mul_i64(int64_t left, int64_t right, int64_t& output)
{
    const __int128 value = static_cast<__int128>(left) * static_cast<__int128>(right);
    if (value > std::numeric_limits<int64_t>::max() || value < std::numeric_limits<int64_t>::min()) return false;
    output = static_cast<int64_t>(value);
    return true;
}

uint64_t order_key(const TradeOrder& order)
{
    return order.cl_ord_id != 0 ? order.cl_ord_id : order.order_id;
}

uint64_t fill_key(const TradeFill& fill)
{
    return fill.fill_no != 0 ? fill.fill_no : fill.fill_id;
}

bool same_order(const TradeOrder& system, const BrokerOrderFact& broker)
{
    return system.state == broker.state && system.qty == broker.qty &&
           system.filled_qty == broker.filled_qty && system.avg_fill_price == broker.avg_fill_price;
}

bool same_fill(const TradeFill& system, const BrokerFillFact& broker)
{
    return system.order_id == broker.order_key && system.acct_id == broker.acct_id &&
           system.symbol == broker.symbol && system.side == broker.side && system.price == broker.price &&
           system.qty == broker.qty && system.fee == broker.fee;
}

bool add_unique_order(std::unordered_map<uint64_t, BrokerOrderFact>& target,
                      const BrokerOrderFact& value)
{
    return value.order_key != 0 && target.emplace(value.order_key, value).second;
}

bool add_unique_fill(std::unordered_map<uint64_t, BrokerFillFact>& target,
                     const BrokerFillFact& value)
{
    return value.fill_key != 0 && target.emplace(value.fill_key, value).second;
}

bool is_buy(uint8_t side)
{
    return side == static_cast<uint8_t>(wire::Side::kBuy);
}

int64_t signed_qty(uint8_t side, int64_t qty)
{
    return is_buy(side) ? qty : -qty;
}

}  // namespace

TradeLifecycleJobs::TradeLifecycleJobs(std::shared_ptr<TradeRepository> repository)
    : repository_(std::move(repository))
{
}

int TradeLifecycleJobs::reconcile(const SettlementInput& scope,
                                  const std::vector<BrokerOrderFact>& broker_orders,
                                  const std::vector<BrokerFillFact>& broker_fills,
                                  uint64_t batch_id,
                                  ReconciliationBatch& result) const
{
    if (repository_ == nullptr || scope.account_id == 0 || scope.trading_day.empty() || batch_id == 0) {
        return kTmErrInvalidArgument;
    }
    result = {};
    result.batch_id = batch_id;
    result.account_id = scope.account_id;
    result.trading_day = scope.trading_day;

    std::vector<TradeOrder> system_orders;
    if (repository_->list_orders(scope.account_id, 0, 1000, system_orders) != 0) return kTmErrRepository;
    std::vector<TradeFill> system_fills;
    if (repository_->list_fills_range(scope.account_id,
                                      0,
                                      scope.from_ts_ns,
                                      scope.to_ts_ns,
                                      0,
                                      system_fills) != 0)
        return kTmErrRepository;

    std::unordered_map<uint64_t, TradeOrder> system_order_map;
    for (const auto& order : system_orders) system_order_map.emplace(order_key(order), order);
    std::unordered_map<uint64_t, BrokerOrderFact> broker_order_map;
    for (const auto& order : broker_orders) {
        if (!add_unique_order(broker_order_map, order)) return kTmErrInvalidArgument;
    }
    for (const auto& [key, order] : system_order_map) {
        const auto it = broker_order_map.find(key);
        if (it == broker_order_map.end()) {
            result.items.push_back({ReconciliationItemKind::kMissingBrokerOrder, key, 1, 0, "broker order missing"});
        } else if (!same_order(order, it->second)) {
            result.items.push_back({ReconciliationItemKind::kOrderMismatch, key, order.filled_qty, it->second.filled_qty,
                                    "order state/quantity/average price differs"});
        }
    }
    for (const auto& [key, order] : broker_order_map) {
        (void)order;
        if (system_order_map.find(key) == system_order_map.end()) {
            result.items.push_back({ReconciliationItemKind::kMissingSystemOrder, key, 0, 1, "system order missing"});
        }
    }

    std::unordered_map<uint64_t, TradeFill> system_fill_map;
    for (const auto& fill : system_fills) system_fill_map.emplace(fill_key(fill), fill);
    std::unordered_map<uint64_t, BrokerFillFact> broker_fill_map;
    for (const auto& fill : broker_fills) {
        if (!add_unique_fill(broker_fill_map, fill)) return kTmErrInvalidArgument;
    }
    for (const auto& [key, fill] : system_fill_map) {
        const auto it = broker_fill_map.find(key);
        if (it == broker_fill_map.end()) {
            result.items.push_back({ReconciliationItemKind::kMissingBrokerFill, key, 1, 0, "broker fill missing"});
        } else if (!same_fill(fill, it->second)) {
            result.items.push_back({ReconciliationItemKind::kFillMismatch, key, fill.qty, it->second.qty,
                                    "fill account/symbol/side/price/quantity/fee differs"});
        }
    }
    for (const auto& [key, fill] : broker_fill_map) {
        (void)fill;
        if (system_fill_map.find(key) == system_fill_map.end()) {
            result.items.push_back({ReconciliationItemKind::kMissingSystemFill, key, 0, 1, "system fill missing"});
        }
    }
    result.matched = result.items.empty();
    return 0;
}

int TradeLifecycleJobs::settle(const SettlementInput& input, AccountSnapshot& result) const
{
    if (repository_ == nullptr || input.account_id == 0 || input.trading_day.empty()) return kTmErrInvalidArgument;
    result = {};
    result.account_id = input.account_id;
    result.trading_day = input.trading_day;
    result.cash_e4 = input.opening_cash_e4;
    result.positions = input.opening_positions;

    std::vector<TradeFill> fills;
    if (repository_->list_fills_range(input.account_id,
                                      0,
                                      input.from_ts_ns,
                                      input.to_ts_ns,
                                      0,
                                      fills) != 0)
        return kTmErrRepository;
    for (const auto& fill : fills) {
        int64_t turnover = 0;
        if (fill.qty <= 0 || fill.price < 0 || fill.fee < 0 || !mul_i64(fill.price, fill.qty, turnover)) {
            return kTmErrInvalidArgument;
        }
        int64_t cash_delta = 0;
        if (is_buy(fill.side)) {
            if (!add_i64(-turnover, -fill.fee, cash_delta)) return kTmErrInvalidArgument;
        } else {
            if (!add_i64(turnover, -fill.fee, cash_delta)) return kTmErrInvalidArgument;
        }
        if (!add_i64(result.cash_e4, cash_delta, result.cash_e4)) return kTmErrInvalidArgument;
        if (!add_i64(result.turnover_e4, turnover, result.turnover_e4) ||
            !add_i64(result.fee_e4, fill.fee, result.fee_e4))
            return kTmErrInvalidArgument;
        auto& position = result.positions[fill.symbol];
        if (!add_i64(position, signed_qty(fill.side, fill.qty), position)) return kTmErrInvalidArgument;
    }
    for (const auto& [symbol, quantity] : result.positions) {
        const auto mark = input.mark_price_e4.find(symbol);
        if (mark == input.mark_price_e4.end()) return kTmErrInvalidArgument;
        int64_t value = 0;
        if (!mul_i64(mark->second, quantity, value) || !add_i64(result.position_value_e4, value, result.position_value_e4)) {
            return kTmErrInvalidArgument;
        }
    }
    if (!add_i64(result.cash_e4, result.position_value_e4, result.total_asset_e4)) return kTmErrInvalidArgument;
    return 0;
}

int TradeLifecycleJobs::performance(const PerformanceInput& input, PerformanceSnapshot& result) const
{
    if (repository_ == nullptr || input.settlement.account_id == 0 || input.settlement.trading_day.empty() ||
        input.opening_asset_e4 <= 0)
        return kTmErrInvalidArgument;
    AccountSnapshot settlement;
    const int rc = settle(input.settlement, settlement);
    if (rc != 0) return rc;

    // Average-cost lots are sufficient for the MVP and deterministic for a replay.
    std::map<std::string, int64_t> quantity = input.settlement.opening_positions;
    std::map<std::string, int64_t> average_cost;
    for (const auto& [symbol, qty] : quantity) {
        (void)qty;
        const auto mark = input.settlement.mark_price_e4.find(symbol);
        average_cost[symbol] = mark == input.settlement.mark_price_e4.end() ? 0 : mark->second;
    }
    int64_t realized = 0;
    int64_t fees = 0;
    std::vector<TradeFill> fills;
    if (repository_->list_fills_range(input.settlement.account_id,
                                      0,
                                      input.settlement.from_ts_ns,
                                      input.settlement.to_ts_ns,
                                      0,
                                      fills) != 0)
        return kTmErrRepository;
    for (const auto& fill : fills) {
        auto& held = quantity[fill.symbol];
        auto& cost = average_cost[fill.symbol];
        if (is_buy(fill.side)) {
            int64_t old_value = 0;
            int64_t new_value = 0;
            if (!mul_i64(held, cost, old_value) || !mul_i64(fill.qty, fill.price, new_value) ||
                !add_i64(old_value, new_value, old_value) ||
                !add_i64(held, fill.qty, held))
                return kTmErrInvalidArgument;
            if (held != 0) cost = old_value / held;
        } else {
            int64_t pnl = 0;
            if (!mul_i64(fill.qty, fill.price - cost, pnl) || !add_i64(realized, pnl, realized) ||
                !add_i64(held, -fill.qty, held))
                return kTmErrInvalidArgument;
        }
        if (!add_i64(fees, fill.fee, fees)) return kTmErrInvalidArgument;
    }
    int64_t unrealized = 0;
    for (const auto& [symbol, held] : quantity) {
        const auto mark = input.settlement.mark_price_e4.find(symbol);
        if (mark == input.settlement.mark_price_e4.end()) return kTmErrInvalidArgument;
        int64_t pnl = 0;
        if (!mul_i64(held, mark->second - average_cost[symbol], pnl) || !add_i64(unrealized, pnl, unrealized)) {
            return kTmErrInvalidArgument;
        }
    }
    int64_t gross = 0;
    if (!add_i64(realized, unrealized, gross) || !add_i64(gross, -fees, gross)) return kTmErrInvalidArgument;
    result = {};
    result.account_id = input.settlement.account_id;
    result.trading_day = input.settlement.trading_day;
    result.realized_pnl_e4 = realized;
    result.unrealized_pnl_e4 = unrealized;
    result.net_pnl_e4 = gross;
    result.fee_e4 = fees;
    const __int128 return_ppm = (static_cast<__int128>(gross) * 1'000'000) / input.opening_asset_e4;
    if (return_ppm > std::numeric_limits<int64_t>::max() || return_ppm < std::numeric_limits<int64_t>::min()) {
        return kTmErrInvalidArgument;
    }
    result.return_ppm = static_cast<int64_t>(return_ppm);
    return 0;
}

}  // namespace lumin::trade_manager
