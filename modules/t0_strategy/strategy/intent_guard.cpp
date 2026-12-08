#include "t0_strategy/strategy/intent_guard.hpp"

#include <cstdlib>

namespace lumin::t0 {
namespace {
constexpr uint8_t kBuy = 1;
constexpr int64_t kPpm = 1'000'000;
}

bool IntentGuard::check(const Intent& intent, const GuardContext& c) {
    if (intent.quantity <= 0 || intent.price_e4 <= 0 || c.market_last_e4 <= 0) return false;
    int64_t projected = c.deviation_qty + c.pending_buy_qty - c.pending_sell_qty;
    projected += intent.side == kBuy ? intent.quantity : -intent.quantity;
    if (intent.source == IntentSource::Grid && std::llabs(projected) > c.max_deviation_qty) return false;
    if (intent.source == IntentSource::Grid &&
        (!c.has_signal || c.now_ns - c.signal_ts_ns > c.signal_stale_ns ||
         c.signal_confidence_ppm < c.min_confidence_ppm)) return false;
    if (intent.source != IntentSource::Grid && intent.quantity > c.available_trade_qty) return false;
    const int64_t distance = std::llabs(intent.price_e4 - c.market_last_e4);
    return distance <= c.market_last_e4 * (c.band_step_ppm + c.chase_limit_ppm) / kPpm;
}

}  // namespace lumin::t0
