#include "trade_gateway/risk/risk.hpp"
namespace lumin::trade_gateway {
RiskDecision BasicRiskChecker::check(const OrderRequest& request) const {
  if (kill_switch_) return {RiskCode::KillSwitch, "gateway kill switch"};
  if (request.account_id == 0 || request.symbol.empty() || request.idempotency_key.empty() || request.price_e4 <= 0 || request.quantity <= 0) return {RiskCode::InvalidRequest, "invalid order request"};
  return {};
}
} // namespace lumin::trade_gateway
