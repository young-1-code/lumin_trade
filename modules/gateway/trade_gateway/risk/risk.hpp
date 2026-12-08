#pragma once
#include <string>

#include "trade_gateway/domain/domain.hpp"
namespace lumin::trade_gateway {
enum class RiskCode { kPass = 0, kInvalidRequest = 100, kKillSwitch = 101 };
struct RiskDecision {
    RiskCode code{RiskCode::kPass};
    std::string message;
    bool passed() const { return code == RiskCode::kPass; }
};
class IRiskChecker {
 public:
    virtual ~IRiskChecker() = default;
    virtual RiskDecision check(const OrderRequest&) const = 0;
};
class BasicRiskChecker final : public IRiskChecker {
 public:
    RiskDecision check(const OrderRequest&) const override;
    void set_kill_switch(bool enabled) { kill_switch_ = enabled; }
    bool kill_switch() const { return kill_switch_; }

 private:
    bool kill_switch_{false};
};
}  // namespace lumin::trade_gateway
