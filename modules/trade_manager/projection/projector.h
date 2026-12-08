// 实时事件到订单、成交、账务事实的投影入口。
//
// IPC 消费线程只负责解帧并调用这里；方法本身不访问 Redis。repository 以
// event_id 和订单 version 做至少一次投影幂等，重复回放返回 0 且 applied=false。

#pragma once

#include <cstdint>
#include <memory>

#include "trade_manager/persistence/repository.h"

namespace lumin::trade_manager {

class TradeProjector {
public:
    explicit TradeProjector(std::shared_ptr<TradeRepository> repository);
    ~TradeProjector();

    int apply_child_order(const wire::ChildOrderMsg& child, uint64_t event_id, bool& applied);
    int apply_execution_report(const wire::ExecutionReport& report, uint64_t event_id, bool& applied);
    int apply_reservation_event(const wire::ResvEvent& event, uint64_t event_id, bool& applied);
    int apply_parent_state(const wire::ParentStateMsg& state, uint64_t event_id, bool& applied);
    int apply_progress(const wire::ProgressSnapshotMsg& progress, uint64_t event_id, bool& applied);

    std::shared_ptr<TradeRepository> repository() const { return repository_; }

private:
    std::shared_ptr<TradeRepository> repository_;
};

}  // namespace lumin::trade_manager
