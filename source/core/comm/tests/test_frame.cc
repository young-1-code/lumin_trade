// 统一帧头契约回归(Spec §2.2):MsgHeader 40B 编解码往返、CRC32 标准向量、
// decode 校验顺序(magic→version→body_len→crc)、seq 空洞语义、心跳体 16B。
// CRC 用 "123456789"→0xCBF43926 这个 CRC-32/IEEE 公开向量锚定实现正确性,
// 保证与 zlib / python3 zlib.crc32 跨实现一致(对账脚本才能直接互验)。

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "comm/codec/time.h"
#include "comm/id_registry.h"
#include "comm/wire/msg_header.h"

namespace {

using lumin::comm::kErrFrameCheck;
using lumin::comm::kErrVersionIncompatible;
using lumin::comm::kSrcEngine;
using lumin::wire::decode_frame;
using lumin::wire::encode_frame;
using lumin::wire::finalize_crc32;
using lumin::wire::make_header;
using lumin::wire::MsgHeader;
using lumin::wire::seq_gap;

// 96B 模拟体(brief Step 1 指定长度):字节值 = 下标*7,往返后逐字节可比
void fill_body(char* p, uint16_t len)
{
    for (uint16_t i = 0; i < len; ++i)
        p[i] = static_cast<char>(i * 7u & 0xFFu);
}

void run_tests()
{
    // --- CRC32/IEEE 标准向量:与 zlib.crc32(b"123456789")==0xCBF43926 一致
    assert(lumin::wire::crc32_ieee("123456789", 9) == 0xCBF43926u);
    // 空串向量同样有公开值(zlib.crc32(b"")==0),防 len=0 边界漂移
    assert(lumin::wire::crc32_ieee("", 0) == 0x00000000u);

    // --- 常量冻结(Spec §2.2):漂移即编译期/断言期暴露
    static_assert(lumin::wire::kFrameMagic == 0x4C554D31u);
    static_assert(lumin::wire::kFrameVersion == 1);
    static_assert(lumin::wire::kFlagCrc32 == 0x0001u);
    static_assert(lumin::wire::kFrameHeaderSize == 40);
    static_assert(lumin::wire::kHeartbeatIntervalMs == 1000);
    static_assert(lumin::wire::kHeartbeatSilentAlarmMs == 3000);
    static_assert(lumin::wire::kPushTimeoutMs == 200);
    static_assert(sizeof(MsgHeader) == 40);
    static_assert(sizeof(lumin::wire::HeartbeatBody) == 16);

    // --- 往返:make_header + finalize_crc32 + encode -> decode 字段全等
    constexpr uint16_t kBodyLen = 96;
    char body[kBodyLen];
    fill_body(body, kBodyLen);

    MsgHeader hdr = make_header(lumin::comm::MsgType::kChildOrder, kBodyLen, kSrcEngine, 1);
    assert(hdr.magic == lumin::wire::kFrameMagic);
    assert(hdr.version == lumin::wire::kFrameVersion);
    assert(hdr.msg_type == static_cast<uint16_t>(lumin::comm::MsgType::kChildOrder));
    assert(hdr.body_len == kBodyLen);
    assert(hdr.flags == 0);  // 未 finalize 前 crc 无效,bit0 不预置
    assert(hdr.src_id == kSrcEngine);
    assert(hdr.reserved == 0);
    assert(hdr.seq == 1);
    assert(hdr.ts_ns > 0);  // epoch ns 唯一来源,墙钟必然为正
    const int64_t before = lumin::codec::epoch_ns_now();
    assert(hdr.ts_ns <= static_cast<uint64_t>(before));  // 发送时刻不晚于本行取的当前时刻

    finalize_crc32(hdr, body);
    assert((hdr.flags & lumin::wire::kFlagCrc32) != 0);  // finalize 后 bit0 必置
    assert(hdr.crc32 == lumin::wire::crc32_ieee(body, kBodyLen));

    char buf[lumin::wire::kFrameHeaderSize + kBodyLen];
    size_t n = 0;  // 成功路径由出参带回总长,返回值纯状态码(值域与 51xxx 不相交)
    assert(encode_frame(buf, sizeof(buf), hdr, body, &n) == 0);
    assert(n == lumin::wire::kFrameHeaderSize + kBodyLen);

    MsgHeader out{};
    const char* body_ptr = nullptr;
    assert(decode_frame(buf, n, out, body_ptr) == 0);
    assert(out.magic == hdr.magic);
    assert(out.version == hdr.version);
    assert(out.msg_type == hdr.msg_type);
    assert(out.body_len == hdr.body_len);
    assert(out.flags == hdr.flags);
    assert(out.src_id == hdr.src_id);
    assert(out.reserved == hdr.reserved);
    assert(out.seq == hdr.seq);
    assert(out.ts_ns == hdr.ts_ns);
    assert(out.crc32 == hdr.crc32);
    assert(body_ptr == buf + lumin::wire::kFrameHeaderSize);
    assert(std::memcmp(body_ptr, body, kBodyLen) == 0);

    // --- 坏帧:定点破坏合法帧,断言 decode 各校验分支
    MsgHeader bad{};

    // 长度不足 40:连 header 都读不齐,禁止触碰缓冲区
    assert(decode_frame(buf, lumin::wire::kFrameHeaderSize - 1, bad, body_ptr) == kErrFrameCheck);

    // magic 破坏 -> kErrFrameCheck
    char broken[lumin::wire::kFrameHeaderSize + kBodyLen];
    std::memcpy(broken, buf, sizeof(broken));
    broken[0] = static_cast<char>(broken[0] ^ 0xFF);
    assert(decode_frame(broken, sizeof(broken), bad, body_ptr) == kErrFrameCheck);

    // version=2 -> kErrVersionIncompatible(与帧校验失败区分,首帧即拒启动)
    std::memcpy(broken, buf, sizeof(broken));
    broken[4] = 2;  // uint16_t version 小端低字节
    broken[5] = 0;
    assert(decode_frame(broken, sizeof(broken), bad, body_ptr) == kErrVersionIncompatible);

    // body_len 超过 len-40 -> kErrFrameCheck(截断帧,体读越界前拦截)
    std::memcpy(broken, buf, sizeof(broken));
    assert(decode_frame(broken, lumin::wire::kFrameHeaderSize + 16, bad, body_ptr) == kErrFrameCheck);

    // 体改 1 字节且 bit0=1 -> crc 校验失败
    std::memcpy(broken, buf, sizeof(broken));
    broken[lumin::wire::kFrameHeaderSize] = static_cast<char>(broken[lumin::wire::kFrameHeaderSize] ^ 0x01);
    assert(decode_frame(broken, sizeof(broken), bad, body_ptr) == kErrFrameCheck);

    // 同损坏但 bit0=0 -> 声明无 crc,解码通过(行情通道省 crc 的合法形态)
    std::memcpy(broken, buf, sizeof(broken));
    broken[lumin::wire::kFrameHeaderSize] = static_cast<char>(broken[lumin::wire::kFrameHeaderSize] ^ 0x01);
    const uint16_t flags_off = 10;  // flags 偏移:magic(4)+version(2)+msg_type(2)+body_len(2)
    broken[flags_off] = static_cast<char>(broken[flags_off] & ~lumin::wire::kFlagCrc32);
    assert(decode_frame(broken, sizeof(broken), bad, body_ptr) == 0);

    // --- encode 容量不足:kErrFrameCheck,禁止写半截(dst 保持哨兵),
    // 且 *out_len 也不写(保持哨兵值)—— 失败路径零副作用
    char small[lumin::wire::kFrameHeaderSize + kBodyLen];
    std::memset(small, 0xAA, sizeof(small));
    MsgHeader h2 = make_header(lumin::comm::MsgType::kChildOrder, kBodyLen, kSrcEngine, 2);
    size_t small_len = 0xC0FFEEu;  // 哨兵:断言失败路径连出参都不动
    assert(encode_frame(small, lumin::wire::kFrameHeaderSize + kBodyLen - 1, h2, body, &small_len) == kErrFrameCheck);
    assert(small_len == 0xC0FFEEu);
    for (size_t i = 0; i < sizeof(small); ++i)
        assert(small[i] == '\xAA');

    // --- seq 空洞语义:cur-last-1,>0 即洞,=0 连续(Spec §2.2)
    assert(seq_gap(1, 2) == 0);
    assert(seq_gap(1, 5) == 3);
    assert(seq_gap(5, 1) < 0);  // 旧帧/乱序:负值不误报为洞

    // --- 心跳:HeartbeatBody 16B,编码后 body_len 冻结为 16(Spec §2.2)
    lumin::wire::HeartbeatBody hb{};
    hb.boot_id = lumin::codec::epoch_ns_now();
    hb.reserved = 0;
    MsgHeader hb_hdr = make_header(lumin::comm::MsgType::kHeartbeat, static_cast<uint16_t>(sizeof(hb)), kSrcEngine, 3);
    finalize_crc32(hb_hdr, &hb);
    char hb_buf[lumin::wire::kFrameHeaderSize + sizeof(hb)];
    size_t hb_n = 0;
    assert(encode_frame(hb_buf, sizeof(hb_buf), hb_hdr, &hb, &hb_n) == 0);
    assert(hb_n == lumin::wire::kFrameHeaderSize + sizeof(hb));
    MsgHeader hb_out{};
    const char* hb_body = nullptr;
    assert(decode_frame(hb_buf, hb_n, hb_out, hb_body) == 0);
    assert(hb_out.body_len == 16);  // 契约冻结:心跳体恰 16B,漂移即坏
    assert(hb_out.msg_type == static_cast<uint16_t>(lumin::comm::MsgType::kHeartbeat));
    lumin::wire::HeartbeatBody hb_back{};
    std::memcpy(&hb_back, hb_body, sizeof(hb_back));
    assert(hb_back.boot_id == hb.boot_id);
    assert(hb_back.reserved == 0);

    std::printf("test_frame: all assertions passed\n");
}

}  // namespace

int main()
{
    run_tests();
    return 0;
}
