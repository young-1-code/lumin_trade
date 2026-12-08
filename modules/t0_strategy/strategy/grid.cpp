#include "t0_strategy/strategy/grid.hpp"

namespace lumin::t0 {
namespace {
constexpr int64_t kPpm = 1'000'000;
}

GridBook::GridBook(uint32_t levels, int64_t step_ppm, int64_t quantity)
    : levels_(levels == 0 ? 1 : levels), step_ppm_(step_ppm), quantity_(quantity),
      states_(static_cast<size_t>(levels_) * 2U, LevelState::Dormant),
      filled_(states_.size(), 0) {}

void GridBook::reset() {
    std::fill(states_.begin(), states_.end(), LevelState::Dormant);
    std::fill(filled_.begin(), filled_.end(), 0);
}

void GridBook::arm(const Signal& signal, uint32_t low, uint32_t high) {
    reset();
    const uint32_t count = signal.confidence_ppm >= high ? levels_ : signal.confidence_ppm >= low ? 1U : 0U;
    if (count == 0 || signal.direction == 0) return;
    const size_t offset = signal.direction > 0 ? levels_ : 0U;
    for (uint32_t i = 0; i < count; ++i) states_[offset + i] = LevelState::Armed;
}

bool GridBook::is_armed(size_t index) const { return index < states_.size() && states_[index] == LevelState::Armed; }

void GridBook::mark_ordered(size_t index) {
    if (index < states_.size()) states_[index] = LevelState::Ordered;
}

void GridBook::mark_fill(size_t index, int64_t quantity) {
    if (index >= states_.size()) return;
    filled_[index] += quantity;
    states_[index] = LevelState::Filled;
}

void GridBook::mark_terminal(size_t index, bool had_fill) {
    if (index < states_.size()) states_[index] = had_fill ? LevelState::WaitingRecovery : LevelState::Dormant;
}

int64_t GridBook::price(int level, bool sell, int64_t anchor_e4) const {
    const int64_t delta = anchor_e4 * step_ppm_ * static_cast<int64_t>(level + 1) / kPpm;
    return sell ? anchor_e4 + delta : anchor_e4 - delta;
}

}  // namespace lumin::t0
