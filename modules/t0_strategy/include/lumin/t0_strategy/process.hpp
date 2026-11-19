#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "lumin/t0_strategy/runtime.hpp"

namespace lumin::t0 {

class IProcessTransport {
public:
    virtual ~IProcessTransport() = default;
    virtual bool poll(Event& event) = 0;
    virtual bool publish(const lumin::wire::ChildOrderMsg& order) = 0;
    virtual bool publish_cancel(const lumin::wire::ChildCancelMsg&) { return true; }
    virtual bool publish_ack(const lumin::wire::CtrlAck&) { return true; }
    virtual bool publish_reservation(const lumin::wire::ResvRequest&) { return true; }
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
    void set_transport(std::unique_ptr<IProcessTransport> transport) { transport_ = std::move(transport); }
    size_t pending_events() const { return runtime_.pump().size(); }
    size_t published_orders() const { return published_orders_; }

private:
    bool handle_control(const lumin::wire::EntityCtrl& control, int64_t now_ns);
    bool publish_cancels(const std::vector<lumin::wire::ChildCancelMsg>& cancels);
    T0Runtime runtime_;
    std::unique_ptr<IProcessTransport> transport_;
    std::atomic<bool> stopping_{false};
    size_t published_orders_{0};
};

}  // namespace lumin::t0
