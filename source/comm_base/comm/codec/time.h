// 传输时间戳的唯一样例来源(Spec §1.3):线上时间戳一律 epoch 纳秒。
// 为什么单独成头而不是各处手写 clock_gettime:防止有人误用
// get_ns_monotonic 等单调钟填线上字段 —— 单调钟与墙钟不可比,跨进程
// 对账(信号归因/回报审计)会全面错位;单一函数让误用在评审里一眼可见。
// CLOCK_REALTIME 按 POSIX 定义对合法 clockid 不失败,不做错误分支。

#pragma once

#include <cstdint>
#include <ctime>

namespace lumin::codec {

// 当前墙钟的 epoch 纳秒。单调性依赖 NTP 正常运行;两次紧邻调用在
// ns 精度下必然推进(test_codec 断言)。
inline int64_t epoch_ns_now()
{
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + static_cast<int64_t>(ts.tv_nsec);
}

}  // namespace lumin::codec
