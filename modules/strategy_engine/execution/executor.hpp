#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "strategy_engine/state/state_store.hpp"
#include "strategy_engine/domain/types.hpp"

namespace lumin::strategy {

class IExecutor {
public:
    virtual ~IExecutor() = default;
    virtual uint64_t parent_id() const = 0;
    virtual const Config& config() const = 0;
    virtual ParentStatus status() const = 0;
    virtual bool command(const Command& command) = 0;
    virtual void on_market(const MarketData& market) = 0;
    virtual void on_fill(const Fill& fill) = 0;
    virtual void on_reservation(const lumin::wire::ResvEvent& event) = 0;
    virtual void on_timer(int64_t now_ns) = 0;
    virtual std::vector<Output> drain() = 0;
    // Put an undelivered batch back at the front of the executor outbox after
    // a transport publish failure.
    virtual void requeue(std::vector<Output> outputs) = 0;
    virtual Snapshot snapshot() const = 0;
    // Requeue outstanding child orders after restoring a durable image or
    // completing a gateway RESYNC. Gateway-side idempotency makes retries
    // safe when the previous publish crossed the crash boundary.
    virtual void requeue_pending_orders() = 0;
    // Durable image used by StrategyProcess for restart recovery.  The
    // lightweight Snapshot above remains the projection used by callers that
    // only need progress counters.
    virtual StrategySnapshot durable_snapshot() const = 0;
    virtual bool restore(const StrategySnapshot& snapshot) = 0;
};

std::unique_ptr<IExecutor> make_executor(const Config& config);

}  // namespace lumin::strategy
