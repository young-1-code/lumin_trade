// trade-manager 的持久化边界。
//
// MySQL 适配层只需实现该接口，命令事务、outbox、事实事件和当前订单投影的
// 业务代码无需知道 SQL。MemoryTradeRepository 用于单元测试和本地 self-check，
// 不代表生产存储。

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "lumin/trade_manager/command.h"

namespace lumin::trade_manager {

struct TradeFill {
    uint64_t fill_id = 0;
    uint64_t event_id = 0;
    uint64_t order_id = 0;
    uint64_t cl_ord_id = 0;
    uint64_t fill_no = 0;
    uint32_t acct_id = 0;
    uint32_t prod_id = 0;
    std::string symbol;
    uint8_t side = 0;
    int64_t price = 0;
    int64_t qty = 0;
    int64_t fee = 0;
    int64_t ts_ns = 0;
};

struct TradePositionSnapshot {
    uint32_t acct_id = 0;
    std::string symbol;
    int64_t quantity = 0;
    int64_t available_quantity = 0;
    int64_t average_cost_e4 = 0;
    int64_t mark_price_e4 = 0;
    int64_t market_value_e4 = 0;
    int64_t pnl_e4 = 0;
    int64_t as_of_ts_ns = 0;
};

struct TradeFundsSnapshot {
    uint32_t acct_id = 0;
    int64_t available_e4 = 0;
    int64_t frozen_e4 = 0;
    int64_t market_value_e4 = 0;
    int64_t total_asset_e4 = 0;
    int64_t as_of_ts_ns = 0;
};

struct TradeMarginDebtSnapshot {
    uint32_t acct_id = 0;
    int64_t debt_balance_e4 = 0;
    int64_t interest_e4 = 0;
    uint32_t maintenance_ratio_ppm = 0;
    int64_t as_of_ts_ns = 0;
    bool available = false;
};

struct StreamCheckpoint {
    std::string stream_name;
    uint32_t source_id = 0;
    uint64_t boot_id = 0;
    uint64_t last_seq = 0;
    uint64_t holes = 0;
    int64_t updated_ts_ns = 0;
};

class TradeRepository {
public:
    virtual ~TradeRepository() = default;

    // 同一调用必须原子地产生 command、初始 order 和 outbox。返回 0 表示新建；
    // kTmErrDuplicate 表示幂等键/command_id 已存在，调用方可读取 existing_ack。
    virtual int persist_command(const TradeCommand& command,
                                const TradeOrder& order,
                                const OutboxRecord& outbox,
                                CommandAck& ack,
                                CommandAck* existing_ack) = 0;

    // 领取一个到期的 pending/retry outbox。成功后状态变为 dispatching，调用方
    // 必须随后调用 mark_outbox_dispatched 或 mark_outbox_retry。
    virtual int claim_outbox(int64_t now_ns, OutboxRecord& outbox) = 0;
    virtual int mark_outbox_dispatched(uint64_t outbox_id, int64_t now_ns) = 0;
    virtual int mark_outbox_retry(uint64_t outbox_id, int error_code, int64_t next_attempt_ns) = 0;

    // 事实事件只插入一次；旧 version 可以进入事实表，但不能覆盖当前订单。
    virtual int append_order_event(const TradeOrderEvent& event, bool& applied_to_current) = 0;
    virtual int record_child_order(const wire::ChildOrderMsg& child, uint64_t event_id, bool& applied) = 0;
    virtual int record_execution_report(const wire::ExecutionReport& report,
                                        uint64_t event_id,
                                        bool& applied) = 0;
    virtual int record_reservation_event(const wire::ResvEvent& event, uint64_t event_id, bool& applied) = 0;

    // 历史查询只读当前投影和成交事实；查询结果按 updated/ts 升序返回，
    // limit=0 由实现使用安全默认值。API 层不得把该查询用于实时行情热路径。
    virtual int list_orders(uint64_t account_id,
                            uint64_t parent_id,
                            uint32_t limit,
                            std::vector<TradeOrder>& orders) const = 0;
    virtual int list_fills(uint64_t account_id,
                           uint64_t order_id,
                           uint32_t limit,
                           std::vector<TradeFill>& fills) const = 0;
    // 按成交时间窗口读取事实。from/to 都为 0 时等价于不限制时间；只有一端为 0
    // 时表示单边开区间。盘后任务应优先使用该接口，避免把多个交易日混入结果。
    virtual int list_fills_range(uint64_t account_id,
                                 uint64_t order_id,
                                 int64_t from_ts_ns,
                                 int64_t to_ts_ns,
                                 uint32_t limit,
                                 std::vector<TradeFill>& fills) const = 0;
    virtual int list_positions(uint32_t account_id,
                               uint32_t limit,
                               std::vector<TradePositionSnapshot>& positions) const = 0;
    virtual int get_funds(uint32_t account_id, TradeFundsSnapshot& funds) const = 0;
    virtual int get_margin_debt(uint32_t account_id, TradeMarginDebtSnapshot& debt) const = 0;
    virtual int load_checkpoint(const std::string& stream_name,
                                uint32_t source_id,
                                StreamCheckpoint& checkpoint) const = 0;
    virtual int save_checkpoint(const StreamCheckpoint& checkpoint) = 0;

    // Allocate a stable, monotonically increasing sequence in the shared
    // account×trading-day identifier space.  The idempotency key is persisted
    // with the allocation so a retry (or manager restart) returns the same
    // sequence instead of relying on a probabilistic hash.
    virtual int allocate_scoped_sequence(uint32_t account_id,
                                         uint16_t date_days,
                                         uint8_t id_namespace,
                                         const std::string& idempotency_key,
                                         uint32_t& sequence) = 0;

    virtual size_t command_count() const = 0;
    virtual size_t outbox_count() const = 0;
    virtual size_t pending_outbox_count() const = 0;
    virtual size_t order_event_count() const = 0;
    virtual size_t fill_count() const = 0;
    virtual size_t ledger_count() const = 0;
    virtual bool get_order(uint64_t order_id, TradeOrder& order) const = 0;
    virtual bool get_command_ack(uint64_t command_id, CommandAck& ack) const = 0;
};

class MemoryTradeRepository final : public TradeRepository {
public:
    MemoryTradeRepository();
    ~MemoryTradeRepository() override;

    int persist_command(const TradeCommand& command,
                        const TradeOrder& order,
                        const OutboxRecord& outbox,
                        CommandAck& ack,
                        CommandAck* existing_ack) override;
    int claim_outbox(int64_t now_ns, OutboxRecord& outbox) override;
    int mark_outbox_dispatched(uint64_t outbox_id, int64_t now_ns) override;
    int mark_outbox_retry(uint64_t outbox_id, int error_code, int64_t next_attempt_ns) override;
    int append_order_event(const TradeOrderEvent& event, bool& applied_to_current) override;
    int record_child_order(const wire::ChildOrderMsg& child, uint64_t event_id, bool& applied) override;
    int record_execution_report(const wire::ExecutionReport& report,
                                uint64_t event_id,
                                bool& applied) override;
    int record_reservation_event(const wire::ResvEvent& event, uint64_t event_id, bool& applied) override;

    size_t command_count() const override;
    size_t outbox_count() const override;
    size_t pending_outbox_count() const override;
    size_t order_event_count() const override;
    size_t fill_count() const override;
    size_t ledger_count() const override;
    bool get_order(uint64_t order_id, TradeOrder& order) const override;
    bool get_command_ack(uint64_t command_id, CommandAck& ack) const override;
    int list_orders(uint64_t account_id,
                    uint64_t parent_id,
                    uint32_t limit,
                    std::vector<TradeOrder>& orders) const override;
    int list_fills(uint64_t account_id,
                   uint64_t order_id,
                   uint32_t limit,
                   std::vector<TradeFill>& fills) const override;
    int list_fills_range(uint64_t account_id,
                         uint64_t order_id,
                         int64_t from_ts_ns,
                         int64_t to_ts_ns,
                         uint32_t limit,
                         std::vector<TradeFill>& fills) const override;
    int list_positions(uint32_t account_id,
                       uint32_t limit,
                       std::vector<TradePositionSnapshot>& positions) const override;
    int get_funds(uint32_t account_id, TradeFundsSnapshot& funds) const override;
    int get_margin_debt(uint32_t account_id, TradeMarginDebtSnapshot& debt) const override;
    int load_checkpoint(const std::string& stream_name,
                        uint32_t source_id,
                        StreamCheckpoint& checkpoint) const override;
    int save_checkpoint(const StreamCheckpoint& checkpoint) override;
    int allocate_scoped_sequence(uint32_t account_id,
                                 uint16_t date_days,
                                 uint8_t id_namespace,
                                 const std::string& idempotency_key,
                                 uint32_t& sequence) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace lumin::trade_manager
