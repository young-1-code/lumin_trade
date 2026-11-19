// 通道 topic 与容量常量(锚《通信数据结构设计》§2.4 通道清单与容量)。
// topic 字符串同时是 byte_channel 共享内存的路径名(§2.5 陈旧清理按名
// unlink),三个进程(引擎/trade_gateway/query_gateway/行情网关)各自
// 硬编码一致 —— 改名 = 全量停启 + 残留 shm 清理,故集中此处单点定义,
// 禁止在任何进程里内联字面量。

#pragma once

#include <cstdint>

namespace lumin::gw {

// --- topic(锚 §2.4):引擎→网关事件 / 网关→引擎回报 / manager 命令 /
// 网关线级投影 / 行情快照 / 行情信号,七条通道与锚表一一对应
inline constexpr const char* kTopicEngEvt = "lumin.eng.evt";
inline constexpr const char* kTopicT0Evt = "lumin.t0.evt";
inline constexpr const char* kTopicGwReports = "lumin.gw.reports";
inline constexpr const char* kTopicTmGatewayCmd = "lumin.tm.gateway.cmd";
inline constexpr const char* kTopicTmStrategyCmd = "lumin.tm.strategy.cmd";
// T0 is a separate strategy process.  Keep its command stream separate from
// the algorithm engine's SPSC stream so two consumers never race on one
// byte_channel subscription.
inline constexpr const char* kTopicTmT0Cmd = "lumin.tm.t0.cmd";
inline constexpr const char* kTopicGwFanout = "lumin.gw.fanout";
inline constexpr const char* kTopicMdSnapshot = "lumin.md.snapshot";
inline constexpr const char* kTopicMdSignal = "lumin.md.signal";

// --- 通道容量(锚 §2.4 示意值,单位 byte,即 create() 的 buffer_size 入参
// 单点来源):快照通道 1<<22 是唯一大于 2MiB 的通道 —— 单标的快照 316B ×
// 订阅集 × 3s + 心跳的估算口径,其余通道 1<<21 / 1<<20(V1 数十标的余量
// >1000 倍,全市场扫描时重估)
inline constexpr int kCapEngEvt = 1 << 21;
inline constexpr int kCapT0Evt = 1 << 21;
inline constexpr int kCapGwReports = 1 << 21;
inline constexpr int kCapTmGatewayCmd = 1 << 20;
inline constexpr int kCapTmStrategyCmd = 1 << 20;
inline constexpr int kCapTmT0Cmd = 1 << 20;
inline constexpr int kCapGwFanout = 1 << 21;
inline constexpr int kCapMdSnapshot = 1 << 22;
inline constexpr int kCapMdSignal = 1 << 20;

// --- 当前线上最大帧体(锚 §3.3 MdL1Snapshot 276B):网关侧接收缓冲/长度
// 校验的上界依据。新增更大消息时必须同步上调并与 comm 侧尺寸冻结测试
// (test_md_msgs)联动 —— 不许单边改
inline constexpr uint16_t kMaxFrameBody = 276;

}  // namespace lumin::gw
