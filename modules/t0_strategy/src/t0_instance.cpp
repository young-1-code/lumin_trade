#include "lumin/t0_strategy/t0_instance.hpp"
#include "lumin/t0_strategy/intent_guard.hpp"
#include "lumin/t0_strategy/wire_adapter.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace lumin::t0 {
namespace {
constexpr uint8_t kBuy = static_cast<uint8_t>(lumin::wire::Side::kBuy);
constexpr uint8_t kSell = static_cast<uint8_t>(lumin::wire::Side::kSell);
constexpr int64_t kPpm = 1'000'000;
constexpr uint8_t kAck = static_cast<uint8_t>(lumin::wire::RptType::kAck);
constexpr uint8_t kFill = static_cast<uint8_t>(lumin::wire::RptType::kFill);
constexpr uint8_t kCancelled = static_cast<uint8_t>(lumin::wire::RptType::kCancelled);
constexpr uint8_t kRejected = static_cast<uint8_t>(lumin::wire::RptType::kRejected);
constexpr uint8_t kRiskRejected = static_cast<uint8_t>(lumin::wire::RptType::kRiskRejected);
constexpr uint8_t kCancelRejected = static_cast<uint8_t>(lumin::wire::RptType::kCancelRejected);
constexpr uint8_t kExpired = static_cast<uint8_t>(lumin::wire::RptType::kExpired);

bool terminal_report(uint8_t type) {
    return type == kCancelled || type == kRejected || type == kRiskRejected || type == kExpired;
}

}  // namespace

T0Instance::T0Instance(Config config)
    : config_(std::move(config)),
      grid_(config_.band_levels, config_.band_step_ppm, config_.qty_per_level) {
    if (config_.band_levels == 0) config_.band_levels = 1;
    availability_.t0_instance_id = config_.t0_instance_id;
}

bool T0Instance::start(int64_t now_ns, int64_t anchor_e4) {
    (void)now_ns;
    if (lifecycle_ != LifecycleState::Loaded || !reservation_.confirmed || anchor_e4 <= 0 ||
        config_.base_qty < 0 || config_.qty_per_level <= 0 || config_.max_deviation_qty <= 0) {
        return false;
    }
    config_.anchor_e4 = anchor_e4;
    start_pending_ = false;
    pending_start_anchor_e4_ = 0;
    lifecycle_ = LifecycleState::Running;
    mode_ = RuntimeMode::Normal;
    return true;
}

bool T0Instance::request_start(uint64_t request_id, int64_t anchor_e4) {
    if (lifecycle_ != LifecycleState::Loaded || request_id == 0 || anchor_e4 <= 0 ||
        config_.base_qty < 0 || config_.qty_per_level <= 0 || config_.max_deviation_qty <= 0) {
        return false;
    }
    reservation_.request_id = request_id;
    reservation_.confirmed = false;
    reservation_.failed = false;
    start_pending_ = true;
    pending_start_anchor_e4_ = anchor_e4;
    return true;
}

bool T0Instance::pause() {
    if (lifecycle_ != LifecycleState::Running) return false;
    pause_requested_ = true;
    mode_ = RuntimeMode::Dormant;
    grid_.reset();
    if (children_.empty()) {
        lifecycle_ = LifecycleState::Paused;
        pause_requested_ = false;
    }
    return true;
}

bool T0Instance::resume() {
    if (lifecycle_ != LifecycleState::Paused || !reservation_.confirmed) return false;
    lifecycle_ = LifecycleState::Running;
    mode_ = has_signal_ ? RuntimeMode::Normal : RuntimeMode::Dormant;
    return true;
}

bool T0Instance::stop() {
    if (lifecycle_ == LifecycleState::Stopped || lifecycle_ == LifecycleState::Loaded) return false;
    stop_requested_ = true;
    mode_ = RuntimeMode::CloseOnly;
    grid_.reset();
    if (children_.empty() && deviation_qty_ == 0) {
        lifecycle_ = LifecycleState::Stopped;
        stop_requested_ = false;
    }
    return true;
}

void T0Instance::enter_day_end() {
    if (lifecycle_ == LifecycleState::Running) mode_ = RuntimeMode::DayEnd;
}

void T0Instance::begin_resync() {
    if (lifecycle_ != LifecycleState::Stopped) mode_ = RuntimeMode::Resyncing;
}

void T0Instance::set_reservation_result(uint64_t request_id, bool accepted, int64_t now_ns) {
    if (request_id != 0 && reservation_.request_id != 0 && request_id != reservation_.request_id) return;
    reservation_.request_id = request_id;
    reservation_.confirmed = accepted;
    reservation_.failed = !accepted;
    if (!accepted) {
        start_pending_ = false;
        pending_start_anchor_e4_ = 0;
        if (lifecycle_ == LifecycleState::Running) mode_ = RuntimeMode::Safe;
        return;
    }
    if (start_pending_) {
        const int64_t anchor = pending_start_anchor_e4_;
        start_pending_ = false;
        pending_start_anchor_e4_ = 0;
        (void)start(now_ns, anchor);
    }
}

bool T0Instance::on_signal(const Signal& signal) {
    if (signal.symbol != config_.symbol || signal.direction < -1 || signal.direction > 1 ||
        signal.confidence_ppm > kPpm) return false;
    last_signal_ = signal;
    has_signal_ = true;
    grid_.arm(signal, config_.confidence_lo_ppm, config_.confidence_hi_ppm);
    if (lifecycle_ == LifecycleState::Running && mode_ == RuntimeMode::Dormant && reservation_.confirmed &&
        signal.direction != 0 && signal.confidence_ppm >= config_.confidence_lo_ppm) {
        mode_ = RuntimeMode::Normal;
    }
    return true;
}

void T0Instance::on_market(const Market& market, int64_t now_ns) {
    if (market.symbol != config_.symbol || market.last_e4 <= 0) return;
    market_ = market;
    constexpr int64_t kMarketStaleNs = 3'000'000'000LL;
    if (market.md_seq == 0 || market.ts_ns <= 0 || now_ns - market.ts_ns > kMarketStaleNs) {
        if (lifecycle_ == LifecycleState::Running) mode_ = RuntimeMode::Safe;
    }
    if (lifecycle_ == LifecycleState::Running && config_.anchor_e4 > 0 && deviation_qty_ != 0) {
        const int64_t move_ppm = (market.last_e4 - config_.anchor_e4) * kPpm / config_.anchor_e4;
        const bool adverse_move = (deviation_qty_ > 0 && move_ppm <= -config_.panic_move_ppm) ||
                                   (deviation_qty_ < 0 && move_ppm >= config_.panic_move_ppm);
        if (adverse_move) mode_ = RuntimeMode::Safe;
    }
}

bool T0Instance::on_availability(const Availability& availability) {
    if (availability.t0_instance_id != config_.t0_instance_id || availability.available_trade_qty < 0 ||
        availability.effective_ts_ns <= 0 || availability.trading_day != config_.trading_day ||
        (availability_.snapshot_seq != 0 && availability.snapshot_seq <= availability_.snapshot_seq)) {
        if (availability.t0_instance_id == config_.t0_instance_id && lifecycle_ == LifecycleState::Running) {
            mode_ = RuntimeMode::Safe;
        }
        return false;
    }
    availability_ = availability;
    return true;
}

void T0Instance::on_close_window() {
    if (lifecycle_ == LifecycleState::Running) mode_ = RuntimeMode::CloseOnly;
}

bool T0Instance::is_grid_allowed() const {
    return lifecycle_ == LifecycleState::Running && mode_ == RuntimeMode::Normal && reservation_.confirmed;
}

bool T0Instance::is_reduce_allowed() const {
    return lifecycle_ == LifecycleState::Running &&
           (mode_ == RuntimeMode::Normal || mode_ == RuntimeMode::Dormant ||
            mode_ == RuntimeMode::CloseOnly || mode_ == RuntimeMode::Safe) &&
           reservation_.confirmed;
}

bool T0Instance::can_reduce() const { return availability_.available_trade_qty > 0 && deviation_qty_ != 0; }

int64_t T0Instance::pending_qty() const {
    int64_t result = 0;
    for (const auto& item : children_) {
        const Child& child = item.second;
        result += child.requested - child.filled;
    }
    return result;
}

bool T0Instance::guard(const Intent& intent, int64_t now_ns) const {
    int64_t pending_buy = 0;
    int64_t pending_sell = 0;
    for (const auto& item : children_) {
        const Child& child = item.second;
        const int64_t remaining = child.requested - child.filled;
        if (child.side == kBuy) pending_buy += remaining;
        else pending_sell += remaining;
    }
    return intent.client_order_id != 0 && intent.symbol == config_.symbol && IntentGuard::check(
        intent, GuardContext{deviation_qty_, pending_buy, pending_sell, market_.last_e4,
                             config_.max_deviation_qty, config_.band_step_ppm, config_.chase_limit_ppm,
                             availability_.available_trade_qty, now_ns, last_signal_.ts_ns,
                             config_.signal_stale_ns, last_signal_.confidence_ppm,
                             config_.confidence_lo_ppm, has_signal_});
}

std::vector<Intent> T0Instance::decide(int64_t now_ns) {
    std::vector<Intent> result;
    if (lifecycle_ != LifecycleState::Running || mode_ == RuntimeMode::Resyncing || mode_ == RuntimeMode::DayEnd) return result;

    if (has_signal_ && now_ns - last_signal_.ts_ns > config_.signal_stale_ns && mode_ == RuntimeMode::Normal) {
        mode_ = RuntimeMode::Dormant;
        grid_.reset();
    }

    if (is_grid_allowed()) {
        for (size_t i = 0; i < grid_.states().size(); ++i) {
            const bool sell = i >= config_.band_levels;
            const int level = static_cast<int>(sell ? i - config_.band_levels : i);
            if (!grid_.is_armed(i)) continue;
            const int64_t price = grid_.price(level, sell, config_.anchor_e4);
            if ((!sell && market_.last_e4 > price) || (sell && market_.last_e4 < price)) continue;
            Intent intent{config_.t0_instance_id, next_client_order_id(), config_.symbol,
                          static_cast<uint8_t>(sell ? kSell : kBuy), price, config_.qty_per_level,
                          IntentSource::Grid, last_signal_.signal_id, last_signal_.ts_ns,
                          last_signal_.confidence_ppm, level};
            if (guard(intent, now_ns)) {
                grid_.mark_ordered(i);
                children_.emplace(intent.client_order_id, Child{static_cast<int>(i), intent.side, intent.quantity, 0});
                result.push_back(intent);
            }
        }
    }

    if (is_reduce_allowed() && can_reduce() && mode_ != RuntimeMode::Normal) {
        const bool sell = deviation_qty_ > 0;
        const int64_t qty = std::min<int64_t>(std::llabs(deviation_qty_), availability_.available_trade_qty);
        Intent intent{config_.t0_instance_id, next_client_order_id(), config_.symbol,
                      static_cast<uint8_t>(sell ? kSell : kBuy), market_.last_e4, qty,
                      mode_ == RuntimeMode::Safe ? IntentSource::Protect : IntentSource::Flat,
                      {}, 0, 0, -1};
        if (guard(intent, now_ns)) {
            children_.emplace(intent.client_order_id, Child{-1, intent.side, intent.quantity, 0});
            result.push_back(intent);
        }
    }
    return result;
}

void T0Instance::process_fill(const lumin::wire::ExecutionReport& report, Child& child) {
    const int64_t previous = child.filled;
    child.filled = std::max(child.filled, std::min(child.requested, report.filled_qty));
    const int64_t delta = child.filled - previous;
    if (delta == 0) return;
    deviation_qty_ += child.side == kBuy ? delta : -delta;
    if (child.level >= 0) {
        grid_.mark_fill(static_cast<size_t>(child.level), delta);
    }
}

void T0Instance::finish_child(const lumin::wire::ExecutionReport& report, Child& child) {
    process_fill(report, child);
    if (child.level >= 0) {
        grid_.mark_terminal(static_cast<size_t>(child.level), child.filled > 0);
    }
    children_.erase(report.client_order_id);
    if (children_.empty()) {
        if (stop_requested_ && deviation_qty_ == 0) {
            lifecycle_ = LifecycleState::Stopped;
            stop_requested_ = false;
        } else if (pause_requested_) {
            lifecycle_ = LifecycleState::Paused;
            pause_requested_ = false;
        }
    }
}

void T0Instance::on_execution_report(const lumin::wire::ExecutionReport& report) {
    if (report.parent_id != config_.t0_instance_id) return;
    auto it = children_.find(report.client_order_id);
    if (it == children_.end()) return;
    Child& child = it->second;
    if (report.rpt_type == kFill) {
        process_fill(report, child);
        if (report.filled_qty >= child.requested) finish_child(report, child);
    } else if (terminal_report(report.rpt_type)) {
        finish_child(report, child);
    } else if (report.rpt_type == kCancelRejected) {
        // The child remains in the in-flight table; its eventual terminal report owns cleanup.
    } else if (report.rpt_type == kAck) {
        // Ack confirms acceptance; the child was already reserved in the parent projection.
    }
}

std::vector<lumin::wire::ChildCancelMsg> T0Instance::cancel_orders(uint8_t reason) const {
    std::vector<lumin::wire::ChildCancelMsg> result;
    result.reserve(children_.size());
    for (const auto& item : children_) {
        lumin::wire::ChildCancelMsg cancel{};
        cancel.parent_id = config_.t0_instance_id;
        cancel.client_order_id = item.first;
        cancel.reason = reason;
        result.push_back(cancel);
    }
    return result;
}

uint64_t T0Instance::next_client_order_id() {
    if (next_order_seq_ > std::numeric_limits<uint32_t>::max()) return 0;
    return (config_.t0_instance_id & 0xFFFFFFFF00000000ULL) | static_cast<uint64_t>(next_order_seq_++);
}

void T0Instance::advance_order_sequence(uint64_t sequence) {
    next_order_seq_ = std::max(next_order_seq_, sequence);
}

int32_t T0Instance::child_grid_index(uint64_t client_order_id) const {
    const auto child = children_.find(client_order_id);
    return child == children_.end() ? -2 : child->second.level;
}

bool T0Instance::restore_child_order(const lumin::wire::ChildOrderMsg& order, int32_t grid_index) {
    const uint64_t sequence = order.client_order_id & 0xFFFFFFFFULL;
    const bool grid = order.source == static_cast<uint8_t>(IntentSource::Grid);
    if (order.parent_id != config_.t0_instance_id || order.client_order_id == 0 || sequence == 0 ||
        (order.client_order_id & 0xFFFFFFFF00000000ULL) != (config_.t0_instance_id & 0xFFFFFFFF00000000ULL) ||
        std::string(order.symbol, strnlen(order.symbol, sizeof(order.symbol))) != config_.symbol ||
        order.acct_id != config_.acct_id || order.prod_id != config_.prod_id ||
        order.qty <= 0 || order.price <= 0 || (order.side != kBuy && order.side != kSell) ||
        order.source < static_cast<uint8_t>(IntentSource::Grid) ||
        order.source > static_cast<uint8_t>(IntentSource::Protect) ||
        (grid && (grid_index < 0 || static_cast<size_t>(grid_index) >= grid_.states().size())) ||
        (grid && (order.side == kSell) != (static_cast<uint32_t>(grid_index) >= config_.band_levels)) ||
        (!grid && grid_index != -1)) return false;
    const auto existing = children_.find(order.client_order_id);
    if (existing != children_.end()) {
        return existing->second.level == grid_index && existing->second.side == order.side &&
               existing->second.requested == order.qty;
    }
    children_.emplace(order.client_order_id, Child{grid_index, order.side, order.qty, 0});
    if (grid) grid_.mark_ordered(static_cast<size_t>(grid_index));
    advance_order_sequence(sequence + 1);
    return true;
}

lumin::wire::ChildOrderMsg T0Instance::to_wire(const Intent& intent) const {
    return encode_child_order(intent, config_);
}

lumin::wire::ResvRequest T0Instance::make_reserve_request(uint64_t request_id, int64_t now_ns) const {
    return encode_reservation(config_.t0_instance_id, config_.max_deviation_qty * config_.anchor_e4,
                              config_.anchor_e4, request_id, now_ns);
}

}  // namespace lumin::t0
