#pragma once
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "trade_gateway/core/account_manager.hpp"
#include "trade_gateway/risk/risk.hpp"
#include "trade_gateway/state/state.hpp"
namespace lumin::trade_gateway {
class GatewayCore {
 public:
    explicit GatewayCore(std::shared_ptr<AccountAdapterManager>,
                         std::shared_ptr<IStateStore> = std::make_shared<MemoryStateStore>(),
                         std::shared_ptr<IRiskChecker> = std::make_shared<BasicRiskChecker>());
    void start();
    void stop();
    uint64_t place(const OrderRequest&);
    bool cancel(uint64_t);
    const Order* find(uint64_t) const;
    uint64_t idempotent_result(uint64_t, const std::string&) const;
    // Reserve the next gateway report sequence for a report that is produced
    // outside the adapter callback (for example a gateway-side risk or cancel
    // rejection). The reservation is persisted together with the state
    // snapshot so subsequent adapter reports cannot reuse the sequence after
    // a restart.
    uint64_t allocate_report_seq();
    const std::vector<ExecutionReport>& reports() const { return reports_; }
    bool persistence_healthy() const { return persistence_healthy_; }
    AccountAdapterManager* account_manager() const { return account_manager_.get(); }

 private:
    void on_report(const ExecutionReport&);
    bool valid(const OrderRequest&) const;
    StateSnapshot snapshot() const;
    bool commit(StateSnapshot);
    std::shared_ptr<AccountAdapterManager> account_manager_;
    std::shared_ptr<IStateStore> state_;
    std::shared_ptr<IRiskChecker> risk_;
    uint64_t next_cl_ord_id_{1};
    uint64_t gateway_seq_{0};
    std::unordered_map<uint64_t, Order> orders_;
    std::unordered_map<std::string, uint64_t> idempotency_;
    std::unordered_set<uint64_t> processed_reports_;
    std::vector<ExecutionReport> reports_;
    uint64_t state_revision_{0};
    StateEvent last_state_event_{StateEvent::kNone};
    bool persistence_healthy_{true};
    // Real SDK callbacks arrive on vendor-owned threads. Serialize their
    // normalized reports before mutating the durable order snapshot.
    mutable std::mutex report_mutex_;
};
}  // namespace lumin::trade_gateway
