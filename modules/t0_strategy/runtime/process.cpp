#include "t0_strategy/runtime/process.hpp"

#include <chrono>
#include <algorithm>
#include <cstring>
#include <limits>
#include <thread>

namespace lumin::t0 {

bool T0Process::append_event(const Event& event) {
    if (replaying_) return true;
    if (!wal_ && redis_journal_ == nullptr) return true;
    std::string encoded;
    if (!encode_event(event, encoded)) return false;
    if (wal_ && !wal_->append(event.t0_instance_id, encoded, event.now_ns)) return false;
    if (redis_journal_ && !redis_journal_->append(event.t0_instance_id, encoded, event.now_ns)) return false;
    return true;
}

bool T0Process::recover_from(
    const std::function<bool(const std::function<void(uint64_t, const std::string&, int64_t)>&)>& replay,
    std::string* error) {
    if (!replay) return true;
    replaying_ = true;
    bool decode_ok = true;
    bool missing_decision = false;
    bool ok = replay([this, &decode_ok, &missing_decision](uint64_t, const std::string& encoded, int64_t ts_ns) {
        if (!decode_ok) return;
        Event event;
        if (!decode_event(encoded, event)) { decode_ok = false; return; }
        event.now_ns = ts_ns;
        if (!track_resync(event)) { decode_ok = false; return; }
        if (event.type == EventType::ResyncBegin || event.type == EventType::ResyncEnd) return;
        if (event.type == EventType::ChildDecision) {
            if (!remember_decision(event)) decode_ok = false;
            return;
        }
        if (event.type == EventType::ReservationEvent) confirm_release(event.reservation);
        if (event.type == EventType::ExecutionReport) {
            if (runtime_.find(event.report.parent_id) != nullptr &&
                committed_decisions_.find(event.report.client_order_id) == committed_decisions_.end()) {
                // Pre-outbox journals cannot reconstruct quantities, sides or
                // outstanding children from reports alone. Refuse a partial
                // migration instead of recycling old client-order ids.
                missing_decision = true;
                decode_ok = false;
                return;
            }
            confirm_order(event.report);
        }
        if (event.type == EventType::EntityControl) {
            (void)handle_control(event.control, event.now_ns);
        } else if (runtime_.submit(event)) {
            (void)runtime_.dispatch_all();
        }
    });
    replaying_ = false;
    ok = ok && decode_ok && !resyncing_;
    if (!ok) {
        persistence_failed_ = true;
        stopping_.store(true);
        if (error) *error = missing_decision
            ? "T0 journal contains reports without child decisions; reconcile legacy state before restart"
            : "T0 WAL/Redis replay failed: unreadable/malformed record or incomplete RESYNC";
    }
    if (ok) {
        // A transport write is not an acknowledgement. Every committed child
        // without a gateway report remains in the outbox across restarts.
        (void)runtime_.drain_orders();
        std::vector<lumin::wire::ChildOrderMsg> pending;
        for (const auto& item : unconfirmed_orders_) pending.push_back(item.second);
        std::sort(pending.begin(), pending.end(), [](const auto& left, const auto& right) {
            return left.client_order_id < right.client_order_id;
        });
        runtime_.requeue_orders(std::move(pending));
    }
    return ok;
}

bool T0Process::remember_decision(const Event& event) {
    const auto& order = event.order;
    const auto previous = committed_decisions_.find(order.client_order_id);
    if (previous != committed_decisions_.end()) {
        return previous->second.grid_index == event.grid_index &&
               std::memcmp(&previous->second.order, &order, sizeof(order)) == 0;
    }
    if (replaying_) {
        if (!runtime_.restore_child_order(order, event.grid_index)) return false;
    } else {
        const auto* instance = runtime_.find(order.parent_id);
        if (instance == nullptr || instance->child_grid_index(order.client_order_id) != event.grid_index) return false;
    }
    committed_decisions_.emplace(order.client_order_id, CommittedDecision{order, event.grid_index});
    unconfirmed_orders_.emplace(order.client_order_id, order);
    return true;
}

void T0Process::confirm_order(const lumin::wire::ExecutionReport& report) {
    const auto type = static_cast<lumin::wire::RptType>(report.rpt_type);
    const auto decision = committed_decisions_.find(report.client_order_id);
    if (decision != committed_decisions_.end() && decision->second.order.parent_id == report.parent_id &&
        (type == lumin::wire::RptType::kCancelled || type == lumin::wire::RptType::kRejected ||
         type == lumin::wire::RptType::kRiskRejected || type == lumin::wire::RptType::kExpired ||
         (type == lumin::wire::RptType::kFill && report.filled_qty >= decision->second.order.qty))) {
        pending_cancels_.erase(report.client_order_id);
    }
    switch (type) {
        case lumin::wire::RptType::kAck:
        case lumin::wire::RptType::kFill:
        case lumin::wire::RptType::kCancelled:
        case lumin::wire::RptType::kRejected:
        case lumin::wire::RptType::kRiskRejected:
        case lumin::wire::RptType::kExpired: break;
        default: return;
    }
    const auto order = unconfirmed_orders_.find(report.client_order_id);
    if (order == unconfirmed_orders_.end() || order->second.parent_id != report.parent_id) return;
    unconfirmed_orders_.erase(order);
    runtime_.discard_order(report.client_order_id);
}

bool T0Process::flush_orders(int64_t now_ns) {
    auto orders = runtime_.drain_orders();
    // Commit all newly generated decisions before publishing any of the
    // batch. A crash here leaves either a replayable record or an unsent
    // decision, never a gateway order that recovery cannot associate.
    for (const auto& order : orders) {
        if (committed_decisions_.find(order.client_order_id) != committed_decisions_.end()) continue;
        Event decision;
        decision.type = EventType::ChildDecision;
        decision.t0_instance_id = order.parent_id;
        decision.now_ns = now_ns;
        decision.order = order;
        const auto* instance = runtime_.find(order.parent_id);
        decision.grid_index = instance == nullptr ? -2 : instance->child_grid_index(order.client_order_id);
        if (decision.grid_index == -2 || !append_event(decision) || !remember_decision(decision)) {
            runtime_.requeue_orders(std::move(orders));
            persistence_failed_ = true;
            stopping_.store(true);
            return false;
        }
    }
    if (!transport_) {
        runtime_.requeue_orders(std::move(orders));
        return true;
    }
    for (size_t index = 0; index < orders.size(); ++index) {
        if (unconfirmed_orders_.find(orders[index].client_order_id) == unconfirmed_orders_.end()) continue;
        if (transport_->publish(orders[index])) {
            ++published_orders_;
            continue;
        }
        std::vector<lumin::wire::ChildOrderMsg> remaining;
        for (size_t i = index; i < orders.size(); ++i) remaining.push_back(std::move(orders[i]));
        runtime_.requeue_orders(std::move(remaining));
        return false;
    }
    return true;
}

bool T0Process::track_resync(const Event& event) {
    bool valid = true;
    if (event.type == EventType::ResyncBegin) {
        valid = !resyncing_ && event.resync.boot_id != 0 && event.resync.record_count == 0;
        if (valid) {
            resyncing_ = true;
            resync_boot_id_ = event.resync.boot_id;
            resync_records_ = 0;
        }
    } else if (event.type == EventType::ResyncEnd) {
        valid = resyncing_ && event.resync.boot_id == resync_boot_id_ &&
                event.resync.record_count == resync_records_;
        if (valid) {
            resyncing_ = false;
            resync_boot_id_ = 0;
            resync_records_ = 0;
        }
    } else if (resyncing_ && (event.type == EventType::ExecutionReport ||
                             event.type == EventType::ReservationEvent)) {
        valid = resync_records_ != std::numeric_limits<uint32_t>::max();
        if (valid) ++resync_records_;
    }
    if (!valid) {
        // A mismatched replay boundary cannot safely release queued child
        // orders. Stop before another decision or transport publish occurs.
        persistence_failed_ = true;
        stopping_.store(true);
    }
    return valid;
}

bool T0Process::configure_wal(std::string path, bool recover, std::string* error) {
    if (path.empty()) return true;
    wal_ = std::make_unique<Journal>(std::move(path));
    if (!recover) return true;
    return recover_from([this](const auto& handler) { return wal_->replay(handler); }, error);
}

bool T0Process::configure_redis(RedisJournal* journal, bool recover, std::string* error) {
    redis_journal_ = journal;
    if (journal != nullptr && !journal->durable_load_ok()) {
        persistence_failed_ = true;
        stopping_.store(true);
        if (error) *error = "T0 Redis initial scan failed; refusing incomplete recovery";
        return false;
    }
    if (!recover || redis_journal_ == nullptr) return true;
    return recover_from([this](const auto& handler) { return redis_journal_->replay(handler); }, error);
}

size_t T0Process::run_once(int64_t now_ns) {
    if (persistence_failed_) return 0;
    std::vector<Event> signals;
    if (transport_) {
        Event event;
        size_t polled = 0;
        while (polled < 1024 && transport_->poll(event)) {
            if (event.now_ns == 0) event.now_ns = now_ns;
            if (!append_event(event)) {
                persistence_failed_ = true;
                stopping_.store(true);
                break;
            }
            if (!track_resync(event)) break;
            if (event.type == EventType::ChildDecision) {
                // Decision records are process-owned, never transport input.
                persistence_failed_ = true;
                stopping_.store(true);
                break;
            }
            if (event.type == EventType::ResyncBegin || event.type == EventType::ResyncEnd) {
                event = Event{};
                ++polled;
                continue;
            }
            if (event.type == EventType::ExecutionReport) confirm_order(event.report);
            if (event.type == EventType::ReservationEvent) confirm_release(event.reservation);
            if (event.type == EventType::EntityControl) {
                if (!handle_control(event.control, now_ns)) {
                    // A rejected control is reported by handle_control. Keep
                    // consuming frames so one malformed request cannot wedge
                    // the process.
                }
            } else {
                if (event.type == EventType::Signal) signals.push_back(event);
                runtime_.submit(std::move(event));
            }
            event = Event{};
            ++polled;
        }
        if (transport_->closed()) {
            persistence_failed_ = true;
            stopping_.store(true);
        }
    }
    if (persistence_failed_) return 0;
    const size_t events = runtime_.dispatch_all();
    // Keep applying gateway reports during replay, but do not decide or
    // publish any queued children until a matching, complete END arrives.
    if (resyncing_) return events;
    if (!publish_signal_events(signals)) {
        // A T0 event is part of the authoritative strategy stream.  If it
        // cannot be published, continuing to emit orders would leave the
        // gateway/BFF projection behind the strategy state, so fail closed.
        persistence_failed_ = true;
        stopping_.store(true);
        return events;
    }
    if (!flush_orders(now_ns)) return events;
    if (!flush_cancels()) return events;
    if (!flush_releases()) return events;
    runtime_.decide_all(now_ns);
    if (!publish_exposure_events(now_ns)) {
        persistence_failed_ = true;
        stopping_.store(true);
        return events;
    }
    (void)flush_orders(now_ns);
    return events;
}

namespace {
int64_t param(const lumin::wire::EntityCtrl& control, uint16_t key, int64_t fallback) {
    for (const auto& slot : control.params) if (slot.key == key) return slot.value;
    return fallback;
}
}

void T0Process::queue_cancels(const std::vector<lumin::wire::ChildCancelMsg>& cancels) {
    // The control is already journaled. Replaying it rebuilds the same
    // cancellation intent until its child's terminal report is replayed.
    for (const auto& cancel : cancels) pending_cancels_[cancel.client_order_id] = cancel;
}

bool T0Process::flush_cancels() {
    if (!transport_ || replaying_) return true;
    for (auto it = pending_cancels_.begin(); it != pending_cancels_.end();) {
        // flush_orders() must succeed first: both messages use the same FIFO,
        // so a gateway can never observe this cancel before the original.
        if (!transport_->publish_cancel(it->second)) return false;
        it = pending_cancels_.erase(it);
    }
    return true;
}

void T0Process::confirm_release(const lumin::wire::ResvEvent& event) {
    const auto release = pending_releases_.find(event.request_id);
    if (release != pending_releases_.end() && release->second.parent_id == event.parent_id &&
        event.err_code == 0 && (event.evt == 3 || event.evt == 4)) {
        pending_releases_.erase(release);
    }
}

bool T0Process::flush_releases() {
    if (!transport_ || replaying_) return true;
    for (auto it = pending_releases_.begin(); it != pending_releases_.end();) {
        if (!transport_->publish_reservation(it->second)) return false;
        it = pending_releases_.erase(it);
    }
    return true;
}

bool T0Process::publish_signal_events(const std::vector<Event>& signals) {
    if (!transport_ || replaying_) return true;
    for (const auto& signal : signals) {
        for (const auto* instance : runtime_.instances_for_symbol(signal.signal.symbol)) {
            lumin::wire::T0EventMsg event{};
            event.instance_id = instance->config().t0_instance_id;
            event.evt = 2;
            event.ts_ns = signal.signal.ts_ns > 0 ? signal.signal.ts_ns : signal.now_ns;
            std::memcpy(event.signal_id, signal.signal.signal_id.data(), sizeof(event.signal_id));
            std::strncpy(event.symbol, instance->config().symbol.c_str(), sizeof(event.symbol) - 1);
            event.direction = signal.signal.direction;
            event.confidence_ppm = signal.signal.confidence_ppm;
            const auto& states = instance->level_states();
            const size_t count = std::min<size_t>(states.size(), 32);
            for (size_t i = 0; i < count; ++i) {
                if (states[i] == LevelState::Armed) event.armed_mask |= (uint32_t{1} << i);
            }
            if (!transport_->publish_t0_event(event)) return false;
        }
    }
    return true;
}

bool T0Process::publish_exposure_events(int64_t now_ns) {
    if (!transport_ || replaying_) return true;
    for (const auto* instance : runtime_.instances()) {
        const uint64_t id = instance->config().t0_instance_id;
        const int64_t deviation = instance->deviation_qty();
        const auto previous = published_deviation_.find(id);
        if (previous != published_deviation_.end() && previous->second == deviation) continue;
        // Establish a zero baseline without emitting a noisy event for every
        // newly created instance. A transition back to zero is emitted.
        if (previous == published_deviation_.end() && deviation == 0) {
            published_deviation_.emplace(id, deviation);
            continue;
        }
        lumin::wire::T0EventMsg event{};
        event.instance_id = id;
        event.evt = 3;
        event.ts_ns = now_ns;
        std::strncpy(event.symbol, instance->config().symbol.c_str(), sizeof(event.symbol) - 1);
        event.deviation_qty = deviation;
        // Carry is not modeled separately by the MVP runtime. Keep the field
        // explicit and zero until a T+1 carry ledger is introduced.
        event.carry_qty = 0;
        if (!transport_->publish_t0_event(event)) return false;
        published_deviation_[id] = deviation;
    }
    return true;
}

bool T0Process::handle_control(const lumin::wire::EntityCtrl& control, int64_t now_ns) {
    const bool valid_entity = control.entity == 2 && control.entity_id != 0;
    auto ack = [&](bool accepted, uint32_t error) {
        if (!transport_ || replaying_) return;
        lumin::wire::CtrlAck response{};
        response.ctrl_id = control.ctrl_id;
        response.entity_id = control.entity_id;
        response.accepted = accepted ? 1 : 0;
        response.err_code = error;
        (void)transport_->publish_ack(response);
    };
    if (!valid_entity) { ack(false, 42201); return false; }
    if (resyncing_) { ack(false, 51001); return false; }
    const auto action = control.action;
    if (action == 1) {
        Config config;
        config.t0_instance_id = control.entity_id;
        config.acct_id = control.acct_id;
        config.prod_id = control.prod_id;
        config.symbol.assign(control.symbol, strnlen(control.symbol, sizeof(control.symbol)));
        config.base_qty = param(control, 2001, 0);
        config.anchor_e4 = control.price_lo;
        config.band_step_ppm = std::max<int64_t>(1, param(control, 2002, 10'000));
        config.qty_per_level = std::max<int64_t>(1, param(control, 2003, 1));
        config.max_deviation_qty = std::max<int64_t>(1, param(control, 2004, control.total_qty));
        config.band_levels = static_cast<uint32_t>(std::max<int64_t>(1, param(control, 2005, 3)));
        config.confidence_lo_ppm = static_cast<uint32_t>(std::clamp<int64_t>(param(control, 2006, 600'000), 0, 1'000'000));
        config.confidence_hi_ppm = static_cast<uint32_t>(std::clamp<int64_t>(param(control, 2007, 750'000), 0, 1'000'000));
        config.trading_day = param(control, 2008, now_ns > 0 ? now_ns / 86'400'000'000'000LL : 0);
        if (config.symbol.empty() || config.acct_id == 0 || config.trading_day <= 0 ||
            config.anchor_e4 <= 0 || config.qty_per_level <= 0 || config.max_deviation_qty <= 0 ||
            config.confidence_hi_ppm < config.confidence_lo_ppm || runtime_.find(config.t0_instance_id) != nullptr) {
            ack(false, 42201); return false;
        }
        if (!runtime_.create(std::make_unique<T0Instance>(config))) { ack(false, 40003); return false; }
        ack(true, 0);
        return true;
    }
    T0Instance* instance = runtime_.find(control.entity_id);
    if (instance == nullptr) { ack(false, 40404); return false; }
    bool accepted = false;
    switch (action) {
        case 2: {
            // Reserve is handled by the gateway. A retry is harmless because
            // request_id is stable for the control frame.
            if (!instance->start(now_ns, control.price_lo > 0 ? control.price_lo : instance->config().anchor_e4)) {
                const auto request = instance->make_reserve_request(control.ctrl_id, now_ns);
                if (instance->request_start(request.request_id, request.price_ref)) {
                    if (replaying_ || (transport_ && transport_->publish_reservation(request))) {
                        // The request has been accepted for delivery, but the
                        // instance must remain Loaded until the authoritative
                        // ResvEvent arrives from the reservation ledger.
                        accepted = true;
                    } else {
                        instance->set_reservation_result(request.request_id, false, now_ns);
                    }
                }
            } else accepted = true;
            break;
        }
        case 3:
            accepted = instance->pause();
            if (accepted) queue_cancels(instance->cancel_orders(2));
            break;
        case 4: accepted = instance->resume(); break;
        case 5:
            accepted = instance->stop();
            if (accepted) {
                queue_cancels(instance->cancel_orders(3));
                auto release = instance->make_reserve_request(control.ctrl_id, now_ns);
                release.op = 2;
                release.reason = 2;
                pending_releases_[release.request_id] = release;
            }
            break;
        default: ack(false, 42201); return false;
    }
    ack(accepted, accepted ? 0 : 40003);
    return accepted;
}

int T0Process::run() {
    while (!stopping()) {
        // Wire market/signal timestamps are Unix nanoseconds. Using a
        // monotonic epoch here makes stale-signal and exposure timestamps
        // incomparable after the process receives a real market event.
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
        run_once(now_ns);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return persistence_failed_ ? 1 : 0;
}

}  // namespace lumin::t0
