#pragma once

#include <cstdint>
#include <string>

#include "comm/wire/engine_gateway_msgs.h"

namespace lumin::strategy {

enum class AlgoKind : uint8_t { Twap = 1, Pov = 2, Vwap = 3, Smart = 4 };

constexpr bool is_valid_algo(AlgoKind algo)
{
    return algo == AlgoKind::Twap || algo == AlgoKind::Pov || algo == AlgoKind::Vwap ||
           algo == AlgoKind::Smart;
}
enum class ParentStatus : uint8_t { Pending = 0, Running = 1, Paused = 2, Finished = 3, Stopped = 4, Rejected = 5 };
enum class Action : uint8_t { Create = 1, Start = 2, Pause = 3, Resume = 4, Stop = 5, Amend = 6 };

struct MarketData {
    std::string symbol;
    int64_t ts_ns{0};
    int64_t last_e4{0};
    int64_t total_volume{0};
    int64_t bid_depth{0};
    int64_t ask_depth{0};
};

struct Fill {
    uint64_t parent_id{0};
    uint64_t client_order_id{0};
    uint64_t report_seq{0};
    uint8_t report_type{static_cast<uint8_t>(lumin::wire::RptType::kFill)};
    int64_t quantity{0};
    int64_t price_e4{0};
};

struct Config {
    uint64_t parent_id{0};
    uint32_t acct_id{0};
    uint32_t prod_id{0};
    std::string symbol;
    uint8_t side{static_cast<uint8_t>(lumin::wire::Side::kBuy)};
    AlgoKind algo{AlgoKind::Twap};
    int64_t total_qty{0};
    int64_t price_lo{0};
    int64_t price_hi{0};
    int64_t time_start_ns{0};
    int64_t time_end_ns{0};
    int64_t slice_interval_ns{30'000'000'000LL};
    uint32_t price_protect_ppm{0};
    uint32_t max_orders_per_slice{1};
    uint32_t jitter_ppm{0};
    uint32_t participation_ppm{100'000};
    uint32_t depth_cap_ppm{300'000};
};

struct Command {
    Action action{Action::Start};
    Config amendment{};
};

enum class OutputKind : uint8_t { ChildOrder, ChildCancel, ParentState, Progress, CtrlAck, ReservationRequest };

struct Output {
    OutputKind kind{OutputKind::Progress};
    lumin::wire::ChildOrderMsg child_order{};
    lumin::wire::ChildCancelMsg child_cancel{};
    lumin::wire::ParentStateMsg parent_state{};
    lumin::wire::ProgressSnapshotMsg progress{};
    lumin::wire::CtrlAck ctrl_ack{};
    lumin::wire::ResvRequest reservation_request{};
};

struct Snapshot {
    uint64_t parent_id{0};
    ParentStatus status{ParentStatus::Pending};
    int64_t target_qty{0};
    int64_t filled_qty{0};
    int64_t avg_fill_price_e4{0};
    int64_t outstanding_qty{0};
    uint64_t next_client_order_seq{1};
};

}  // namespace lumin::strategy
