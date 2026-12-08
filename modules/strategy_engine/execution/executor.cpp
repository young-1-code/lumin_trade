#include "strategy_engine/execution/executor.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <string_view>

#include "comm/codec/time.h"
#include "comm/id_registry.h"
#include "comm/snowflake_id.h"

namespace lumin::strategy {
namespace {

constexpr int64_t kPpm = 1'000'000;
constexpr int64_t kDefaultReservePriceE4 = 1'000'000;
// Strategy-engine child IDs use a worker id distinct from trade-manager's
// parent-id worker.  The generator is process-wide because one process may
// host many parent executors; sharing it prevents cross-parent collisions.
lumin::comm::SnowflakeIdGenerator g_child_id_generator =
    lumin::comm::SnowflakeIdGenerator::from_env(2, "LUMIN_CHILD_ID_WORKER_ID");

const char* symbol_of(const Config& config) { return config.symbol.c_str(); }

uint8_t state_value(ParentStatus status) { return static_cast<uint8_t>(status); }

int64_t safe_add(int64_t a, int64_t b)
{
    if (b > 0 && a > std::numeric_limits<int64_t>::max() - b) return std::numeric_limits<int64_t>::max();
    if (b < 0 && a < std::numeric_limits<int64_t>::min() - b) return std::numeric_limits<int64_t>::min();
    return a + b;
}

// Scale a non-negative quantity by a parts-per-million factor without
// overflowing before the division.  Market feeds are cumulative counters and
// can legitimately be close to INT64_MAX in long-running replay tests, so a
// direct `value * factor / kPpm` is not safe here.
int64_t scale_ppm(int64_t value, int64_t factor)
{
    if (value <= 0 || factor <= 0) return 0;
    const int64_t whole = value / kPpm;
    const int64_t remainder = value % kPpm;
    if (whole > std::numeric_limits<int64_t>::max() / factor) {
        return std::numeric_limits<int64_t>::max();
    }
    const int64_t scaled_whole = whole * factor;
    const int64_t scaled_remainder = remainder * factor / kPpm;
    if (scaled_whole > std::numeric_limits<int64_t>::max() - scaled_remainder) {
        return std::numeric_limits<int64_t>::max();
    }
    return scaled_whole + scaled_remainder;
}

template <typename Message>
void encode_output_message(const Message& message, StrategySnapshot::PendingOutput& output)
{
    output.payload.assign(reinterpret_cast<const char*>(&message), sizeof(message));
}

template <typename Message>
bool decode_output_message(std::string_view payload, Message& message)
{
    if (payload.size() != sizeof(message)) return false;
    std::memcpy(&message, payload.data(), sizeof(message));
    return true;
}

StrategySnapshot::PendingOutput encode_output(const Output& output)
{
    StrategySnapshot::PendingOutput result;
    result.kind = static_cast<uint8_t>(output.kind);
    switch (output.kind) {
        case OutputKind::ChildOrder: encode_output_message(output.child_order, result); break;
        case OutputKind::ChildCancel: encode_output_message(output.child_cancel, result); break;
        case OutputKind::ParentState: encode_output_message(output.parent_state, result); break;
        case OutputKind::Progress: encode_output_message(output.progress, result); break;
        case OutputKind::CtrlAck: encode_output_message(output.ctrl_ack, result); break;
        case OutputKind::ReservationRequest: encode_output_message(output.reservation_request, result); break;
    }
    return result;
}

bool decode_output(const StrategySnapshot::PendingOutput& encoded, Output& output)
{
    output = Output{};
    output.kind = static_cast<OutputKind>(encoded.kind);
    switch (output.kind) {
        case OutputKind::ChildOrder: return decode_output_message(encoded.payload, output.child_order);
        case OutputKind::ChildCancel: return decode_output_message(encoded.payload, output.child_cancel);
        case OutputKind::ParentState: return decode_output_message(encoded.payload, output.parent_state);
        case OutputKind::Progress: return decode_output_message(encoded.payload, output.progress);
        case OutputKind::CtrlAck: return decode_output_message(encoded.payload, output.ctrl_ack);
        case OutputKind::ReservationRequest:
            return decode_output_message(encoded.payload, output.reservation_request);
    }
    return false;
}

class ExecutorBase : public IExecutor {
public:
    explicit ExecutorBase(Config config) : config_(std::move(config)) {}

    uint64_t parent_id() const override { return config_.parent_id; }
    const Config& config() const override { return config_; }
    ParentStatus status() const override { return status_; }

    bool command(const Command& command) override
    {
        switch (command.action) {
            case Action::Start:
                if (status_ != ParentStatus::Pending && status_ != ParentStatus::Paused) return false;
                start_requested_ = true;
                if (!reservation_held_) {
                    if (!reservation_pending_) emit_reservation_request(1);
                    return true;
                }
                status_ = ParentStatus::Running;
                if (next_slice_ns_ == 0) next_slice_ns_ = config_.time_start_ns;
                emit_state(0);
                return true;
            case Action::Pause:
                if (status_ != ParentStatus::Running) return false;
                cancel_pending(2);
                status_ = ParentStatus::Paused;
                emit_state(1);
                return true;
            case Action::Resume:
                if (status_ != ParentStatus::Paused) return false;
                status_ = ParentStatus::Running;
                next_slice_ns_ = 0;
                emit_state(0);
                return true;
            case Action::Stop:
                if (status_ == ParentStatus::Finished || status_ == ParentStatus::Stopped ||
                    status_ == ParentStatus::Rejected)
                    return false;
                cancel_pending(3);
                request_reservation_release(2);
                status_ = ParentStatus::Stopped;
                emit_state(1);
                return true;
            case Action::Amend:
                return amend(command.amendment);
            case Action::Create:
                return false;
        }
        return false;
    }

    void on_market(const MarketData& market) override
    {
        if (market.symbol != config_.symbol || market.last_e4 <= 0) return;
        market_ = market;
        has_market_ = true;
    }

    void on_fill(const Fill& fill) override
    {
        if (fill.parent_id != config_.parent_id || fill.client_order_id == 0) return;
        if (fill.report_seq != 0 && !processed_reports_.insert(fill.report_seq).second) return;
        const auto it = pending_.find(fill.client_order_id);
        if (it == pending_.end()) return;

        if (fill.report_type == static_cast<uint8_t>(lumin::wire::RptType::kFill)) {
            if (fill.quantity <= 0) return;
            const int64_t accepted = std::min(fill.quantity, it->second);
            const int64_t previous = filled_qty_;
            filled_qty_ = safe_add(filled_qty_, accepted);
            const int64_t weighted = safe_add(avg_fill_price_e4_ * previous, fill.price_e4 * accepted);
            avg_fill_price_e4_ = filled_qty_ > 0 ? weighted / filled_qty_ : 0;
            it->second -= accepted;
            if (it->second == 0) pending_.erase(it);
            if (filled_qty_ >= config_.total_qty) {
                cancel_pending(4);
                request_reservation_release(3);
                status_ = ParentStatus::Finished;
                emit_state(4);
            }
        } else if (fill.report_type == static_cast<uint8_t>(lumin::wire::RptType::kCancelled) ||
                   fill.report_type == static_cast<uint8_t>(lumin::wire::RptType::kRejected) ||
                   fill.report_type == static_cast<uint8_t>(lumin::wire::RptType::kRiskRejected) ||
                   fill.report_type == static_cast<uint8_t>(lumin::wire::RptType::kExpired)) {
            pending_.erase(it);
        }
        emit_progress(fill.price_e4 > 0 ? fill.price_e4 : market_.last_e4);
    }

    void on_reservation(const lumin::wire::ResvEvent& event) override
    {
        if (event.parent_id != config_.parent_id) return;
        const uint8_t expected_kind = config_.side == static_cast<uint8_t>(lumin::wire::Side::kSell) ? 2 : 1;
        if (event.evt != 4 && event.kind != expected_kind) return;
        // Consume events are accounting-only and intentionally carry no
        // request id. Reserve and release responses track separate request
        // ids so a reserve reply delayed past STOP can still be released.
        const bool reserve_response = event.request_id != 0 && event.request_id == reserve_request_id_;
        const bool release_response = event.request_id != 0 && event.request_id == release_request_id_;
        if (event.evt != 2 && !reserve_response && !release_response) return;
        if (event.err_code != 0) {
            reservation_pending_ = false;
            reservation_held_ = false;
            if (release_response || status_ == ParentStatus::Stopped || status_ == ParentStatus::Finished) {
                start_requested_ = false;
                return;
            }
            start_requested_ = false;
            cancel_pending(2);
            status_ = ParentStatus::Rejected;
            emit_state(2);
            emit_progress(market_.last_e4);
            return;
        }
        switch (event.evt) {
            case 1:
                reservation_pending_ = false;
                reservation_held_ = true;
                if (start_requested_ && status_ == ParentStatus::Pending) {
                    status_ = ParentStatus::Running;
                    if (next_slice_ns_ == 0) next_slice_ns_ = config_.time_start_ns;
                    emit_state(0);
                } else if (status_ == ParentStatus::Stopped || !start_requested_) {
                    emit_reservation_request(2);
                }
                break;
            case 2:
                break;
            case 3:
            case 4:
                reservation_pending_ = false;
                reservation_held_ = false;
                break;
            default:
                break;
        }
    }

    void on_timer(int64_t now_ns) override
    {
        if (status_ != ParentStatus::Running) return;
        if (config_.time_end_ns > 0 && now_ns >= config_.time_end_ns) {
            cancel_pending(4);
            if (filled_qty_ >= config_.total_qty) {
                request_reservation_release(3);
                status_ = ParentStatus::Finished;
                emit_state(4);
            } else {
                request_reservation_release(3);
                status_ = ParentStatus::Stopped;
                emit_state(3);
            }
            emit_progress(market_.last_e4);
            return;
        }
        if (!has_market_ || config_.total_qty <= filled_qty_ || now_ns < config_.time_start_ns) return;
        if (next_slice_ns_ != 0 && now_ns < next_slice_ns_) {
            emit_progress(market_.last_e4);
            return;
        }
        if (next_slice_ns_ == 0) next_slice_ns_ = now_ns;
        const int64_t remaining = remaining_qty();
        if (remaining <= 0) {
            // All target quantity may already be in flight. Completion is
            // driven by fills, never by accepted-but-unfilled child orders.
            if (filled_qty_ >= config_.total_qty) {
                status_ = ParentStatus::Finished;
                emit_state(4);
            }
            emit_progress(market_.last_e4);
            return;
        }
        const int64_t slice_qty = plan_slice(now_ns, remaining);
        if (slice_qty > 0) emit_orders(slice_qty);
        const int64_t interval = std::max<int64_t>(1, config_.slice_interval_ns);
        do {
            next_slice_ns_ = safe_add(next_slice_ns_, interval);
        } while (next_slice_ns_ <= now_ns);
        emit_progress(market_.last_e4);
    }

    std::vector<Output> drain() override
    {
        std::vector<Output> result;
        result.swap(outputs_);
        return result;
    }

    void requeue(std::vector<Output> outputs) override
    {
        if (outputs.empty()) return;
        outputs.insert(outputs.end(), std::make_move_iterator(outputs_.begin()),
                       std::make_move_iterator(outputs_.end()));
        outputs_.swap(outputs);
    }

    Snapshot snapshot() const override
    {
        Snapshot result;
        result.parent_id = config_.parent_id;
        result.status = status_;
        result.target_qty = config_.total_qty;
        result.filled_qty = filled_qty_;
        result.avg_fill_price_e4 = avg_fill_price_e4_;
        result.outstanding_qty = outstanding_qty();
        result.next_client_order_seq = next_client_order_seq_;
        return result;
    }

    void requeue_pending_orders() override
    {
        for (const auto& item : pending_) {
            const bool cancel = status_ != ParentStatus::Running;
            const bool already_queued = std::any_of(outputs_.begin(), outputs_.end(), [&](const Output& queued) {
                if (cancel && queued.kind == OutputKind::ChildCancel)
                    return queued.child_cancel.client_order_id == item.first;
                if (!cancel && queued.kind == OutputKind::ChildOrder)
                    return queued.child_order.client_order_id == item.first;
                return false;
            });
            if (already_queued) continue;
            Output output;
            if (!cancel) {
                lumin::wire::ChildOrderMsg order{};
                order.parent_id = config_.parent_id;
                order.client_order_id = item.first;
                order.acct_id = config_.acct_id;
                order.prod_id = config_.prod_id;
                std::strncpy(order.symbol, symbol_of(config_), sizeof(order.symbol) - 1);
                order.biz = static_cast<uint8_t>(lumin::wire::Biz::kSpot);
                order.side = config_.side;
                order.type = static_cast<uint8_t>(lumin::wire::OrdType::kLimit);
                order.source = source();
                order.price = protected_price();
                order.qty = item.second;
                output.kind = OutputKind::ChildOrder;
                output.child_order = order;
            } else {
                output.kind = OutputKind::ChildCancel;
                output.child_cancel.parent_id = config_.parent_id;
                output.child_cancel.client_order_id = item.first;
                output.child_cancel.reason = status_ == ParentStatus::Paused ? 2 : 3;
            }
            outputs_.push_back(output);
        }
    }

    StrategySnapshot durable_snapshot() const override
    {
        StrategySnapshot result;
        result.config = config_;
        result.status = status_;
        result.market = market_;
        result.has_market = has_market_;
        result.start_requested = start_requested_;
        result.reservation_pending = reservation_pending_;
        result.reservation_held = reservation_held_;
        result.reservation_request_id = reservation_request_id_;
        result.reserve_request_id = reserve_request_id_;
        result.release_request_id = release_request_id_;
        result.filled_qty = filled_qty_;
        result.avg_fill_price_e4 = avg_fill_price_e4_;
        result.next_slice_ns = next_slice_ns_;
        result.next_client_order_seq = next_client_order_seq_;
        result.next_client_order_id = std::max<uint64_t>(1, g_child_id_generator.last());
        result.pending.reserve(pending_.size());
        for (const auto& item : pending_) result.pending.push_back({item.first, item.second});
        result.processed_reports.reserve(processed_reports_.size());
        for (const uint64_t sequence : processed_reports_) result.processed_reports.push_back(sequence);
        result.outbox.reserve(outputs_.size());
        for (const auto& output : outputs_) result.outbox.push_back(encode_output(output));
        snapshot_strategy_fields(result);
        return result;
    }

    bool restore(const StrategySnapshot& snapshot) override
    {
        if ((snapshot.version != StrategySnapshot::kLegacyVersion && snapshot.version != StrategySnapshot::kVersion) ||
            snapshot.config.parent_id != config_.parent_id ||
            snapshot.config.algo != config_.algo || !is_valid_algo(snapshot.config.algo) || snapshot.next_client_order_seq == 0 ||
            snapshot.next_client_order_id == 0 || snapshot.filled_qty < 0 ||
            snapshot.filled_qty > snapshot.config.total_qty ||
            static_cast<uint8_t>(snapshot.status) > static_cast<uint8_t>(ParentStatus::Rejected)) return false;
        std::unordered_map<uint64_t, int64_t> pending;
        pending.reserve(snapshot.pending.size());
        for (const auto& item : snapshot.pending) {
            if (item.client_order_id == 0 || item.quantity <= 0 ||
                !pending.emplace(item.client_order_id, item.quantity).second) return false;
        }
        std::unordered_set<uint64_t> reports;
        reports.reserve(snapshot.processed_reports.size());
        for (const uint64_t sequence : snapshot.processed_reports) {
            if (sequence == 0 || !reports.insert(sequence).second) return false;
        }
        std::vector<Output> outputs;
        outputs.reserve(snapshot.outbox.size());
        for (const auto& encoded : snapshot.outbox) {
            Output output;
            if (!decode_output(encoded, output)) return false;
            outputs.push_back(output);
        }
        config_ = snapshot.config;
        status_ = snapshot.status;
        market_ = snapshot.market;
        has_market_ = snapshot.has_market;
        start_requested_ = snapshot.start_requested;
        reservation_pending_ = snapshot.reservation_pending;
        reservation_held_ = snapshot.reservation_held;
        reservation_request_id_ = snapshot.reservation_request_id;
        reserve_request_id_ = snapshot.reserve_request_id;
        release_request_id_ = snapshot.release_request_id;
        filled_qty_ = snapshot.filled_qty;
        avg_fill_price_e4_ = snapshot.avg_fill_price_e4;
        next_slice_ns_ = snapshot.next_slice_ns;
        next_client_order_seq_ = snapshot.next_client_order_seq;
        g_child_id_generator.observe(snapshot.next_client_order_id);
        pending_ = std::move(pending);
        processed_reports_ = std::move(reports);
        outputs_ = std::move(outputs);
        restore_strategy_fields(snapshot);
        return true;
    }

protected:
    virtual int64_t plan_slice(int64_t now_ns, int64_t remaining) = 0;
    virtual uint8_t source() const = 0;
    virtual void snapshot_strategy_fields(StrategySnapshot&) const {}
    virtual void restore_strategy_fields(const StrategySnapshot&) {}

    int64_t remaining_qty() const { return std::max<int64_t>(0, config_.total_qty - filled_qty_ - outstanding_qty()); }
    int64_t outstanding_qty() const
    {
        int64_t result = 0;
        for (const auto& item : pending_) result = safe_add(result, item.second);
        return result;
    }

    int64_t protected_price() const
    {
        int64_t price = market_.last_e4;
        if (config_.price_protect_ppm > 0) {
            const int64_t band = market_.last_e4 * static_cast<int64_t>(config_.price_protect_ppm) / kPpm;
            if (config_.side == static_cast<uint8_t>(lumin::wire::Side::kBuy)) {
                price = std::min(price, safe_add(market_.last_e4, band));
            } else {
                price = std::max(price, safe_add(market_.last_e4, -band));
            }
        }
        if (config_.price_lo > 0) price = std::max(price, config_.price_lo);
        if (config_.price_hi > 0) price = std::min(price, config_.price_hi);
        return price;
    }

    const MarketData& market() const { return market_; }

private:
    bool amend(const Config& amendment)
    {
        if (status_ != ParentStatus::Pending && status_ != ParentStatus::Running && status_ != ParentStatus::Paused) return false;
        if (amendment.parent_id != config_.parent_id || amendment.total_qty < filled_qty_ || amendment.total_qty <= 0)
            return false;
        if (!amendment.symbol.empty() && amendment.symbol != config_.symbol) return false;
        config_.total_qty = amendment.total_qty;
        if (amendment.price_lo > 0) config_.price_lo = amendment.price_lo;
        if (amendment.price_hi > 0) config_.price_hi = amendment.price_hi;
        if (amendment.slice_interval_ns > 0) config_.slice_interval_ns = amendment.slice_interval_ns;
        if (amendment.max_orders_per_slice > 0) config_.max_orders_per_slice = amendment.max_orders_per_slice;
        if (amendment.jitter_ppm > 0) config_.jitter_ppm = amendment.jitter_ppm;
        if (amendment.participation_ppm > 0) config_.participation_ppm = amendment.participation_ppm;
        if (amendment.depth_cap_ppm > 0) config_.depth_cap_ppm = amendment.depth_cap_ppm;
        next_slice_ns_ = 0;
        emit_progress(market_.last_e4);
        return true;
    }

    void emit_orders(int64_t quantity)
    {
        const uint32_t max_orders = std::max<uint32_t>(1, config_.max_orders_per_slice);
        int64_t left = quantity;
        for (uint32_t i = 0; i < max_orders && left > 0; ++i) {
            const int64_t part = std::max<int64_t>(1, (left + static_cast<int64_t>(max_orders - i) - 1) /
                                                        static_cast<int64_t>(max_orders - i));
            lumin::wire::ChildOrderMsg order{};
            order.parent_id = config_.parent_id;
            order.intent_id = next_client_order_seq_++;
            order.client_order_id = g_child_id_generator.next();
            order.acct_id = config_.acct_id;
            order.prod_id = config_.prod_id;
            std::strncpy(order.symbol, symbol_of(config_), sizeof(order.symbol) - 1);
            order.biz = static_cast<uint8_t>(lumin::wire::Biz::kSpot);
            order.side = config_.side;
            order.type = static_cast<uint8_t>(lumin::wire::OrdType::kLimit);
            order.source = source();
            order.price = protected_price();
            order.qty = part;
            Output output;
            output.kind = OutputKind::ChildOrder;
            output.child_order = order;
            outputs_.push_back(output);
            pending_[order.client_order_id] = part;
            left -= part;
        }
    }

    void emit_reservation_request(uint8_t reason)
    {
        const int64_t price = has_market_ && market_.last_e4 > 0
                                  ? market_.last_e4
                                  : (config_.price_hi > 0 ? config_.price_hi
                                                          : (config_.price_lo > 0 ? config_.price_lo
                                                                                  : kDefaultReservePriceE4));
        Output output;
        output.kind = OutputKind::ReservationRequest;
        output.reservation_request.parent_id = config_.parent_id;
        output.reservation_request.request_id = ++reservation_request_id_;
        output.reservation_request.kind = config_.side == static_cast<uint8_t>(lumin::wire::Side::kSell) ? 2 : 1;
        output.reservation_request.op = reason == 1 ? 1 : 2;
        output.reservation_request.reason = reason;
        output.reservation_request.qty = std::max<int64_t>(0, config_.total_qty - filled_qty_);
        output.reservation_request.amount = output.reservation_request.kind == 1
                                                ? safe_mul(output.reservation_request.qty, price)
                                                : 0;
        output.reservation_request.price_ref = price;
        output.reservation_request.ts_ns = market_.ts_ns;
        reservation_pending_ = true;
        if (output.reservation_request.op == 1) reserve_request_id_ = output.reservation_request.request_id;
        else release_request_id_ = output.reservation_request.request_id;
        outputs_.push_back(output);
    }

    void request_reservation_release(uint8_t reason)
    {
        start_requested_ = false;
        if (reservation_held_ || reservation_pending_) emit_reservation_request(reason);
    }

    static int64_t safe_mul(int64_t left, int64_t right)
    {
        if (left <= 0 || right <= 0) return 0;
        if (left > std::numeric_limits<int64_t>::max() / right) return std::numeric_limits<int64_t>::max();
        return left * right;
    }

    void cancel_pending(uint8_t reason)
    {
        for (const auto& item : pending_) {
            Output output;
            output.kind = OutputKind::ChildCancel;
            output.child_cancel.parent_id = config_.parent_id;
            output.child_cancel.client_order_id = item.first;
            output.child_cancel.reason = reason;
            outputs_.push_back(output);
        }
    }

    void emit_state(uint8_t term_reason)
    {
        Output output;
        output.kind = OutputKind::ParentState;
        output.parent_state.parent_id = config_.parent_id;
        output.parent_state.state = state_value(status_);
        output.parent_state.term_reason = term_reason;
        output.parent_state.filled_qty = filled_qty_;
        output.parent_state.avg_fill_price = avg_fill_price_e4_;
        // Replay fixtures can carry historical market timestamps. State
        // events are process observations and must remain newer than the
        // command acknowledgement in the BFF/read model, so never publish an
        // event timestamp older than the local wall clock.
        output.parent_state.ts_ns = event_ts_ns();
        outputs_.push_back(output);
    }

    void emit_progress(int64_t price)
    {
        (void)price;
        Output output;
        output.kind = OutputKind::Progress;
        output.progress.parent_id = config_.parent_id;
        output.progress.target_qty = config_.total_qty;
        output.progress.filled_qty = filled_qty_;
        output.progress.avg_fill_price = avg_fill_price_e4_;
        output.progress.progress_ppm = config_.total_qty > 0
                                           ? static_cast<uint32_t>(std::min<int64_t>(kPpm, filled_qty_ * kPpm / config_.total_qty))
                                           : 0;
        output.progress.ts_ns = event_ts_ns();
        outputs_.push_back(output);
    }

    int64_t event_ts_ns() const
    {
        const int64_t now = static_cast<int64_t>(lumin::codec::epoch_ns_now());
        return std::max<int64_t>(market_.ts_ns, now);
    }

protected:
    Config config_;
    ParentStatus status_{ParentStatus::Pending};
    MarketData market_{};
    bool has_market_{false};
    bool start_requested_{false};
    bool reservation_pending_{false};
    bool reservation_held_{false};
    uint64_t reservation_request_id_{0};
    uint64_t reserve_request_id_{0};
    uint64_t release_request_id_{0};
    int64_t filled_qty_{0};
    int64_t avg_fill_price_e4_{0};
    int64_t next_slice_ns_{0};
    uint64_t next_client_order_seq_{1};
    std::unordered_map<uint64_t, int64_t> pending_;
    std::unordered_set<uint64_t> processed_reports_;
    std::vector<Output> outputs_;
};

class TwapExecutor final : public ExecutorBase {
public:
    explicit TwapExecutor(Config config) : ExecutorBase(std::move(config)) {}

protected:
    int64_t plan_slice(int64_t now_ns, int64_t remaining) override
    {
        const int64_t interval = std::max<int64_t>(1, config_.slice_interval_ns);
        const int64_t end = config_.time_end_ns > now_ns ? config_.time_end_ns : safe_add(now_ns, interval);
        const int64_t slices_left = std::max<int64_t>(1, (end - now_ns + interval - 1) / interval);
        int64_t quantity = std::max<int64_t>(1, (remaining + slices_left - 1) / slices_left);
        if (config_.jitter_ppm > 0) {
            const int64_t jitter = quantity * static_cast<int64_t>(config_.jitter_ppm) / kPpm;
            if ((next_client_order_seq_ & 1U) != 0U) quantity += jitter;
            else quantity = std::max<int64_t>(1, quantity - jitter);
        }
        return std::min(quantity, remaining);
    }

    uint8_t source() const override { return static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoTwap); }
};

class PovExecutor final : public ExecutorBase {
public:
    explicit PovExecutor(Config config) : ExecutorBase(std::move(config)) {}

protected:
    void snapshot_strategy_fields(StrategySnapshot& snapshot) const override
    {
        snapshot.pov_last_volume = last_volume_;
        snapshot.pov_has_volume = has_volume_;
    }

    void restore_strategy_fields(const StrategySnapshot& snapshot) override
    {
        last_volume_ = snapshot.pov_last_volume;
        has_volume_ = snapshot.pov_has_volume;
    }

    int64_t plan_slice(int64_t, int64_t remaining) override
    {
        if (!has_volume_) {
            last_volume_ = std::max<int64_t>(0, market().total_volume);
            has_volume_ = true;
            return 0;
        }
        const int64_t previous = last_volume_;
        if (market().total_volume < previous) {
            last_volume_ = market().total_volume;
            return 0;
        }
        last_volume_ = market().total_volume;
        const int64_t volume_delta = std::max<int64_t>(0, market().total_volume - previous);
        const int64_t target = scale_ppm(volume_delta, config_.participation_ppm);
        const int64_t visible = config_.side == static_cast<uint8_t>(lumin::wire::Side::kBuy) ? market().ask_depth : market().bid_depth;
        const int64_t depth_cap = visible > 0 ? scale_ppm(visible, config_.depth_cap_ppm) : 0;
        if (target <= 0 || depth_cap <= 0) return 0;
        return std::min({remaining, target, depth_cap});
    }

    uint8_t source() const override { return static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoPov); }

private:
    int64_t last_volume_{0};
    bool has_volume_{false};
};

// VWAP MVP follows observed cumulative market volume.  Because the frozen
// market wire message carries cumulative volume (rather than a full profile),
// each volume bucket produces a participation-sized slice and a time-based
// catch-up floor prevents a thin tape from starving the parent.
class VwapExecutor final : public ExecutorBase {
public:
    explicit VwapExecutor(Config config) : ExecutorBase(std::move(config)) {}

protected:
    void snapshot_strategy_fields(StrategySnapshot& snapshot) const override
    {
        snapshot.pov_last_volume = last_volume_;
        snapshot.pov_has_volume = has_volume_;
    }

    void restore_strategy_fields(const StrategySnapshot& snapshot) override
    {
        last_volume_ = snapshot.pov_last_volume;
        has_volume_ = snapshot.pov_has_volume;
    }

    int64_t plan_slice(int64_t now_ns, int64_t remaining) override
    {
        const int64_t interval = std::max<int64_t>(1, config_.slice_interval_ns);
        const int64_t end = config_.time_end_ns > now_ns ? config_.time_end_ns : safe_add(now_ns, interval);
        const int64_t slices_left = std::max<int64_t>(1, (end - now_ns + interval - 1) / interval);
        if (!has_volume_) {
            last_volume_ = std::max<int64_t>(0, market().total_volume);
            has_volume_ = true;
            return 0;
        }
        const int64_t previous = last_volume_;
        // A cumulative volume feed may reset at a session boundary. Treat the
        // first tick after the reset as a new baseline instead of waiting for
        // the new counter to catch up with the previous session.
        if (market().total_volume < previous) {
            last_volume_ = std::max<int64_t>(0, market().total_volume);
            return 0;
        }
        last_volume_ = market().total_volume;
        const int64_t volume_delta = std::max<int64_t>(0, market().total_volume - previous);
        const int64_t volume_target = scale_ppm(volume_delta, config_.participation_ppm);
        const int64_t time_floor = std::max<int64_t>(1, (remaining + slices_left - 1) / slices_left);
        return std::min(remaining, std::max(volume_target, time_floor));
    }

    uint8_t source() const override { return static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoVwap); }

private:
    int64_t last_volume_{0};
    bool has_volume_{false};
};

// Smart execution is an adaptive policy over the same safe child-order
// surface. It follows observed volume, increases urgency when behind its
// time curve, and uses visible opposite-side depth as a bounded multiplier.
class SmartExecutor final : public ExecutorBase {
public:
    explicit SmartExecutor(Config config) : ExecutorBase(std::move(config)) {}

protected:
    void snapshot_strategy_fields(StrategySnapshot& snapshot) const override
    {
        snapshot.pov_last_volume = last_volume_;
        snapshot.pov_has_volume = has_volume_;
    }

    void restore_strategy_fields(const StrategySnapshot& snapshot) override
    {
        last_volume_ = snapshot.pov_last_volume;
        has_volume_ = snapshot.pov_has_volume;
    }

    int64_t plan_slice(int64_t now_ns, int64_t remaining) override
    {
        const int64_t interval = std::max<int64_t>(1, config_.slice_interval_ns);
        const int64_t end = config_.time_end_ns > now_ns ? config_.time_end_ns : safe_add(now_ns, interval);
        const int64_t slices_left = std::max<int64_t>(1, (end - now_ns + interval - 1) / interval);
        if (!has_volume_) {
            last_volume_ = std::max<int64_t>(0, market().total_volume);
            has_volume_ = true;
            return 0;
        }
        const int64_t previous = last_volume_;
        if (market().total_volume < previous) {
            last_volume_ = std::max<int64_t>(0, market().total_volume);
            return 0;
        }
        last_volume_ = market().total_volume;
        const int64_t volume_delta = std::max<int64_t>(0, market().total_volume - previous);
        const int64_t visible = config_.side == static_cast<uint8_t>(lumin::wire::Side::kBuy)
                                    ? market().ask_depth
                                    : market().bid_depth;
        const int64_t same_side = config_.side == static_cast<uint8_t>(lumin::wire::Side::kBuy)
                                      ? market().bid_depth
                                      : market().ask_depth;
        const int64_t imbalance = visible > 0 && same_side > 0
                                      ? std::clamp<int64_t>(static_cast<int64_t>(
                                                                  static_cast<long double>(visible) * kPpm /
                                                                  static_cast<long double>(same_side)),
                                                            500'000, 2'000'000)
                                      : kPpm;
        const int64_t volume_target = scale_ppm(scale_ppm(volume_delta, config_.participation_ppm), imbalance);
        const int64_t urgency = std::max<int64_t>(1, (remaining + slices_left - 1) / slices_left);
        return std::min(remaining, std::max(volume_target, urgency));
    }

    uint8_t source() const override { return static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoSmart); }

private:
    int64_t last_volume_{0};
    bool has_volume_{false};
};

}  // namespace

std::unique_ptr<IExecutor> make_executor(const Config& config)
{
    if (config.algo == AlgoKind::Pov) return std::make_unique<PovExecutor>(config);
    if (config.algo == AlgoKind::Vwap) return std::make_unique<VwapExecutor>(config);
    if (config.algo == AlgoKind::Smart) return std::make_unique<SmartExecutor>(config);
    return std::make_unique<TwapExecutor>(config);
}

}  // namespace lumin::strategy
