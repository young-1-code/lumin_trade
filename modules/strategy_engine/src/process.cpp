#include "lumin/strategy_engine/process.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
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

StrategyProcess::StrategyProcess(std::unique_ptr<IProcessTransport> transport,
                                 std::shared_ptr<IStrategyStateStore> state_store)
    : transport_(std::move(transport)), state_store_(std::move(state_store))
{
    if (state_store_ && !restore_all()) {
        durable_failure_ = true;
        stopping_.store(true);
    }
}

IExecutor* StrategyProcess::find(uint64_t parent_id)
{
    const auto it = executors_.find(parent_id);
    return it == executors_.end() ? nullptr : it->second.get();
}

bool StrategyProcess::submit(const Input& input)
{
    if (durable_failure_) return false;
    switch (input.kind) {
        case InputKind::EntityControl:
            return handle_control(input.entity_control);
        case InputKind::Market:
            handle_market(input.market);
            return !durable_failure_;
        case InputKind::ExecutionReport:
            if (resyncing_ && resync_records_ == std::numeric_limits<uint32_t>::max()) {
                durable_failure_ = true;
                stopping_.store(true);
                return false;
            }
            if (resyncing_) ++resync_records_;
            handle_report(input.report);
            return !durable_failure_;
        case InputKind::ReservationEvent:
            if (resyncing_ && resync_records_ == std::numeric_limits<uint32_t>::max()) {
                durable_failure_ = true;
                stopping_.store(true);
                return false;
            }
            if (resyncing_) ++resync_records_;
            handle_reservation(input.reservation);
            return !durable_failure_;
        case InputKind::ResyncBegin:
            handle_resync(input.resync, true);
            return !durable_failure_;
        case InputKind::ResyncEnd:
            handle_resync(input.resync, false);
            return !durable_failure_;
    }
    return false;
}

size_t StrategyProcess::run_once(int64_t now_ns)
{
    size_t polled = 0;
    // Flush the committed outbox before consuming new inputs. This preserves
    // output ordering after a restart: an already committed child intent is
    // retried before a later market tick can create another slice.
    if (!resyncing_) {
        for (auto& entry : executors_) {
            if (!publish_outputs(*entry.second)) return polled;
        }
    }
    if (transport_) {
        Input input;
        while (polled < 1024 && transport_->poll(input)) {
            const bool accepted = submit(input);
            input = Input{};
            ++polled;
            if (!accepted) break;
        }
        if (transport_->closed()) stopping_.store(true);
    }
    if (durable_failure_) return polled;
    if (resyncing_) return polled;
    for (auto& entry : executors_) {
        entry.second->on_timer(now_ns);
        if (!persist_executor(*entry.second)) {
            durable_failure_ = true;
            stopping_.store(true);
            (void)entry.second->drain();
            break;
        }
        if (!publish_outputs(*entry.second)) break;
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
        bool restored_existing = false;
        if (state_store_) {
            StrategySnapshot snapshot;
            if (!state_store_->load(config.parent_id, snapshot)) {
                durable_failure_ = true;
                stopping_.store(true);
                return false;
            }
            if (snapshot.config.parent_id != 0 && !executor->restore(snapshot)) {
                durable_failure_ = true;
                stopping_.store(true);
                return false;
            }
            restored_existing = snapshot.config.parent_id != 0;
        }
        executors_.emplace(config.parent_id, std::move(executor));
        if (!persist_executor(*executors_.at(config.parent_id))) {
            executors_.erase(config.parent_id);
            durable_failure_ = true;
            stopping_.store(true);
            return false;
        }
        emit_ack(transport_.get(), control, true, 0);
        if (transport_) {
            const Snapshot projection = executors_.at(config.parent_id)->snapshot();
            Output state;
            state.kind = OutputKind::ParentState;
            state.parent_state.parent_id = config.parent_id;
            state.parent_state.state = static_cast<uint8_t>(
                restored_existing ? projection.status : ParentStatus::Pending);
            state.parent_state.filled_qty = restored_existing ? projection.filled_qty : 0;
            state.parent_state.avg_fill_price = restored_existing ? projection.avg_fill_price_e4 : 0;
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
    if (!accepted) {
        emit_ack(transport_.get(), control, false, kErrInvalidTransition);
        return false;
    }
    if (!persist_executor(*executor)) {
        durable_failure_ = true;
        stopping_.store(true);
        (void)executor->drain();
        return false;
    }
    emit_ack(transport_.get(), control, true, 0);
    publish_outputs(*executor);
    return true;
}

void StrategyProcess::handle_market(const lumin::wire::MdL1Snapshot& market)
{
    const MarketData decoded = decode_market(market);
    for (auto& entry : executors_) {
        if (entry.second->config().symbol == decoded.symbol) {
            entry.second->on_market(decoded);
            if (!persist_executor(*entry.second)) {
                durable_failure_ = true;
                stopping_.store(true);
                break;
            }
        }
    }
}

void StrategyProcess::handle_report(const lumin::wire::ExecutionReport& report)
{
    IExecutor* executor = find(report.parent_id);
    if (executor == nullptr) return;
    executor->on_fill(decode_fill(report));
    if (!persist_executor(*executor)) {
        durable_failure_ = true;
        stopping_.store(true);
        (void)executor->drain();
        return;
    }
    publish_outputs(*executor);
}

void StrategyProcess::handle_reservation(const lumin::wire::ResvEvent& event)
{
    IExecutor* executor = find(event.parent_id);
    if (executor == nullptr) return;
    executor->on_reservation(event);
    if (!persist_executor(*executor)) {
        durable_failure_ = true;
        stopping_.store(true);
        (void)executor->drain();
        return;
    }
    publish_outputs(*executor);
}

void StrategyProcess::handle_resync(const lumin::wire::ResyncMark& mark, bool begin)
{
    // Keep existing executors alive while the gateway replays authoritative
    // reports. Their state is reconciled by the replayed fills/reservations;
    // timer-driven child orders remain paused until RESYNC_END arrives.
    if (begin) {
        if (resyncing_ || mark.boot_id == 0 || mark.record_count != 0) {
            durable_failure_ = true;
            stopping_.store(true);
            return;
        }
        resyncing_ = true;
        resync_boot_id_ = mark.boot_id;
        resync_records_ = 0;
        return;
    }
    if (!resyncing_ || mark.boot_id != resync_boot_id_ || mark.record_count != resync_records_) {
        durable_failure_ = true;
        stopping_.store(true);
        return;
    }
    resyncing_ = false;
    resync_boot_id_ = 0;
    resync_records_ = 0;
    // Pending child orders form the durable outbox. Retry them after replay;
    // the gateway bridge deduplicates by client_order_id.
    for (auto& entry : executors_) {
        entry.second->requeue_pending_orders();
        publish_outputs(*entry.second);
    }
}

bool StrategyProcess::publish_outputs(IExecutor& executor)
{
    if (resyncing_) {
        // Replay inputs can enqueue compensating actions. Keep those actions
        // in the durable outbox until RESYNC_END; dropping them would turn a
        // crash between commit and publish into a silently lost child order.
        return true;
    }
    std::vector<Output> outputs = executor.drain();
    if (outputs.empty()) return true;
    if (!transport_) {
        executor.requeue(std::move(outputs));
        return true;
    }
    for (size_t index = 0; index < outputs.size(); ++index) {
        if (!transport_->publish(outputs[index])) {
            std::vector<Output> remaining;
            remaining.reserve(outputs.size() - index);
            for (size_t i = index; i < outputs.size(); ++i) remaining.push_back(std::move(outputs[i]));
            executor.requeue(std::move(remaining));
            durable_failure_ = true;
            stopping_.store(true);
            return false;
        }
        ++published_outputs_;
    }
    // The pre-publish commit remains the retry record until this commit clears
    // the delivered batch. If it fails, fail closed; restart will replay the
    // old committed outbox and the gateway's idempotency key absorbs a retry.
    if (!persist_executor(executor)) {
        durable_failure_ = true;
        stopping_.store(true);
        return false;
    }
    return true;
}

bool StrategyProcess::persist_executor(IExecutor& executor)
{
    if (!state_store_) return true;
    return state_store_->commit(executor.durable_snapshot());
}

bool StrategyProcess::restore_all()
{
    std::vector<StrategySnapshot> snapshots;
    if (!state_store_->load_all(snapshots)) return false;
    for (const auto& snapshot : snapshots) {
        if (snapshot.config.parent_id == 0 ||
            executors_.find(snapshot.config.parent_id) != executors_.end())
            return false;
        auto executor = make_executor(snapshot.config);
        if (!executor->restore(snapshot)) return false;
        executor->requeue_pending_orders();
        executors_.emplace(snapshot.config.parent_id, std::move(executor));
    }
    return true;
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
