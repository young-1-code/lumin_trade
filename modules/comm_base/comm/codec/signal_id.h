// signal_id 定长编码(Spec §4.3 跨语言契约):线上统一 16 字节二进制,
// Python 侧 sha256 hex 截断 32 字符;hex<->bytes 转换在 C++/Python
// 两侧位级一致(对拍),大小写输入均可、输出统一小写。
// 非法输入(长度 != 32 / 含非 hex 字符)整体拒绝返回 false,out 一字
// 不动 —— 网关若带着半解析的 ID 上线,审计链就断了。

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace lumin::codec {

// 32 个 hex 字符 = 16 字节熵,值域截断至 128bit(§4.3 碰撞论证)
inline constexpr std::size_t kSignalIdHexLen = 32;
inline constexpr std::size_t kSignalIdBytes = 16;

namespace detail {

// 256 项查表:'0'-'9'/'a'-'f'/'A'-'F' -> 值,其余 -1。
// 为什么查表不用 if 链:解码是每帧热路径,单次访存替代多次比较分支;
// constexpr 生成,编译期定表零运行时构造。
struct HexValTable {
    int8_t val[256];
};

constexpr HexValTable make_hex_val_table()
{
    HexValTable t{};
    for (int i = 0; i < 256; ++i) {
        t.val[i] = -1;
    }
    for (int i = 0; i < 10; ++i) {
        t.val['0' + i] = static_cast<int8_t>(i);
    }
    for (int i = 0; i < 6; ++i) {
        t.val['a' + i] = static_cast<int8_t>(10 + i);
        t.val['A' + i] = static_cast<int8_t>(10 + i);
    }
    return t;
}

inline constexpr HexValTable kHexVal = make_hex_val_table();

}  // namespace detail

// 32 字符 hex -> 16 字节。非法时 out 不动返回 false;成功返回 true。
inline bool signal_id_from_hex(std::string_view hex32, uint8_t (&out)[16])
{
    if (hex32.size() != kSignalIdHexLen) {
        return false;
    }
    // 先全部解入局部缓冲,确认整串合法后才写 out —— 保证失败时 out 不动
    uint8_t buf[kSignalIdBytes];
    for (std::size_t i = 0; i < kSignalIdBytes; ++i) {
        const int8_t hi = detail::kHexVal.val[static_cast<unsigned char>(hex32[2 * i])];
        const int8_t lo = detail::kHexVal.val[static_cast<unsigned char>(hex32[2 * i + 1])];
        if (hi < 0 || lo < 0) {
            return false;
        }
        buf[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    for (std::size_t i = 0; i < kSignalIdBytes; ++i) {
        out[i] = buf[i];
    }
    return true;
}

// 16 字节 -> 32 字符小写 hex + NUL 结尾(out[33] 末字节即 NUL 槽)
inline void signal_id_to_hex(const uint8_t (&id)[16], char (&out)[33])
{
    static constexpr char kHexDigits[] = "0123456789abcdef";
    for (std::size_t i = 0; i < kSignalIdBytes; ++i) {
        out[2 * i] = kHexDigits[(id[i] >> 4) & 0x0F];
        out[2 * i + 1] = kHexDigits[id[i] & 0x0F];
    }
    out[kSignalIdHexLen] = '\0';
}

}  // namespace lumin::codec
