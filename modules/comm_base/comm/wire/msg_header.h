// 统一帧头契约(Spec §2.2):byte_channel 是纯字节流环形缓冲、无报文边界,
// 帧由本头定义 —— 40B MsgHeader + 变长体,所有通道共用一套编解码。
// 小端同机直拷(Spec §1.3):header 进出只走 memcpy,不做 reinterpret_cast,
// 消除对齐歧义(压缩布局的 header 指针不保证 4/8 字节对齐,直转是 UB)。
//
// 错误码口径:可失败函数返回 int(0 成功),帧类失败统一 comm::kErrFrameCheck,
// 版本不兼容单独给 kErrVersionIncompatible —— 消费端首帧校验 magic/version
// 不符即拒绝启动(Spec §2.5/§8),两类失败必须可区分。

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "comm/codec/time.h"
#include "comm/id_registry.h"
#include "comm/wire/pod_check.h"

namespace lumin::wire {

// ---------------------------------------------------------------------------
// 帧格式常量(Spec §2.2):冻结值,漂移即破坏线上兼容,测试逐个断言。
// ---------------------------------------------------------------------------
inline constexpr uint32_t kFrameMagic = 0x4C554D31;  // 'LUM1',低地址字节 '1'
inline constexpr uint16_t kFrameVersion = 1;         // 帧格式版本
inline constexpr uint16_t kFlagCrc32 = 0x0001;       // flags bit0: crc32 有效
inline constexpr size_t kFrameHeaderSize = 40;       // 帧头定长

// 心跳/超时时序(Spec §2.2):生产者 1s 一帧心跳;消费端 3s 无帧判通道异常;
// push 拥塞自旋超 200ms 触发告警(引擎→网关持续拥塞 = 引擎进安全模式)
inline constexpr int64_t kHeartbeatIntervalMs = 1000;
inline constexpr int64_t kHeartbeatSilentAlarmMs = 3000;
inline constexpr int64_t kPushTimeoutMs = 200;

// ---------------------------------------------------------------------------
// MsgHeader(Spec §2.2 逐字):所有 byte_channel 消息共用,pack(1) 压缩布局。
// ---------------------------------------------------------------------------
#pragma pack(push, 1)
struct MsgHeader {      // 所有 byte_channel 消息共用
    uint32_t magic;     // 0x4C554D31 ('LUM1')
    uint16_t version;   // 帧格式版本, 当前 =1
    uint16_t msg_type;  // §2.3 分配表
    uint16_t body_len;  // 体长度(不含本头), ≤ 通道容量-40
    uint16_t flags;     // bit0: crc32 有效
    uint32_t src_id;  // 发送进程实例 ID(盘前分配: 0=网关(trade_gateway) 1=引擎 2=行情网关;
                      // 3=trade-manager; query_gateway 仅消费,不分配)
    uint32_t reserved;  // 0
    uint64_t seq;       // 通道内单调递增(生产者维护); 消费端空洞检测用
    uint64_t ts_ns;     // 发送时刻 epoch ns
    uint32_t crc32;     // body 的 CRC32; 行情通道可填0并清 bit0
};
#pragma pack(pop)
LUMIN_POD_CHECK(MsgHeader, 40);

// 心跳体(Spec §2.2):msg_type=kHeartbeat 时唯一合法 body;boot_id 变化即
// 判定生产者重启,消费端走重订阅+恢复序列 —— 所以 reserved 必须清零传输,
// 未来划出字段时老帧语义不变。
#pragma pack(push, 1)
struct HeartbeatBody {
    uint64_t boot_id;   // 生产进程本次启动时刻 epoch ns
    uint64_t reserved;  // 0
};
#pragma pack(pop)
LUMIN_POD_CHECK(HeartbeatBody, 16);

// ---------------------------------------------------------------------------
// CRC-32/IEEE(Spec §2.2):标准反射多项式 0xEDB88320,与 zlib/python3
// zlib.crc32 位级一致 —— 跨实现对账脚本可直接互验。查表法(256 项)而非
// 逐位算:热路径每帧一算,查表是 8 倍量级差距;表用 constexpr 编译期生成,
// 不占运行期初始化、不留可变全局。
// ---------------------------------------------------------------------------
struct Crc32Table {
    uint32_t v[256];
    constexpr Crc32Table() : v{}
    {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) != 0 ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            v[i] = c;
        }
    }
};
inline constexpr Crc32Table kCrc32Table{};

// data 可为 nullptr 当且仅当 len==0(空体帧合法,len=0 不解引用)
inline uint32_t crc32_ieee(const void* data, size_t len)
{
    const unsigned char* p = static_cast<const unsigned char*>(data);
    uint32_t c = 0xFFFFFFFFu;  // 反射算法初值/末翻转为标准要求,不可省
    for (size_t i = 0; i < len; ++i) {
        c = kCrc32Table.v[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

// ---------------------------------------------------------------------------
// 组帧(Spec §2.2):make_header 只铺固定字段(flags 清零,bit0 由 finalize
// 置位),ts_ns 取 epoch_ns_now —— 线上时间戳唯一来源,禁止单调钟混入。
// ---------------------------------------------------------------------------
inline MsgHeader make_header(comm::MsgType type, uint16_t body_len, uint32_t src_id, uint64_t seq)
{
    MsgHeader hdr{};
    hdr.magic = kFrameMagic;
    hdr.version = kFrameVersion;
    hdr.msg_type = static_cast<uint16_t>(type);
    hdr.body_len = body_len;
    hdr.flags = 0;
    hdr.src_id = src_id;
    hdr.reserved = 0;
    hdr.seq = seq;
    hdr.ts_ns = codec::epoch_ns_now();
    hdr.crc32 = 0;
    return hdr;
}

// 算 body 的 CRC 并置 bit0:发送侧最后一步,保证「flags 与 crc32 同帧同源」,
// 避免先置 bit0 后算 crc 的中间态被误发
inline void finalize_crc32(MsgHeader& hdr, const void* body)
{
    hdr.crc32 = crc32_ieee(body, hdr.body_len);
    hdr.flags |= kFlagCrc32;
}

// 编帧:header+body 连续写入 dst,返回 0 成功,总长经 out_len 出参带回。
// 为什么长度走出参而非返回值:全局口径「可失败函数返回 int(0 成功,非 0 取
// 51xxx)」要求返回值域与错误码不相交 —— 总长(40+body_len)上限 65575 与
// 51xxx 错误码段重叠(body_len=50963 时总长恰为 51003,即 kErrFrameCheck,
// 会被误读为失败);长度改由出参承载后,返回值与 decode_frame 同为纯状态码。
// 容量不足返回 kErrFrameCheck 且不写半截 —— 半截帧留在缓冲里会被下游
// 误当完整帧消费;契约是「要么整帧,要么不动」,此时 *out_len 同样不写
inline int encode_frame(char* dst, size_t dst_cap, const MsgHeader& hdr, const void* body, size_t* out_len)
{
    const size_t total = kFrameHeaderSize + hdr.body_len;
    if (dst_cap < total) {
        return comm::kErrFrameCheck;
    }
    std::memcpy(dst, &hdr, kFrameHeaderSize);
    if (hdr.body_len > 0) {  // body_len=0 时 memcpy(nullptr,0) 是 UB,显式跳过
        std::memcpy(dst + kFrameHeaderSize, body, hdr.body_len);
    }
    *out_len = total;
    return 0;
}

// 解帧:校验顺序 len>=40 → magic → version → body_len<=len-40 → crc(bit0 开
// 才校验)。顺序即优先级:先保证能安全读 header,再做致命度递增的判断 ——
// version 错误最致命(拒绝启动),必须在 body 完整性之前给出独立错误码;
// len/body_len 先于 crc,否则短帧会让 crc 读到界外字节。
inline int decode_frame(const char* src, size_t len, MsgHeader& hdr, const char*& body)
{
    if (len < kFrameHeaderSize) {
        return comm::kErrFrameCheck;
    }
    // 先拷后校验:此时 hdr 里已是未校验的原始 40B —— 返回非 0 后 hdr 各字段
    // 可能是脏数据/攻击载荷,调用方失败后禁止再读 hdr 的任何字段
    std::memcpy(&hdr, src, kFrameHeaderSize);
    if (hdr.magic != kFrameMagic) {
        return comm::kErrFrameCheck;
    }
    if (hdr.version != kFrameVersion) {
        return comm::kErrVersionIncompatible;
    }
    if (hdr.body_len > len - kFrameHeaderSize) {
        return comm::kErrFrameCheck;
    }
    if ((hdr.flags & kFlagCrc32) != 0 && crc32_ieee(src + kFrameHeaderSize, hdr.body_len) != hdr.crc32) {
        return comm::kErrFrameCheck;
    }
    body = src + kFrameHeaderSize;  // 零拷贝:体直接指向源缓冲,消费端只读
    return 0;
}

// seq 空洞数(Spec §2.2):cur-last-1,>0 即丢帧数,=0 连续;cur<=last(旧帧/
// 乱序回放)为负或 -1,不误报为洞。无符号回绕(重启后从 1 重开)天然得 0,
// 与「重启靠 boot_id 判定、seq 不跨重启对账」的语义一致
inline int64_t seq_gap(uint64_t last_seq, uint64_t cur_seq)
{
    return static_cast<int64_t>(cur_seq - last_seq - 1);
}

}  // namespace lumin::wire
