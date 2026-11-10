#pragma once

#include <atomic>
#include <cstdint>

#include "lumin/t0_strategy/runtime.hpp"

namespace lumin::t0 {

// 独立 T0 进程宿主。传输层由进程边界适配器接入，核心策略不依赖网关实现。
class T0Process final {
public:
    T0Process() = default;

    T0Runtime& runtime() { return runtime_; }
    const T0Runtime& runtime() const { return runtime_; }

    void request_stop() { stopping_.store(true); }
    bool stopping() const { return stopping_.load(); }

    // 运行一个事件循环迭代；生产入口负责连接 byte_channel、配置和信号处理。
    size_t run_once(int64_t now_ns);
    int run();

private:
    T0Runtime runtime_;
    std::atomic<bool> stopping_{false};
};

}  // namespace lumin::t0
