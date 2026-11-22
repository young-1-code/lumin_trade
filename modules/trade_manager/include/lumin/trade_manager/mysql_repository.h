// MySQL 生产存储适配器。
//
// 该类只实现 TradeRepository，不把 SQL 泄漏到 manager/projector。编译环境
// 没有 mysqlclient 时仍提供同样的类型，但 open() 会返回空并给出明确错误；
// trade-manager 的生产配置不允许在 storage_mode=mysql 时回退到内存。

#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "lumin/trade_manager/repository.h"

namespace lumin::trade_manager {

class MysqlTradeRepository final : public TradeRepository {
public:
    struct Config {
        std::string url;
        std::string host = "127.0.0.1";
        std::string user;
        std::string password;
        std::string database;
        uint16_t port = 3306;
        uint32_t connect_timeout_seconds = 3;
    };

    // 返回空表示连接或配置失败；error 会包含可供运维定位的原因。
    static std::shared_ptr<MysqlTradeRepository> open(const Config& config, std::string& error);
    ~MysqlTradeRepository() override;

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
    explicit MysqlTradeRepository(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace lumin::trade_manager
