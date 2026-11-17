#include "lumin/strategy_engine/process.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>

#include "comm/id_registry.h"

namespace lumin::strategy {
namespace {

constexpr int64_t kNanosPerMilli = 1'000'000LL;
constexpr int64_t kPpm = 1'000'000LL;
constexpr uint32_t kErrInvalidControl = 42201;
constexpr uint32_t kErrDuplicateEntity = 40003;
constexpr uint32_t kErrUnknownEntity = 40404;
constexpr uint32_t kErrInvalidTransition = 40003;

std::string read_text(const char* value, size_t capacity)
{
    size_t length = 0;
    while (length < capacity && value[length] != '\0') ++length;
    return std::string(value, length);
}

int64_t param(const lumin::wire::EntityCtrl& control, lumin::comm::ParamKey key, int64_t fallback)
{
    const auto wanted = static_cast<uint16_t>(key);
    for (const auto& slot : control.params) {
        if (slot.key == wanted) return slot.value;
    }
    return fallback;
}

void emit_ack(IProcessTransport* transport, const lumin::wire::EntityCtrl& control, bool accepted, uint32_t error)
{
    if (transport == nullptr) return;
    Output output;
    output.kind = OutputKind::CtrlAck;
    output.ctrl_ack.ctrl_id = control.ctrl_id;
    output.ctrl_ack.entity_id = control.entity_id;
    output.ctrl_ack.accepted = accepted ? 1 : 0;
    output.ctrl_ack.err_code = error;
    transport->publish(output);
}

}  // namespace

StrategyProcess::StrategyProcess(std::unique_ptr<IProcessTransport> transport) : transport_(std::move(transport)) {}

IExecutor* StrategyProcess::find(uint64_t parent_id)
{
    const auto it = executors_.find(parent_id);
    return it == executors_.end() ? nullptr : it->second.get();
}

bool StrategyProcess::submit(const Input& input)
{
    switch (input.kind) {
        case InputKind::EntityControl:
            return handle_control(input.entity_control);
        case InputKind::Market:
            handle_market(input.market);
            return true;
        case InputKind::ExecutionReport:
            handle_report(input.report);
            return true;
        case InputKind::ReservationEvent:
            handle_reservation(input.reservation);
            return true;
        case InputKind::ResyncBegin:
            handle_resync(input.resync, true);
            return true;
        case InputKind::ResyncEnd:
            handle_resync(input.resync, false);
            return true;
    }
    return false;
}

size_t StrategyProcess::run_once(int64_t now_ns)
{
    size_t polled = 0;
    if (transport_) {
        Input input;
        while (polled < 1024 && transport_->poll(input)) {
            submit(input);
            input = Input{};
            ++polled;
        }
        if (transport_->closed()) stopping_.store(true);
    }
    if (resyncing_) return polled;
    for (auto& entry : executors_) {
        entry.second->on_timer(now_ns);
        publish_outputs(*entry.second);
    }
    return polled;
}

int StrategyProcess::run()
{
    while (!stopping()) {
        // Execution-window fields use the same Unix-nanosecond clock as the
        // wire contract (market and control messages), so cross-process
        // scheduling remains comparable.
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
        run_once(now_ns);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return 0;
}

bool StrategyProcess::handle_control(const lumin::wire::EntityCtrl& control)
{
    const Action action = static_cast<Action>(control.action);
    if (action == Action::Create) {
        const Config config = decode_config(control);
        if (config.parent_id == 0 || config.symbol.empty() || config.total_qty <= 0 ||
            (config.side != static_cast<uint8_t>(lumin::wire::Side::kBuy) &&
             config.side != static_cast<uint8_t>(lumin::wire::Side::kSell)) ||
            config.time_end_ns <= config.time_start_ns ||
            (config.algo != AlgoKind::Twap && config.algo != AlgoKind::Pov)) {
            emit_ack(transport_.get(), control, false, kErrInvalidControl);
            return false;
        }
        if (executors_.find(config.parent_id) != executors_.end()) {
            emit_ack(transport_.get(), control, false, kErrDuplicateEntity);
            return false;
        }
        auto executor = make_executor(config);
        executors_.emplace(config.parent_id, std::move(executor));
        emit_ack(transport_.get(), control, true, 0);
        if (transport_) {
            Output state;
            state.kind = OutputKind::ParentState;
            state.parent_state.parent_id = config.parent_id;
            state.parent_state.state = static_cast<uint8_t>(ParentStatus::Pending);
            state.parent_state.ts_ns = config.time_start_ns;
            transport_->publish(state);
        }
        publish_outputs(*executors_.at(config.parent_id));
        return true;
    }

    const uint64_t entity_id = control.entity_id;
    IExecutor* executor = find(entity_id);
    if (executor == nullptr) {
        emit_ack(transport_.get(), control, false, kErrUnknownEntity);
        return false;
    }
    Command command;
    command.action = action;
    if (action == Action::Amend) command.amendment = decode_config(control);
    const bool accepted = executor->command(command);
    emit_ack(transport_.get(), control, accepted, accepted ? 0 : kErrInvalidTransition);
    publish_outputs(*executor);
    return accepted;
}

void StrategyProcess::handle_market(const lumin::wire::MdL1Snapshot& market)
{
    const MarketData decoded = decode_market(market);
    for (auto& entry : executors_) {
        if (entry.second->config().symbol == decoded.symbol) entry.second->on_market(decoded);
    }
}

void StrategyProcess::handle_report(const lumin::wire::ExecutionReport& report)
{
    IExecutor* executor = find(report.parent_id);
    if (executor == nullptr) return;
    executor->on_fill(decode_fill(report));
    publish_outputs(*executor);
}

void StrategyProcess::handle_reservation(const lumin::wire::ResvEvent& event)
{
    IExecutor* executor = find(event.parent_id);
    if (executor == nullptr) return;
    executor->on_reservation(event);
    publish_outputs(*executor);
}

void StrategyProcess::handle_resync(const lumin::wire::ResyncMark&, bool begin)
{
    // Keep existing executors alive while the gateway replays authoritative
    // reports. Their state is reconciled by the replayed fills/reservations;
    // timer-driven child orders remain paused until RESYNC_END arrives.
    resyncing_ = begin;
}

void StrategyProcess::publish_outputs(IExecutor& executor)
{
    if (resyncing_) {
        // Replay inputs can update an executor and enqueue compensating
        // actions. Those actions describe the pre-recovery view and must not
        // be sent after RESYNC_END as duplicate child orders. The authoritative
        // state is already applied to the executor; discard only the queued
        // side effects and let the first post-resync timer derive fresh work.
        (void)executor.drain();
        return;
    }
    for (const Output& output : executor.drain()) {
        if (transport_ && transport_->publish(output)) ++published_outputs_;
    }
}

Config StrategyProcess::decode_config(const lumin::wire::EntityCtrl& control)
{
    Config config;
    config.parent_id = control.entity_id;
    config.acct_id = control.acct_id;
    config.prod_id = control.prod_id;
    config.symbol = read_text(control.symbol, sizeof(control.symbol));
    config.side = control.side;
    config.algo = static_cast<AlgoKind>(control.algo);
    config.total_qty = control.total_qty;
    config.price_lo = control.price_lo;
    config.price_hi = control.price_hi;
    config.time_start_ns = control.time_start_ns;
    config.time_end_ns = control.time_end_ns;
    const int64_t interval_ms = param(control, lumin::comm::ParamKey::kSliceInterval, 30'000);
    config.slice_interval_ns = std::max<int64_t>(1, interval_ms) * kNanosPerMilli;
    config.price_protect_ppm = static_cast<uint32_t>(std::clamp<int64_t>(
        param(control, lumin::comm::ParamKey::kPriceProtect, 0), 0, kPpm));
    config.max_orders_per_slice = static_cast<uint32_t>(std::max<int64_t>(1, param(
        control, lumin::comm::ParamKey::kMaxOrderPerSlice, 1)));
    config.jitter_ppm = static_cast<uint32_t>(std::clamp<int64_t>(
        param(control, lumin::comm::ParamKey::kJitterPct, 0), 0, kPpm));
    config.participation_ppm = static_cast<uint32_t>(std::clamp<int64_t>(
        param(control, lumin::comm::ParamKey::kParticipation, 100'000), 1, kPpm));
    config.depth_cap_ppm = static_cast<uint32_t>(std::clamp<int64_t>(
        param(control, lumin::comm::ParamKey::kDepthCap, 300'000), 1, kPpm));
    return config;
}

MarketData StrategyProcess::decode_market(const lumin::wire::MdL1Snapshot& market)
{
    MarketData result;
    result.symbol = read_text(market.symbol, sizeof(market.symbol));
    result.ts_ns = market.ts_ns;
    result.last_e4 = market.last;
    result.total_volume = market.total_volume;
    for (const auto& level : market.bids) result.bid_depth += std::max<int64_t>(0, level.qty);
    for (const auto& level : market.asks) result.ask_depth += std::max<int64_t>(0, level.qty);
    return result;
}

Fill StrategyProcess::decode_fill(const lumin::wire::ExecutionReport& report)
{
    Fill fill;
    fill.parent_id = report.parent_id;
    fill.client_order_id = report.client_order_id;
    fill.report_seq = report.report_seq;
    fill.report_type = report.rpt_type;
    fill.quantity = report.qty;
    fill.price_e4 = report.price;
    return fill;
}

}  // namespace lumin::strategy
