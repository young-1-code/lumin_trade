// boot_id 生成(锚《通信数据结构设计》§2.2 心跳):心跳体携带 boot_id =
// 生产进程本次启动时刻的 epoch ns,消费端以「心跳 boot_id 变化」判定
// 生产者重启并触发重订阅 + 恢复序列(§2.5)。
// 为什么用墙钟而不用单调钟:boot_id 要跨进程比较(网关观测引擎、
// query_gateway 观测 trade_gateway),单调钟零点随系统启动漂移、跨进程
// 不可比;这与传输侧时间戳统一 epoch ns(§1.3)是同一口径,故复用
// codec::epoch_ns_now() 而不是各处手写 clock_gettime。

#pragma once

#include <cstdint>

#include "comm/codec/time.h"

namespace lumin::gw {

// 进程本次启动时刻的 epoch ns。约定进程入口调用一次、全程持有同一值
// (作为 FramePublisher 的 boot_id_ 装配参数);相邻两次调用非递减
// (时钟粒度内可相等,对齐 comm test_codec 的 epoch 断言口径)
inline uint64_t generate_boot_id()
{
    return static_cast<uint64_t>(lumin::codec::epoch_ns_now());
}

}  // namespace lumin::gw
