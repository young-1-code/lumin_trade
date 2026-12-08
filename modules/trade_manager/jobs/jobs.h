// trade-manager 盘后任务的可测试领域实现。
//
// 任务只读取 TradeRepository 的历史事实，不进入下单和 IPC 热路径。生产环境
// 可以把结果写入 migrations/001_trade_manager.sql 中定义的事实表；Memory 结果
// 用于 self-check 和离线回放。

#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "trade_manager/persistence/repository.h"

namespace lumin::trade_manager {

enum class ReconciliationItemKind : uint8_t {
    kMissingSystemOrder = 1,
    kMissingBrokerOrder = 2,
    kOrderMismatch = 3,
    kMissingSystemFill = 4,
    kMissingBrokerFill = 5,
    kFillMismatch = 6,
};

struct BrokerOrderFact {
    uint64_t order_key = 0;  // cl_ord_id，柜台没有时使用系统 order_id
    OrderState state = OrderState::kPending;
    int64_t qty = 0;
    int64_t filled_qty = 0;
    int64_t avg_fill_price = 0;
};

struct BrokerFillFact {
    uint64_t fill_key = 0;  // 柜台成交编号
    uint64_t order_key = 0;
    uint32_t acct_id = 0;
    std::string symbol;
    uint8_t side = 0;
    int64_t price = 0;
    int64_t qty = 0;
    int64_t fee = 0;
};

struct ReconciliationItem {
    ReconciliationItemKind kind = ReconciliationItemKind::kOrderMismatch;
    uint64_t object_key = 0;
    int64_t expected = 0;
    int64_t actual = 0;
    std::string detail;
};

struct ReconciliationBatch {
    uint64_t batch_id = 0;
    uint32_t account_id = 0;
    std::string trading_day;
    bool matched = true;
    std::vector<ReconciliationItem> items;
};

struct AccountSnapshot {
    uint32_t account_id = 0;
    std::string trading_day;
    int64_t cash_e4 = 0;
    int64_t position_value_e4 = 0;
    int64_t total_asset_e4 = 0;
    int64_t turnover_e4 = 0;
    int64_t fee_e4 = 0;
    std::map<std::string, int64_t> positions;
};

struct PerformanceSnapshot {
    uint32_t account_id = 0;
    std::string trading_day;
    int64_t realized_pnl_e4 = 0;
    int64_t unrealized_pnl_e4 = 0;
    int64_t net_pnl_e4 = 0;
    int64_t return_ppm = 0;
    int64_t fee_e4 = 0;
};

struct SettlementInput {
    uint32_t account_id = 0;
    std::string trading_day;
    // UTC epoch-nanosecond half-open window [from_ts_ns, to_ts_ns). Keep both
    // zero only for an explicitly unbounded replay; production day-end jobs
    // must set the window so records from other days cannot be included.
    int64_t from_ts_ns = 0;
    int64_t to_ts_ns = 0;
    int64_t opening_cash_e4 = 0;
    std::map<std::string, int64_t> opening_positions;
    std::map<std::string, int64_t> mark_price_e4;
};

struct PerformanceInput {
    SettlementInput settlement;
    int64_t opening_asset_e4 = 0;
};

class TradeLifecycleJobs final {
public:
    explicit TradeLifecycleJobs(std::shared_ptr<TradeRepository> repository);

    // 比较系统当前投影/成交事实与柜台导入事实。重复运行只产生相同的差异集合，
    // 不修改交易状态。
    int reconcile(const SettlementInput& scope,
                  const std::vector<BrokerOrderFact>& broker_orders,
                  const std::vector<BrokerFillFact>& broker_fills,
                  uint64_t batch_id,
                  ReconciliationBatch& result) const;

    // 按成交事实计算日终资金、持仓和费用快照。price/qty/fee 均使用定点整数，
    // 返回值为 0 表示成功，溢出或缺少必要参数时返回 kTmErrInvalidArgument。
    int settle(const SettlementInput& input, AccountSnapshot& result) const;

    // 基于同一组成交和收盘价计算平均成本口径的已实现/未实现收益。
    int performance(const PerformanceInput& input, PerformanceSnapshot& result) const;

private:
    std::shared_ptr<TradeRepository> repository_;
};

}  // namespace lumin::trade_manager
