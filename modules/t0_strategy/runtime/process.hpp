#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "t0_strategy/runtime/runtime.hpp"

namespace lumin::t0 {

class IProcessTransport {
public:
    virtual ~IProcessTransport() = default;
    virtual bool poll(Event& event) = 0;
    virtual bool closed() const { return false; }
    virtual bool publish(const lumin::wire::ChildOrderMsg& order) = 0;
    virtual bool publish_cancel(const lumin::wire::ChildCancelMsg&) { return true; }
    virtual bool publish_ack(const lumin::wire::CtrlAck&) { return true; }
    virtual bool publish_reservation(const lumin::wire::ResvRequest&) { return true; }
    // Optional T0 signal/exposure event stream. The default keeps existing
    // embedders source compatible while the shared adapter publishes it.
    virtual bool publish_t0_event(const lumin::wire::T0EventMsg&) { return true; }
};

// 独立 T0 进程宿主。传输层由进程边界适配器接入，核心策略不依赖网关实现。
class T0Process final {
public:
    explicit T0Process(std::unique_ptr<IProcessTransport> transport = nullptr)
        : transport_(std::move(transport)) {}

    T0Runtime& runtime() { return runtime_; }
    const T0Runtime& runtime() const { return runtime_; }

    void request_stop() { stopping_.store(true); }
    bool stopping() const { return stopping_.load(); }

    // 运行一个事件循环迭代；生产入口负责连接 byte_channel、配置和信号处理。
    size_t run_once(int64_t now_ns);
    int run();
    bool configure_wal(std::string path, bool recover, std::string* error = nullptr);
    bool configure_redis(RedisJournal* journal, bool recover, std::string* error = nullptr);
    bool persistence_failed() const { return persistence_failed_; }
    bool resyncing() const { return resyncing_; }
    void set_transport(std::unique_ptr<IProcessTransport> transport) { transport_ = std::move(transport); }
    size_t pending_events() const { return runtime_.pump().size(); }
    size_t pending_orders() const { return runtime_.pending_orders(); }
    size_t published_orders() const { return published_orders_; }

private:
    bool handle_control(const lumin::wire::EntityCtrl& control, int64_t now_ns);
    void queue_cancels(const std::vector<lumin::wire::ChildCancelMsg>& cancels);
    bool flush_cancels();
    bool flush_releases();
    void confirm_release(const lumin::wire::ResvEvent& event);
    bool publish_signal_events(const std::vector<Event>& signals);
    bool publish_exposure_events(int64_t now_ns);
    bool recover_from(const std::function<bool(const std::function<void(uint64_t, const std::string&, int64_t)>&)>& replay,
                      std::string* error);
    bool append_event(const Event& event);
    bool track_resync(const Event& event);
    bool remember_decision(const Event& event);
    void confirm_order(const lumin::wire::ExecutionReport& report);
    bool flush_orders(int64_t now_ns);
    struct CommittedDecision {
        lumin::wire::ChildOrderMsg order{};
        int32_t grid_index{-1};
    };
    T0Runtime runtime_;
    std::unique_ptr<IProcessTransport> transport_;
    std::atomic<bool> stopping_{false};
    size_t published_orders_{0};
    std::unique_ptr<Journal> wal_;
    RedisJournal* redis_journal_{nullptr};
    bool replaying_{false};
    bool persistence_failed_{false};
    bool resyncing_{false};
    uint64_t resync_boot_id_{0};
    uint32_t resync_records_{0};
    std::unordered_map<uint64_t, int64_t> published_deviation_;
    std::unordered_map<uint64_t, CommittedDecision> committed_decisions_;
    std::unordered_map<uint64_t, lumin::wire::ChildOrderMsg> unconfirmed_orders_;
    std::unordered_map<uint64_t, lumin::wire::ChildCancelMsg> pending_cancels_;
    std::unordered_map<uint64_t, lumin::wire::ResvRequest> pending_releases_;
};

}  // namespace lumin::t0
