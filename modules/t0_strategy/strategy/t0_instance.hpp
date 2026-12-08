#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "comm/wire/engine_gateway_msgs.h"
#include "t0_strategy/strategy/grid.hpp"
#include "t0_strategy/strategy/types.hpp"

namespace lumin::t0 {

class T0Instance final {
public:
    explicit T0Instance(Config config);
    bool start(int64_t now_ns, int64_t anchor_e4);
    // Mark a start request as waiting for the authoritative reservation
    // response. The instance remains Loaded until set_reservation_result()
    // receives the matching accepted event.
    bool request_start(uint64_t request_id, int64_t anchor_e4);
    bool pause();
    bool resume();
    bool stop();
    void enter_day_end();
    void begin_resync();
    void set_reservation_result(uint64_t request_id, bool accepted, int64_t now_ns = 0);
    bool on_signal(const Signal& signal);
    void on_market(const Market& market, int64_t now_ns);
    bool on_availability(const Availability& availability);
    void on_close_window();
    std::vector<Intent> decide(int64_t now_ns);
    void on_execution_report(const lumin::wire::ExecutionReport& report);
    // Rebuild a committed decision before replaying its authoritative reports.
    // grid_index=-1 identifies flat/protect intents; grid orders use the exact
    // index because rounded prices can be shared by more than one level.
    bool restore_child_order(const lumin::wire::ChildOrderMsg& order, int32_t grid_index);
    int32_t child_grid_index(uint64_t client_order_id) const;
    void advance_order_sequence(uint64_t sequence);
    uint64_t next_order_sequence() const { return next_order_seq_; }
    std::vector<lumin::wire::ChildCancelMsg> cancel_orders(uint8_t reason) const;
    lumin::wire::ChildOrderMsg to_wire(const Intent& intent) const;
    lumin::wire::ResvRequest make_reserve_request(uint64_t request_id, int64_t now_ns) const;

    LifecycleState lifecycle() const { return lifecycle_; }
    RuntimeMode mode() const { return mode_; }
    int64_t deviation_qty() const { return deviation_qty_; }
    int64_t pending_qty() const;
    int64_t available_trade_qty() const { return availability_.available_trade_qty; }
    const Config& config() const { return config_; }
    const std::vector<LevelState>& level_states() const { return grid_.states(); }

private:
    struct Child { int level{-1}; uint8_t side{0}; int64_t requested{0}; int64_t filled{0}; };
    bool can_reduce() const;
    bool guard(const Intent& intent, int64_t now_ns) const;
    bool is_grid_allowed() const;
    bool is_reduce_allowed() const;
    void process_fill(const lumin::wire::ExecutionReport& report, Child& child);
    void finish_child(const lumin::wire::ExecutionReport& report, Child& child);
    uint64_t next_client_order_id();

    Config config_;
    LifecycleState lifecycle_{LifecycleState::Loaded};
    RuntimeMode mode_{RuntimeMode::Dormant};
    ReservationState reservation_{};
    Availability availability_{};
    Market market_{};
    Signal last_signal_{};
    bool has_signal_{false};
    int64_t deviation_qty_{0};
    uint64_t next_order_seq_{1};
    GridBook grid_;
    std::unordered_map<uint64_t, Child> children_;
    bool pause_requested_{false};
    bool stop_requested_{false};
    bool start_pending_{false};
    int64_t pending_start_anchor_e4_{0};
};

}  // namespace lumin::t0
