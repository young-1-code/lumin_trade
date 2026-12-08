#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/md_msgs.h"
#include "strategy_engine/execution/executor.hpp"
#include "strategy_engine/state/state_store.hpp"

namespace lumin::strategy {

enum class InputKind : uint8_t {
    EntityControl,
    Market,
    ExecutionReport,
    ReservationEvent,
    ResyncBegin,
    ResyncEnd,
};

struct Input {
    InputKind kind{InputKind::Market};
    lumin::wire::EntityCtrl entity_control{};
    lumin::wire::MdL1Snapshot market{};
    lumin::wire::ExecutionReport report{};
    lumin::wire::ResvEvent reservation{};
    lumin::wire::ResyncMark resync{};
};

class IProcessTransport {
public:
    virtual ~IProcessTransport() = default;
    virtual bool poll(Input& input) = 0;
    virtual bool publish(const Output& output) = 0;
    virtual bool closed() const { return false; }
};

class StrategyProcess final {
public:
    explicit StrategyProcess(std::unique_ptr<IProcessTransport> transport = nullptr,
                             std::shared_ptr<IStrategyStateStore> state_store = nullptr);

    bool submit(const Input& input);
    size_t run_once(int64_t now_ns);
    int run();

    void request_stop() { stopping_.store(true); }
    bool stopping() const { return stopping_.load(); }
    size_t executor_count() const { return executors_.size(); }
    IExecutor* find(uint64_t parent_id);
    bool resyncing() const { return resyncing_; }
    bool durable_failure() const { return durable_failure_; }
    bool restore_all();
    bool persist_executor(IExecutor& executor);

private:
    bool handle_control(const lumin::wire::EntityCtrl& control);
    void handle_market(const lumin::wire::MdL1Snapshot& market);
    void handle_report(const lumin::wire::ExecutionReport& report);
    void handle_reservation(const lumin::wire::ResvEvent& event);
    void handle_resync(const lumin::wire::ResyncMark& mark, bool begin);
    bool publish_outputs(IExecutor& executor);
    static Config decode_config(const lumin::wire::EntityCtrl& control);
    static MarketData decode_market(const lumin::wire::MdL1Snapshot& market);
    static Fill decode_fill(const lumin::wire::ExecutionReport& report);

    std::unique_ptr<IProcessTransport> transport_;
    std::shared_ptr<IStrategyStateStore> state_store_;
    std::unordered_map<uint64_t, std::unique_ptr<IExecutor>> executors_;
    std::atomic<bool> stopping_{false};
    bool resyncing_{false};
    bool durable_failure_{false};
    uint64_t resync_boot_id_{0};
    uint32_t resync_records_{0};
    size_t published_outputs_{0};
};

}  // namespace lumin::strategy
