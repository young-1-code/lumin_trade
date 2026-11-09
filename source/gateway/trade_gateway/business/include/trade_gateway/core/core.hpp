#pragma once
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "trade_gateway/adapter/adapter.hpp"
#include "trade_gateway/journal/journal.hpp"
#include "trade_gateway/risk/risk.hpp"
namespace lumin::trade_gateway {
class GatewayCore {
 public:
    explicit GatewayCore(std::shared_ptr<ITradingAdapter>, std::shared_ptr<Journal> = std::make_shared<Journal>(),
                         std::shared_ptr<IRiskChecker> = std::make_shared<BasicRiskChecker>());
    void start();
    void stop();
    uint64_t place(const OrderRequest&);
    bool cancel(uint64_t);
    const Order* find(uint64_t) const;
    uint64_t idempotent_result(uint64_t, const std::string&) const;
    const std::vector<ExecutionReport>& reports() const { return reports_; }
    const Journal& journal() const { return *journal_; }

 private:
    void on_report(const ExecutionReport&);
    bool valid(const OrderRequest&) const;
    std::shared_ptr<ITradingAdapter> adapter_;
    std::shared_ptr<Journal> journal_;
    std::shared_ptr<IRiskChecker> risk_;
    uint64_t next_cl_ord_id_{1};
    uint64_t gateway_seq_{0};
    std::unordered_map<uint64_t, Order> orders_;
    std::unordered_map<std::string, uint64_t> idempotency_;
    std::unordered_set<uint64_t> processed_reports_;
    std::vector<ExecutionReport> reports_;
};
}  // namespace lumin::trade_gateway
