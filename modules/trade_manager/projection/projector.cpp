#include "trade_manager/projection/projector.h"

#include "comm/wire/engine_gateway_msgs.h"

namespace lumin::trade_manager {
namespace {

int normalize_duplicate(int result)
{
    return result == kTmErrDuplicate ? 0 : result;
}

OrderState parent_state_to_order_state(uint8_t state)
{
    // 策略状态枚举属于策略进程；manager 只保留可查询的粗粒度状态，未知值
    // 仍落为 pending，原始状态在 event_kind/event 事实中保留。
    switch (state) {
        case 4:
            return OrderState::kFilled;
        case 3:
            return OrderState::kCancelled;
        case 2:
            return OrderState::kRejected;
        default:
            return OrderState::kPending;
    }
}

}  // namespace

TradeProjector::TradeProjector(std::shared_ptr<TradeRepository> repository) : repository_(std::move(repository)) {}

TradeProjector::~TradeProjector() = default;

int TradeProjector::apply_child_order(const wire::ChildOrderMsg& child, uint64_t event_id, bool& applied)
{
    if (repository_ == nullptr) return kTmErrRepository;
    return normalize_duplicate(repository_->record_child_order(child, event_id, applied));
}

int TradeProjector::apply_execution_report(const wire::ExecutionReport& report,
                                           uint64_t event_id,
                                           bool& applied)
{
    if (repository_ == nullptr) return kTmErrRepository;
    return normalize_duplicate(repository_->record_execution_report(report, event_id, applied));
}

int TradeProjector::apply_reservation_event(const wire::ResvEvent& event, uint64_t event_id, bool& applied)
{
    if (repository_ == nullptr) return kTmErrRepository;
    return normalize_duplicate(repository_->record_reservation_event(event, event_id, applied));
}

int TradeProjector::apply_parent_state(const wire::ParentStateMsg& state, uint64_t event_id, bool& applied)
{
    if (repository_ == nullptr || state.parent_id == 0) return kTmErrInvalidArgument;
    TradeOrderEvent event{};
    event.event_id = event_id;
    event.order_id = state.parent_id;
    event.parent_id = state.parent_id;
    event.version = event_id;
    event.state = parent_state_to_order_state(state.state);
    event.event_kind = 2;
    event.filled_qty = state.filled_qty;
    event.avg_fill_price = state.avg_fill_price;
    event.ts_ns = state.ts_ns;
    return normalize_duplicate(repository_->append_order_event(event, applied));
}

int TradeProjector::apply_progress(const wire::ProgressSnapshotMsg& progress,
                                   uint64_t event_id,
                                   bool& applied)
{
    if (repository_ == nullptr || progress.parent_id == 0) return kTmErrInvalidArgument;
    TradeOrderEvent event{};
    event.event_id = event_id;
    event.order_id = progress.parent_id;
    event.parent_id = progress.parent_id;
    event.version = event_id;
    event.state = progress.filled_qty > 0 ? OrderState::kPartFilled : OrderState::kPending;
    event.event_kind = 3;
    event.qty = progress.target_qty;
    event.filled_qty = progress.filled_qty;
    event.avg_fill_price = progress.avg_fill_price;
    event.ts_ns = progress.ts_ns;
    return normalize_duplicate(repository_->append_order_event(event, applied));
}

}  // namespace lumin::trade_manager
