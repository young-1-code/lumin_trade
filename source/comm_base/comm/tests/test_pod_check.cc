// LUMIN_POD_CHECK 的正向用例:pack(1) 后 12 字节的样例结构必须通过三条断言。
// 反向用例(违约结构编译失败)无法出现在测试二进制里,由后续消息冻结测试覆盖。

#include <cassert>
#include <cstdint>

#include "comm/wire/pod_check.h"

// 4+8 不 pack 会补齐到 16;pack(1) 后 12,验证宏对尺寸敏感
#pragma pack(push, 1)
struct Sample {
    uint32_t a;
    uint64_t b;
};
#pragma pack(pop)

LUMIN_POD_CHECK(Sample, 12);

int main()
{
    // 宏内已有编译期 static_assert,这里再留一条运行期断言兜底
    assert(sizeof(Sample) == 12);
    return 0;
}
