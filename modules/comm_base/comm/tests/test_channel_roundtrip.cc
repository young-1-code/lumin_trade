// byte_channel 进程内往返集成(Spec §2.2 / §9 测试要点 1):「帧协议建在
// byte_channel 之上」的可执行证明。encode_frame 产出的连续字节串经
// SpscPublisher.try_push 写入,消费端按「定长 40B 帧头 → 头内 body_len
// 定长体」两段 try_pop 取回 —— byte_channel 是无边界字节流,消费端正是
// 靠帧头的 body_len 重建报文边界,这是本测试要钉死的传输/契约衔接点。
//
// 三帧覆盖三类线上形态:心跳(16B,引擎)、子单指令(96B,引擎,全字段
// 赋值)、L1 快照(276B,行情网关,最大单帧);seq 同通道 1/2/3 单调,
// 取回侧用 seq_gap 断言无空洞,体逐字节 memcmp 全等。

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "comm/codec/symbol.h"
#include "comm/codec/time.h"
#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/md_msgs.h"
#include "comm/wire/msg_header.h"

// byte_channel 是只读依赖(独立仓库,严禁修改),其历史代码(channel.hpp
// 的 Pulisher/Subscriber)带 -Wsign-compare 告警;严格零告警只约束本模块,
// 因此把静默范围圈定在 include 处,pop 后立即恢复 —— 依赖头之外的自有
// 代码仍受 -Wall -Wextra -Wpedantic 全量约束。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

namespace {

using lumin::comm::kSrcEngine;
using lumin::comm::kSrcMdGateway;
using lumin::comm::MsgType;
using lumin::wire::decode_frame;
using lumin::wire::encode_frame;
using lumin::wire::finalize_crc32;
using lumin::wire::make_header;
using lumin::wire::MsgHeader;
using lumin::wire::seq_gap;

// 通道容量 64KB(SpscPublisher.create 要求 2 的幂):三帧总长 56+136+316
// = 408B,连发不必中途取回;最大单帧 316B 远低于「单帧 ≤ 容量」约束
// (Spec §2.2 上限口径 4096B),帧永远不因容量被拆断。
constexpr int kChannelCapacity = 1 << 16;

// 组帧并整帧推入通道,返回帧总长供调用方对账。可失败路径全部 assert:
// 与模块内其余契约回归测试一致,不写容错分支。
template <typename Body>
size_t push_frame(SpscPublisher& pub, MsgType type, uint32_t src_id, uint64_t seq, const Body& body)
{
    MsgHeader hdr = make_header(type, static_cast<uint16_t>(sizeof(Body)), src_id, seq);
    finalize_crc32(hdr, &body);
    char buf[lumin::wire::kFrameHeaderSize + sizeof(Body)];
    size_t frame_len = 0;
    assert(encode_frame(buf, sizeof(buf), hdr, &body, &frame_len) == 0);
    assert(frame_len == lumin::wire::kFrameHeaderSize + sizeof(Body));
    assert(pub.try_push(buf, static_cast<int>(frame_len)) == channel_status::kOk);
    return frame_len;
}

// 取回并校验一帧。两段式取回:先弹定长 40B 帧头拿 body_len(无边界字节流
// 上帧界的唯一信息源),再按它弹体拼回连续缓冲;decode_frame 在拼装结果上
// 做 magic/version/crc 全量校验,通过后 msg_type/src_id/seq 逐一比对,体
// 与原结构 memcmp 全等。last_seq 进出:先断言 seq_gap 连续无空洞再推进。
template <typename Body>
void pop_verify_frame(SpscSubscriber& sub, MsgType expect_type, uint32_t expect_src, uint64_t expect_seq,
                      uint64_t& last_seq, const Body& expect_body)
{
    char recv[lumin::wire::kFrameHeaderSize + sizeof(Body)];
    assert(sub.try_pop(recv, static_cast<int>(lumin::wire::kFrameHeaderSize)) == channel_status::kOk);
    // 先拷后读:与 decode_frame 同一纪律,不对 ring 缓冲里的字节做对齐假设
    MsgHeader peek{};
    std::memcpy(&peek, recv, lumin::wire::kFrameHeaderSize);
    // 体长契约:发送侧结构尺寸已冻结,取回侧 body_len 必须一字不差
    assert(peek.body_len == sizeof(Body));

    assert(sub.try_pop(recv + lumin::wire::kFrameHeaderSize, static_cast<int>(peek.body_len)) == channel_status::kOk);

    MsgHeader out{};
    const char* body_ptr = nullptr;
    assert(decode_frame(recv, lumin::wire::kFrameHeaderSize + peek.body_len, out, body_ptr) == 0);
    assert(out.msg_type == static_cast<uint16_t>(expect_type));
    assert(out.src_id == expect_src);
    assert(out.seq == expect_seq);
    assert(seq_gap(last_seq, out.seq) == 0);  // 通道内连续,无丢帧空洞
    assert(std::memcmp(body_ptr, &expect_body, sizeof(Body)) == 0);
    last_seq = out.seq;
}

lumin::wire::HeartbeatBody make_heartbeat()
{
    lumin::wire::HeartbeatBody hb{};
    hb.boot_id = static_cast<uint64_t>(lumin::codec::epoch_ns_now());
    hb.reserved = 0;
    return hb;
}

lumin::wire::ChildOrderMsg make_child_order()
{
    // value-init 全零:reserved[3]/position_flag 未显式赋值也保证清零上线
    lumin::wire::ChildOrderMsg co{};
    co.parent_id = lumin::comm::make_parent_id(1001, 20400, 7);
    co.intent_id = lumin::comm::make_cl_ord_id(1001, 20400, 9);
    co.client_order_id = lumin::comm::make_client_order_id(20400, 42);
    co.acct_id = 1001;
    co.prod_id = 2;
    assert(lumin::codec::symbol_set(co.symbol, "600519"));
    co.biz = static_cast<uint8_t>(lumin::wire::Biz::kSpot);
    co.side = static_cast<uint8_t>(lumin::wire::Side::kBuy);
    co.type = static_cast<uint8_t>(lumin::wire::OrdType::kLimit);
    co.source = static_cast<uint8_t>(lumin::wire::IntentSource::kGrid);
    co.price = 123400;  // 12.3400 元,万分之一定点
    co.qty = 100;
    // signal_id 取非全零模式:全零体 memcmp 分不出「搬运成功」与「碰巧清零」
    for (int i = 0; i < 16; ++i)
        co.signal_id[i] = static_cast<uint8_t>(0xA0u + i);
    co.signal_ts_ns = lumin::codec::epoch_ns_now();
    co.position_flag = 0;  // V1 引擎子单仅现货
    return co;
}

lumin::wire::MdL1Snapshot make_l1_snapshot()
{
    lumin::wire::MdL1Snapshot md{};
    assert(lumin::codec::symbol_set(md.symbol, "600519"));
    md.md_seq = 1;
    md.ts_ns = lumin::codec::epoch_ns_now();
    md.recv_ts_ns = lumin::codec::epoch_ns_now();
    md.last = 123400;
    md.open = 123000;
    md.high = 124000;
    md.low = 122000;
    md.pre_close = 123000;
    md.upper_limit = 135300;
    md.lower_limit = 110700;
    md.total_volume = 8800000;
    md.total_amount = 1083120000;
    md.bids[0] = lumin::wire::PriceLevel{123400, 100};  // 一档买 {123400, 100}
    md.asks[0] = lumin::wire::PriceLevel{123500, 200};
    // 二~五档保持全零:memcmp 才能证明「未显式赋值字段原样到达」
    md.status_flags = static_cast<uint16_t>(lumin::wire::MdSnapshotFlags::kAuction);
    md.reserved = 0;
    return md;
}

}  // namespace

int main()
{
    SpscPublisher pub;
    assert(pub.create(kChannelCapacity, "lumin_comm_roundtrip", MemoryType::Thread) == channel_status::kOk);
    SpscSubscriber sub;
    // 订阅必须先于首帧 push:SPSC 消费端 attach 时对齐当前写位置,先发后订
    // 会跳过已写字节(丢帧);SPSC 不追踪订阅者存活,单消费者由调用方保证
    assert(sub.subscribe(pub.shared_memory()) == channel_status::kOk);

    const lumin::wire::HeartbeatBody hb = make_heartbeat();
    const lumin::wire::ChildOrderMsg co = make_child_order();
    const lumin::wire::MdL1Snapshot md = make_l1_snapshot();

    // 连发 3 帧(同通道 seq 单调 1/2/3),帧长逐帧对账钉死「头+体」拼装
    assert(push_frame(pub, MsgType::kHeartbeat, kSrcEngine, 1, hb) == lumin::wire::kFrameHeaderSize + 16);
    assert(push_frame(pub, MsgType::kChildOrder, kSrcEngine, 2, co) == lumin::wire::kFrameHeaderSize + 96);
    assert(push_frame(pub, MsgType::kMdL1Snapshot, kSrcMdGateway, 3, md) == lumin::wire::kFrameHeaderSize + 276);

    // 逐帧取回:两段式重建帧界,decode 后体 memcmp 全等、seq 连续无空洞
    uint64_t last_seq = 0;
    pop_verify_frame(sub, MsgType::kHeartbeat, kSrcEngine, 1, last_seq, hb);
    pop_verify_frame(sub, MsgType::kChildOrder, kSrcEngine, 2, last_seq, co);
    pop_verify_frame(sub, MsgType::kMdL1Snapshot, kSrcMdGateway, 3, last_seq, md);
    assert(last_seq == 3);

    std::printf("test_channel_roundtrip: all assertions passed\n");
    return 0;
}
