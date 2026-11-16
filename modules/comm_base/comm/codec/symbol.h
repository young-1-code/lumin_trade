// 标的代码编解码(Spec §1.3):char[16] 定长槽,ASCII 裸代码(无交易所
// 后缀),右补 NUL。值域:长 1..15,每字节 [0x21,0x7E] —— 可打印
// ASCII 且非空格(0x20);越域字节在线级 memcpy 场景是不可审计的脏数据,
// 必须在写入端整体拒绝,而不是带着半截数据上线。
// 非法输入返回 false 且 dst 一字不动(不写半截),调用方保留原值即可
// 安全重试/审计。

#pragma once

#include <cstddef>
#include <cstring>
#include <string_view>

namespace lumin::codec {

// wire 结构中 symbol 槽冻结为 16 字节(char[16]),代码体最长 15:
// 末尾至少留 1 个 NUL,保证 C 字符串语义
inline constexpr std::size_t kSymbolSlotSize = 16;
inline constexpr std::size_t kSymbolMaxCodeLen = 15;

// 校验并写入:s 合法时 memset 清零后拷贝(保证右补 NUL),返回 true;
// 空/超 15 字符/含 [0x21,0x7E] 之外字节则 dst 不动返回 false。
inline bool symbol_set(char (&dst)[16], std::string_view s)
{
    if (s.empty() || s.size() > kSymbolMaxCodeLen) {
        return false;
    }
    for (char c : s) {
        // char 符号位不定,先转 unsigned char 再比较,避免负值绕过上限检查
        const unsigned char b = static_cast<unsigned char>(c);
        if (b < 0x21 || b > 0x7E) {
            return false;
        }
    }
    // 先清零再拷贝:尾随字节全 NUL,symbol_view 与 C 字符串双语义成立
    std::memset(dst, 0, kSymbolSlotSize);
    std::memcpy(dst, s.data(), s.size());
    return true;
}

// 读回:至首个 NUL 为止。槽内容保证经 symbol_set 写入(全 NUL 右补),
// 但防御性地在 16 字节内截断,不依赖哨兵存在。
inline std::string_view symbol_view(const char (&src)[16])
{
    std::size_t len = 0;
    while (len < kSymbolSlotSize && src[len] != '\0') {
        ++len;
    }
    return std::string_view(src, len);
}

}  // namespace lumin::codec
