#pragma once

#include <cstdint>
#include <vector>

#include "t0_strategy/strategy/types.hpp"

namespace lumin::t0 {

class GridBook final {
public:
    GridBook(uint32_t levels, int64_t step_ppm, int64_t quantity);

    void reset();
    void arm(const Signal& signal, uint32_t low_confidence_ppm, uint32_t high_confidence_ppm);
    bool is_armed(size_t index) const;
    void mark_ordered(size_t index);
    void mark_fill(size_t index, int64_t quantity);
    void mark_terminal(size_t index, bool had_fill);
    int64_t price(int level, bool sell, int64_t anchor_e4) const;
    int64_t quantity() const { return quantity_; }
    uint32_t levels() const { return levels_; }
    const std::vector<LevelState>& states() const { return states_; }

private:
    uint32_t levels_;
    int64_t step_ppm_;
    int64_t quantity_;
    std::vector<LevelState> states_;
    std::vector<int64_t> filled_;
};

}  // namespace lumin::t0
