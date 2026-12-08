// trade-manager 第一阶段核心编排器。
//
// TradeManagerCore 在 API/worker 线程调用：命令先持久化到 repository，再由
// dispatch_once 投递 outbox。投影入口可由 IPC 消费线程把帧转给 projector；类本身
// 不写 Redis，也不连接柜台。repository 实现必须支持并发调用，单次方法返回后
// 数据已提交或明确失败。

#pragma once

#include <cstdint>
#include <memory>
#include <mutex>

#include "comm/snowflake_id.h"
#include "trade_manager/persistence/repository.h"

namespace lumin::trade_manager {

class OutboxTransport {
public:
    virtual ~OutboxTransport() = default;
    virtual int send(const OutboxRecord& outbox) = 0;
};

class TradeManagerCore {
public:
    explicit TradeManagerCore(std::shared_ptr<TradeRepository> repository);
    ~TradeManagerCore();

    int submit_order(wire::TradeOrderCommand command, CommandAck& ack);
    int submit_cancel(wire::TradeCancelCommand command, CommandAck& ack);
    int submit_entity(wire::TradeEntityCommand command, CommandAck& ack);

    // 一次只领取一个 outbox。返回 kTmErrNoData 表示当前没有到期记录；投递失败
    // 会把记录放回 retry 状态并返回 transport 的错误码。
    int dispatch_once(int64_t now_ns, int64_t retry_delay_ns, OutboxTransport& transport);

    std::shared_ptr<TradeRepository> repository() const { return repository_; }

private:
    uint64_t next_command_id();

    std::shared_ptr<TradeRepository> repository_;
    lumin::comm::SnowflakeIdGenerator id_generator_ =
        lumin::comm::SnowflakeIdGenerator::from_env(4, "LUMIN_PARENT_ID_WORKER_ID");
    std::mutex mutex_;
};

}  // namespace lumin::trade_manager
