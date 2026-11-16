// gateway 骨架常量回归(锚《通信数据结构设计》§2.4 通道清单与容量 / §2.2 心跳):
// topic 字符串同时是 byte_channel 共享内存路径名(§2.5 陈旧清理按名 unlink),
// 容量是 create() 的 buffer_size 分配依据 —— 两者被三个进程逐字共享,任何改动
// 都意味着全量重启级变更,在此冻结成断言防止无意识漂移。

#include <cassert>
#include <cstdint>
#include <string_view>

#include "gateway/common/boot.h"
#include "gateway/common/topics.h"

int main()
{
    using namespace lumin::gw;

    // --- topic(锚 §2.4):必须用 string_view 比较内容 —— constexpr const char*
    // 直接 == 比较的是指针地址,与另一份字面量恒不相等
    assert(std::string_view(kTopicEngEvt) == "lumin.eng.evt");
    assert(std::string_view(kTopicGwReports) == "lumin.gw.reports");
    assert(std::string_view(kTopicGwFanout) == "lumin.gw.fanout");
    assert(std::string_view(kTopicMdSnapshot) == "lumin.md.snapshot");
    assert(std::string_view(kTopicMdSignal) == "lumin.md.signal");

    // --- 通道容量(锚 §2.4 示意值,byte 数):与锚表逐项对应
    assert(kCapEngEvt == (1 << 21));
    assert(kCapGwReports == (1 << 21));
    assert(kCapGwFanout == (1 << 21));
    assert(kCapMdSnapshot == (1 << 22));
    assert(kCapMdSignal == (1 << 20));

    // --- 最大帧体(锚 §3.3 MdL1Snapshot 276B):网关侧接收缓冲/校验上界,
    // 上调必须与 comm 侧消息尺寸冻结测试联动,不许单边改
    assert(kMaxFrameBody == 276);

    // --- boot_id(锚 §2.2):进程本次启动时刻 epoch ns。非零;相邻两次调用
    // 非递减 —— 时钟粒度内可相等,与 comm test_codec 的 epoch 口径一致
    const uint64_t b1 = generate_boot_id();
    const uint64_t b2 = generate_boot_id();
    assert(b1 > 0);
    assert(b2 >= b1);

    return 0;
}
