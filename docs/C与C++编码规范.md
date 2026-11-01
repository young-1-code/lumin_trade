# C/C++ 编码规范

| 版本 | 日期 | 说明 |
| ---- | ---- | ---- |
| v1.0 | 2026-11-01 | 首版,基于仓库现有代码现状、以 Google C++ Style 为骨架裁剪 |

**适用范围**:仓库内全部 C/C++ 代码(当前为 C++17 + POSIX 系统编程;暂无纯 C 代码,出现时遵循 §9 并按需增补)。

**语言基线**:C++17(`-std=c++17`)。

**总则**:

1. **自动化优先** —— 一切可由工具裁决的格式问题交给仓库根目录的 `.clang-format`;本文与该配置冲突时,以配置为准。
2. **一致性优先于个人偏好** —— 与所在模块保持一致;本文未覆盖的事项,参照 Google C++ Style Guide 与 C++ Core Guidelines。
3. **规范向前看** —— 存量代码不要求立刻改,改到哪、统一到哪(见 §10)。

## 1. 文件与组织

- 文件名全小写 snake_case:`udp_event_loop.cpp`;禁止空格、中文、大写字母。
- 头文件保护一律用 `#pragma once`。
- 头文件扩展名**不强制**:`.h` / `.hpp` 均可,但同一目录(模块)内保持一致。
- 头文件必须自包含(include what you use):单独包含它即可通过编译。
- `.h/.hpp` 与同名 `.cpp` 成对;仅实现文件需要的依赖 include 在 `.cpp`(参照 `udp_pub.cpp` 把 `<thread>`、`<sys/epoll.h>` 留在实现里,不出现在 `udp_pub.h`)。
- include 顺序:块间空行分隔,块内按字母序:

  1. 本文件对应的头(仅 `.cpp` 的第一条);
  2. C/POSIX 系统头 + C++ 标准库头(可合并为一块);
  3. 项目内其他头。

  ```cpp
  // udp_pub.cpp(摘录)
  #include "udp_pub.h"

  #include <atomic>
  #include <chrono>
  #include <sys/epoll.h>
  #include <thread>
  #include <vector>

  #include "engine/system/udp_socket.h"
  #include "proto.h"
  ```

- 模块私有常量/类型/函数放 `.cpp` 的匿名命名空间(参照 `udp_pub.cpp` 的 `kRetentionBytes`)。
- 命名空间用短的模块缩写嵌套(`btch::udp`);业务代码中禁止 `using namespace`,`.cpp` 内允许对个别名字 `using`。

## 2. 命名

| 对象 | 规则 | 示例 |
| ---- | ---- | ---- |
| 类型(类/结构体/枚举/类型别名) | 大驼峰 | `UdpPublisher`、`UdpPubConfig` |
| 函数(成员/自由函数) | snake_case | `try_push`、`get_ns_monotonic` |
| 变量、参数 | snake_case | `data_port`、`consumed` |
| 类数据成员 | snake_case + 尾下划线 | `impl_`、`lock_buffer_` |
| 常量、枚举值 | `k` 前缀 + 大驼峰 | `kMaxPayload`、`kMulticast` |
| 命名空间 | 全小写,可用模块缩写 | `btch::udp`、`channel_status` |
| 宏(尽量避免使用) | 全大写下划线 | `PACKED_HEADER` |

- **成员尾下划线是唯一接受的成员标记法**。现有代码里两种写法并存(`impl_` 与裸写的 `config`),自本文起统一定死为尾下划线;触碰旧代码时顺手补上。
- 名字面向可读性,少用无元音缩写;模块内已是既成事实的缩写可用(`btch`、`spsc`、`nak`)。
- 布尔命名加 `is_` / `has_` / `enable_` 前缀:`enable_crc32`、`active`。

## 3. 格式

细则由 `.clang-format` 自动裁决,这里只列写代码时需要知道的:

- 4 空格缩进,禁用 Tab;行宽 120。
- 大括号:**函数定义**的大括号另起一行;类、结构体、枚举、控制流、lambda 的大括号随行尾。

  ```cpp
  int UdpPublisher::create(const UdpPubConfig& config)  // 函数定义:另起一行
  {
      ...
  }

  void Run()
  {
      if (config.enable_crc32) {  // 控制流:随行尾
          ...
      }
  }
  ```

- 守卫语句允许"单行无大括号"写法——仅限**条件 + 单条 `return` / `continue` / `break`**,且不得带 `else`:

  ```cpp
  if (data == nullptr || length <= 0) return channel_status::kInvalidArgument;
  ```

- **一行一条语句**:禁止 `if (...) { data_socket.close(); ... }` 式的挤压行,存量中的此类行 reformat 后会被自动展开。
- 指针 `*`、引用 `&` 靠类型侧:`const char* data`、`UdpPublisher&`。

## 4. 注释

- 注释使用中文;写**为什么**,不复述代码在做什么。

  ```cpp
  // stream_epoch 属于整个 Pub 流,而不是单个 Sub。单个订阅者重连时
  // 只恢复自己的消费位置,不能让其他活跃订阅者看到新的 epoch。
  ```

- 一律 `//`,不用 `/* */`;文件头不加版权/许可块(维持现状)。
- 待办事项:`// TODO(名字): 说明`,必须带负责人。
- 公开 API 的头文件注释必须写清:用途、参数约束、返回码含义、**线程安全性**(哪个线程可以调用)。低延时组件须注明能否在热路径调用。

## 5. 类型与语言用法

- 常量:头文件内用 `inline constexpr`,函数内用 `constexpr`;**禁止用 `#define` 定义常量**。
- 枚举一律 `enum class`,禁止裸 `enum`。
- 类型别名用 `using`,不用 `typedef`。
- 单参数构造函数加 `explicit`;禁止拷贝用 `= delete`(参照 `UdpPublisher` 的写法)。
- 纯数据聚合用 `struct`(`UdpPubConfig`);带不变量或行为的用 `class` 并私有化数据。
- 整数用固定宽度类型(`uint32_t` / `int64_t`);尺寸与下标用 `size_t`;**跨模块边界、进入线上协议的字段必须固定宽度**。
- 类型转换一律显式:算术转换用 `static_cast`;禁止 C 风格 `(int)x`;`reinterpret_cast` 仅用于字节缓冲的视角转换。
- 较长的数字字面量用 `'` 分隔:`8u * 1024u * 1024u`、`1000'000'000ULL`。

## 6. 资源与所有权

- RAII:资源在构造时获取、析构时释放;无法在构造获取的,提供成对 `create/close`,并在析构中兜底(参照 `~UdpPublisher()` 调用 `close()`)。
- 所有权用 `std::unique_ptr` / `std::shared_ptr` 表达,构造优先 `std::make_unique`;禁止把裸 `new` 的结果存入成员(桥接 C 库时除外,须注释所有权归属)。
- 跨模块接口只传不拥有的指针/引用;共享内存区域用专门的 wrapper 管理(`mem_region.hpp` 模式)。
- 跨模块公开头文件用 Pimpl 隐藏实现(前置声明 `struct Impl`);模块内部头文件可自由暴露。

## 7. 错误处理

- **全库不使用异常**。可失败操作返回 `int`:0 成功、负数失败,取值集中于 `channel_status::` 常量(`channel_comm.h`);新模块错误码集中加入该文件,不得散落 `#define` 或魔法数。
- **构造函数不得失败**:可失败的初始化拆成 `create()` / `init()`,构造函数只做不会失败的成员初始化(参照 `UdpPublisher`:`UdpPublisher()` + `create(config)`)。
- 参数校验放在函数最前,逐条守卫立即返回。
- 非阻塞接口用 `kWouldBlock` 表达"暂时不可做",让调用方决定重试节奏,不得在内部隐式等待。

## 8. 并发与低延时(交易路径专项)

热路径指行情接收、策略计算、报单发送的关键链路。规则:

- 热路径**禁止**:堆分配、系统调用、锁、日志、动态加载;缓冲区在上层或启动期备好(参照 `Run()` 预备 `buffer` 后批量 `try_pop`)。
- 跨共享内存的原子量只用 `channel_atomic::`(`__atomic` builtin + `static_assert(__atomic_always_lock_free)` 双保险);**不得**把 `std::atomic` 对象放进共享内存——其对象布局无保证。
- 内存序必须显式书写,并注释与谁配对、保证什么:

  ```cpp
  stop.store(true);   // release:与 Run() 侧的 acquire 配对,保证退出前的写入对其可见
  ```

- 单写单读队列用 `SpscChannel`;一对多/多对一在模块内显式建模,不得隐式共享。
- 热数据结构注意 false sharing,关键计数器/状态字必要时 `alignas(64)`。
- 能在编译期算的用 `constexpr` 上移(参照 `topic_id`)。
- 测时长用 `steady_clock` / `get_ns_monotonic()`,禁止用墙钟时间。

## 9. POSIX / C 互操作

- C++ 文件用 `<cstdint>` 而非 `<stdint.h>`;仅当头文件需要同时被 C 编译时才用 `<stdint.h>`(`channel_comm.h` 属于此类,可放宽)。
- POSIX API 返回值必须检查(`epoll` / `sendto` / `recvfrom` 的 -1 与 errno);系统错误统一翻译成 `channel_status::kSystemError`,不得吞掉。
- 网络结构体用 `{}` 聚合初始化(`sockaddr_in peer{}`);字节序转换显式 `htons` / `ntohs`,不得依赖主机字节序。
- 线上(wire)协议字段固定宽度,编解码走显式的 encode/decode 函数(`proto.h` 模式);**禁止直接 `memcpy` 整个 C++ 对象上线**。
- fd/socket 等系统资源由 RAII wrapper 持有(`UdpSocket` 模式),禁止裸 `int fd` 跨函数传递。

## 10. 工具链与存量代码

- 仓库根 `.clang-format` 与本文 §3 配套(clang-format ≥ 13)。编辑器开启"保存即格式化";提交前对改动文件执行 `clang-format -i`。
- **存量代码策略**:不做一次性大 reformat。新代码 100% 合规;改到的文件顺手 format(独立 commit,不与逻辑改动混在同一 diff);某模块要整体统一时单独提 reformat PR。
- 后续建议(不在本文范围):CI 挂 `clang-format --dry-run --Werror`;再评估引入 clang-tidy 做静态检查。

## 11. 评审速查表

- [ ] clang-format 通过:4 空格、120 列、无挤压行
- [ ] 命名符合 §2:类型大驼峰、`k` 常量、`enum class`、成员尾下划线
- [ ] include 三段式顺序,头文件自包含
- [ ] 无异常;返回码语义明确;构造函数不可失败
- [ ] 热路径无分配/锁/系统调用;内存序显式且有注释
- [ ] 跨共享内存原子量用 `channel_atomic`
- [ ] 跨模块与线上字段固定宽度
- [ ] 注释写 why;公开 API 注明线程安全与返回码含义
