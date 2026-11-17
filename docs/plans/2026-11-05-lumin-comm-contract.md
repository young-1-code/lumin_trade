# lumin 通信契约模块（modules/comm_base/comm）Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 按《通信数据结构设计》V0.9 §9 建立 `modules/comm_base/comm/`——全链路消息契约的代码单一事实源（统一帧头、热路径 POD 消息、标识符登记表、定点/signal_id 编解码，含冻结与往返测试）。

**Architecture:** header-only 模块（结构全是 POD + inline 工具函数），CMake INTERFACE 目标 `lumin_comm`，三个核心进程后续以 `-Imodules/comm_base` 共享。帧协议建于 byte_channel 之上，**不改 byte_channel 库**。命名空间 `lumin::comm`（登记表/错误码）/ `lumin::wire`（帧+消息）/ `lumin::codec`（编解码工具）。

**Tech Stack:** C++17（g++ 11.4）、CMake ≥3.22、byte_channel（header-only，进程内 Thread 模式做集成测试）、Python3（codec 对拍，无第三方依赖）。

**Spec:** `docs/specs/architecture/通信数据结构设计.md`（V0.9）。字段、尺寸、枚举值一律以该文档为准，本计划不重复转写结构体全文；执行者须对照 Spec §2.2/§2.3/§3.1–§3.4/§4/§8 抄录。编码规范：`docs/standards/C与C++编码规范.md`。

## Global Constraints

- C++17（`-std=c++17`），`-Wall -Wextra -Wpedantic`，无异常、无 RTTI 依赖；可失败函数返回 `int`（0 成功，非 0 取 `id_registry.h` 中 51xxx 常量）
- 所有线上结构 `#pragma pack(push,1)` + `static_assert(sizeof)` 冻结（尺寸见 Spec §2.2/§3.1/§3.2/§3.3）+ `LUMIN_POD_CHECK`（trivially copyable + standard layout + sizeof）
- 字段名与语义**逐字照抄 Spec**（跨语言契约）；枚举**值**照 Spec，枚举**命名**按编码规范 §2 加 `k` 前缀（如 `Side::kBuy = 1`）
- 定点规范（Spec §1.3）：价格/金额 `int64_t` 万分之一、比例 `uint32_t` ppm、时间戳 `int64_t` epoch ns、标的 `char[16]` ASCII 裸代码右补 `'\0'`、本机小端不做字节序转换
- 常量：magic `0x4C554D31`、帧版本 `1`、flags bit0=crc32 有效；错误码 51001–51006（Spec §8）
- 注释中文写 why；类型大驼峰、函数/变量 snake_case、常量 `k` 前缀、`enum class`、include 三段式（编码规范 §1/§2）
- 提交前对所有改动文件执行 `clang-format -i`（仓库根 `.clang-format`）
- 不修改 `modules/comm_base/byte_channel/**` 与 `docs/specs/**`

## Review Focus

1. **symbol 非法输入**（空串/超 15 字符/非 ASCII 可打印）：`symbol_set` 必须整体拒绝返回 false，不得写入半截数据 — Task 3 测试
2. **signal_id hex 非法**（长度 ≠32 / 含非 hex 字符）：`signal_id_from_hex` 返回 false 且 `out` 不变 — Task 3 测试
3. **帧体截断**（`body_len` > 实际剩余长度 / body_len 超通道容量）：decode 返回 51003，不得越界读 — Task 4 测试
4. **CRC 开关行为**：flags.bit0=1 且 body 损坏 → 51003；bit0=0 → 跳过校验通过（行情通道口径）— Task 4 测试
5. **C++/Python 定点对拍位级一致**：同输入 hex(siginal_id)/ppm/万分之一编码输出逐字符相等 — Task 3 parity 测试

---

### Task 1: 模块骨架 + CMake + pod_check.h

**Files:**
- Create: `modules/comm_base/comm/CMakeLists.txt`
- Create: `modules/comm_base/comm/.gitignore`（`build/`）
- Create: `modules/comm_base/comm/wire/pod_check.h`
- Test: `modules/comm_base/comm/tests/test_pod_check.cc`

**Interfaces:**
- Produces: 宏 `LUMIN_POD_CHECK(T, SIZE)`（`lumin::wire` 无关，全局宏）——三条 static_assert：trivially copyable、standard layout、`sizeof(T)==SIZE`；CMake 目标 `lumin_comm`（INTERFACE，include 根 = `modules/comm_base`，头文件以 `"comm/xxx.h"` 引用）；测试选项 `LUMIN_COMM_BUILD_TESTS`（默认 ON）

- [ ] **Step 1: 写 CMakeLists 与失败测试**

CMakeLists：`cmake_minimum_required(3.22)`、`project(lumin_comm LANGUAGES CXX)`、C++17、INTERFACE 库 `lumin_comm` + ALIAS `lumin::comm`，`target_include_directories(lumin_comm INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/..)`；`LUMIN_COMM_BUILD_TESTS=ON` 时 `enable_testing()` 并 `add_subdirectory(tests)`（tests/CMakeLists.txt 本 task 先建空壳：仅一个拷贝函数）。

test_pod_check.cc：定义样例 `struct Sample { uint32_t a; uint64_t b; }`（pack(1) 后 12B），`LUMIN_POD_CHECK(Sample, 12)`，main 里 `assert(sizeof(Sample) == 12)` 返回 0。

- [ ] **Step 2: 配置构建验证失败**

Run: `cmake -S modules/comm_base/comm -B modules/comm_base/comm/build && cmake --build modules/comm_base/comm/build`
Expected: FAIL（`wire/pod_check.h` 不存在，编译错误）

- [ ] **Step 3: 实现 `wire/pod_check.h`**

`#pragma once` + `<type_traits>`；宏体三条 static_assert，用 `#T` 拼报错名。注释说明：指针成员无法用 C++17 trait 探测（无反射），靠 trivially copyable + 评审兜底；reserved 清零是发送侧约定（Spec §1.3）。

- [ ] **Step 4: 构建并通过**

Run: `cmake --build modules/comm_base/comm/build && ctest --test-dir modules/comm_base/comm/build --output-on-failure`
Expected: PASS（test_pod_check）

- [ ] **Step 5: Commit**

```bash
git add modules/comm_base/comm
git commit -m "feat: scaffold lumin comm contract module with POD check"
```

### Task 2: id_registry.h（msg_type 分配表 / 错误码 / 标识符位布局 / 参数键）

**Files:**
- Create: `modules/comm_base/comm/id_registry.h`
- Test: `modules/comm_base/comm/tests/test_id_registry.cc`

**Interfaces:**
- Consumes: Task 1 的 CMake 骨架
- Produces（`namespace lumin::comm`）:
  - `enum class MsgType : uint16_t`——Spec §2.3 全表 17 个值（kHeartbeat=0x0001, kChildOrder=0x0101 … kMdStatus=0x0303），命名 `k` + Spec 类型名
  - `inline constexpr uint32_t kSrcGateway = 0, kSrcEngine = 1, kSrcMdGateway = 2;`（Spec §2.2 src_id）
  - 错误码常量（Spec §8）：`kErrChannelUnavailable=51001, kErrChannelTimeout=51002, kErrFrameCheck=51003, kErrVersionIncompatible=51004, kErrSeqHole=51005, kErrInvalidSubscription=51006`（`inline constexpr int`）
  - `enum class ParamKey : uint16_t`——Spec §3.4 全表（1001–1004/1101/1201/1202）
  - `struct IdParts { uint16_t acct_id; uint16_t date_days; uint32_t seq; };`
  - `constexpr uint64_t make_cl_ord_id(uint16_t acct_id, uint16_t date_days, uint32_t seq);`（布局 `[63:48]acct | [47:32]date | [31:0]seq`，Spec §4.2）
  - `constexpr IdParts parse_id64(uint64_t id);`（ClOrdID 与 parent_id 同布局共用）
  - `constexpr uint64_t make_parent_id(uint16_t acct_id, uint16_t date_days, uint32_t seq);`（`[63]=0`，与 make_cl_ord_id 同式）
  - `constexpr uint64_t make_client_order_id(uint16_t date_days, uint32_t seq);`（无 acct 段，高位 `[63:48]=0`）
  - `constexpr uint64_t make_t0_instance_id(uint16_t created_date_days, uint32_t cfg_seq);`（`[63]=1 | [62:48]=0 | [47:32]创建日 | [31:0]序号`）
  - `constexpr bool is_t0_instance_id(uint64_t id);`
  - `constexpr uint16_t date_days_from_epoch_ns(int64_t epoch_ns);`（`ns / 86'400'000'000'000LL`，UTC 向下取整）

- [ ] **Step 1: 写失败测试**

断言：MsgType 每个枚举值等于 Spec §2.3 的十六进制值（17 条）；`make_cl_ord_id(0x1234, 20000, 7)` 位段往返 `parse_id64` 相等；t0 id 的 bit63=1 且与同数值 parent_id 空间隔离（`is_t0_instance_id(make_parent_id(...))==false`）；`client_order_id` 高 16 位为 0；`date_days_from_epoch_ns(0)==0`、`(86'400'000'000'000LL*3)==3`；ParamKey 值与 §3.4 表一致。

- [ ] **Step 2: 运行验证失败**

Run: `cmake --build modules/comm_base/comm/build && ctest --test-dir modules/comm_base/comm/build -R id_registry`
Expected: FAIL（头文件不存在）

- [ ] **Step 3: 实现 `id_registry.h`**

全 `constexpr` 位运算（移位+掩码）；无依赖（仅 `<cstdint>`）。注释标注各常量的 Spec 节号。

- [ ] **Step 4: 运行验证通过**

Run: 同 Step 2。Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add modules/comm_base/comm/id_registry.h modules/comm_base/comm/tests
git commit -m "feat: add identifier registry (msg_type, error codes, id bit layout, param keys)"
```

### Task 3: codec/（定点 / symbol / signal_id / 时间）+ Python 对拍

**Files:**
- Create: `modules/comm_base/comm/codec/time.h`
- Create: `modules/comm_base/comm/codec/fixed_point.h`
- Create: `modules/comm_base/comm/codec/symbol.h`
- Create: `modules/comm_base/comm/codec/signal_id.h`
- Create: `modules/comm_base/comm/codec/lumin_codec.py`
- Test: `modules/comm_base/comm/tests/test_codec.cc`、`modules/comm_base/comm/tests/codec_parity.py`

**Interfaces:**
- Consumes: Task 1 CMake；Task 2 无依赖（codec 不含登记表）
- Produces:
  - `lumin::codec::int64_t epoch_ns_now();`（`clock_gettime(CLOCK_REALTIME)`，传输时间戳唯一来源，Spec §1.3）
  - `lumin::codec`：`inline constexpr int64_t kPriceScale = 10'000; kPpmScale = 1'000'000;`、`inline int64_t price_to_fixed(double)` / `double fixed_to_price(int64_t)` / `int64_t ratio_to_ppm(double)` / `double ppm_to_ratio(int64_t)`（`std::llround`，半值远离零；不做值域饱和——值域校验是网关入口职责，Spec §5.1）
  - `lumin::codec::bool symbol_set(char (&dst)[16], std::string_view s);`（false=空/超 15 字符/含非 ASCII 可打印字符；成功时先 memset 0 再拷贝）+ `std::string_view symbol_view(const char (&src)[16]);`（至首个 NUL）
  - `lumin::codec::bool signal_id_from_hex(std::string_view hex32, uint8_t (&out)[16]);`（严格 32 个 hex 字符，大小写均可，非法时 out 不动返回 false）+ `void signal_id_to_hex(const uint8_t (&id)[16], char (&out)[33]);`（小写 + NUL 结尾）
  - `lumin_codec.py`：`signal_id_from_hex/to_hex`、`price_to_fixed`、`ratio_to_ppm`、`symbol_check`；`python3 lumin_codec.py --dump` 按 `key=value` 输出固定样例编码（供对拍）
  - `test_codec.cc` 支持 `--dump` 参数输出与 python 相同的 `key=value` 样例

- [ ] **Step 1: 写失败测试（C++）**

`price_to_fixed(12.3456)==123456`、`price_to_fixed(0.01)==100`、`fixed_to_price(123456)==12.3456`、`ratio_to_ppm(0.6)==600000`、`ratio_to_ppm(1.0)==1'000'000`；symbol：`"600519"`/`"IF2612"` 成功且 `symbol_view` 还原、`memset` 后尾字节全 0；空串/16 字符/含中文或空格 → false 且 dst 保持原样；signal_id：`"00"*31+"ff"` 往返、`"0"*31+"g"` → false、31 字符 → false、out 不变；`epoch_ns_now()` 两次调用递增。

- [ ] **Step 2: 运行验证失败**

Run: `cmake --build modules/comm_base/comm/build && ctest --test-dir modules/comm_base/comm/build -R codec`
Expected: FAIL（头文件不存在）

- [ ] **Step 3: 实现四个头 + lumin_codec.py**

fixed_point 用 `std::llround(p * static_cast<double>(kPriceScale))`；signal_id hex 查表解码；symbol 校验 `s.size()>=1 && <=15` 且每字节 `[0x21,0x7E]`（可打印非空格；Spec 裸代码形态）。python 侧用 `round()` 需注意与 C++ `llround` 同为半值远离零——python 内置 `round` 是银行家舍入，**必须用 `math.floor(x+0.5)` 风格或 `decimal`** 实现半远离零，并加注释。

- [ ] **Step 4: 运行验证通过**

Run: 同 Step 2。Expected: PASS

- [ ] **Step 5: 对拍测试**

`codec_parity.py`：`subprocess` 运行 `test_codec --dump` 与 `python3 codec/lumin_codec.py --dump`，逐行比对完全相等，差异非零退出。CMake `add_test(NAME codec_parity COMMAND python3 ...)`（`find_package(Python3 COMPONENTS Interpreter)` 找不到则跳过注册并 `message(WARNING)`）。

Run: `ctest --test-dir modules/comm_base/comm/build -R parity`
Expected: PASS（两语言输出逐字符一致）

- [ ] **Step 6: Commit**

```bash
git add modules/comm_base/comm/codec modules/comm_base/comm/tests
git commit -m "feat: add codec (fixed-point, symbol, signal_id, epoch time) with python parity"
```

### Task 4: wire/msg_header.h（帧头 + 编解码 + CRC32 + 心跳）

**Files:**
- Create: `modules/comm_base/comm/wire/msg_header.h`
- Test: `modules/comm_base/comm/tests/test_frame.cc`

**Interfaces:**
- Consumes: `comm/id_registry.h`（MsgType/错误码）、`comm/codec/time.h`
- Produces（`namespace lumin::wire`）:
  - `inline constexpr uint32_t kFrameMagic = 0x4C554D31;`、`kFrameVersion = 1`、`kFlagCrc32 = 0x0001`、`kFrameHeaderSize = 40`
  - `struct MsgHeader`——字段**逐字照抄 Spec §2.2**（magic/version/msg_type/body_len/flags/src_id/reserved/seq/ts_ns/crc32）+ `LUMIN_POD_CHECK(MsgHeader, 40)`
  - `struct HeartbeatBody { uint64_t boot_id; uint64_t reserved; };` 16B + POD check（Spec §2.2 心跳）
  - 时序常量：`kHeartbeatIntervalMs=1000, kHeartbeatSilentAlarmMs=3000, kPushTimeoutMs=200`（Spec §2.2）
  - `inline uint32_t crc32_ieee(const void* data, size_t len);`（标准 CRC-32，与 zlib/`python3 zlib.crc32` 一致）
  - `inline MsgHeader make_header(comm::MsgType type, uint16_t body_len, uint32_t src_id, uint64_t seq);`（magic/version/reserved/flags 填好，ts_ns=epoch_ns_now()）
  - `inline void finalize_crc32(MsgHeader& hdr, const void* body);`（算 crc、置 bit0）
  - `inline int encode_frame(char* dst, size_t dst_cap, const MsgHeader& hdr, const void* body);`（返回总长；dst_cap 不足返回 `comm::kErrFrameCheck`）
  - `inline int decode_frame(const char* src, size_t len, MsgHeader& hdr, const char*& body);`（返回 0 或 `kErrFrameCheck`/`kErrVersionIncompatible`；校验顺序 magic→version→body_len≤len-40→crc(bit0 开才校验)）
  - `inline int64_t seq_gap(uint64_t last_seq, uint64_t cur_seq);`（`cur-last-1`，>0 即空洞；=0 连续）

- [ ] **Step 1: 写失败测试**

往返：make_header(kChildOrder, 96, kSrcEngine, 1) + finalize_crc32 + encode → decode，字段全等、body memcmp 相等；CRC 向量：`crc32_ieee("123456789",9)==0xCBF43926`；破坏 magic→`kErrFrameCheck`、version=2→`kErrVersionIncompatible`、`body_len` 超过 len-40→`kErrFrameCheck`、body 改 1 字节且 bit0=1→`kErrFrameCheck`、bit0=0 时同损坏→通过；`seq_gap(1,2)==0`、`seq_gap(1,5)==3`；heartbeat 编码后 body_len==16。

- [ ] **Step 2: 运行验证失败**

Run: `cmake --build modules/comm_base/comm/build && ctest --test-dir modules/comm_base/comm/build -R frame`
Expected: FAIL

- [ ] **Step 3: 实现 `wire/msg_header.h`**

CRC32 查表法（256 项 `constexpr` 生成或静态表，多项式 0xEDB88320 反射）；decode 不越界：先验 `len>=40` 再读 header，再验 `body_len<=len-40`。小端本机直拷（`memcpy` 进出 header，禁止 reinterpret_cast 对齐歧义）。

- [ ] **Step 4: 运行验证通过**

Run: 同 Step 2。Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add modules/comm_base/comm/wire/msg_header.h modules/comm_base/comm/tests
git commit -m "feat: add unified frame header with crc32 and encode/decode"
```

### Task 5: wire/engine_gateway_msgs.h（§3.1/§3.2 全部 13 个结构）

**Files:**
- Create: `modules/comm_base/comm/wire/engine_gateway_msgs.h`
- Test: `modules/comm_base/comm/tests/test_engine_gateway_msgs.cc`

**Interfaces:**
- Consumes: `wire/pod_check.h`
- Produces（`namespace lumin::wire`）: 枚举 `Side/OrdType/Biz/IntentSource/RptType`（`uint8_t` 底层，值照 Spec §3.1/§3.2，枚举名 `k` 前缀）；结构 `ChildOrderMsg/ChildCancelMsg/CtrlAck/ResvRequest/ParentStateMsg/ProgressSnapshotMsg/T0EventMsg/ExecutionReport/ResvEvent/TerminalCmd/ResyncMark/ParamSlot/EntityCtrl`——**字段名/顺序/类型逐字照抄 Spec §3.1/§3.2**，每个结构尾部 `LUMIN_POD_CHECK`，尺寸冻结：96/24/24/52/40/48/84/124/48/40/24/12/200

- [ ] **Step 1: 写失败测试**

sizeof 断言 13 个尺寸（与编译期互为冗余，防有人删 static_assert）；`offsetof` 抽查冻结布局：`ChildOrderMsg.symbol==32`、`ChildOrderMsg.signal_id==68`、`ExecutionReport.err_code==60`、`EntityCtrl.params==104`；`ChildOrderMsg msg{};` 后 `memcmp` 全 0 字节（value-init 清零含 reserved）；聚合初始化赋值 round-trip（`msg.parent_id==...` 等 5 字段抽验）。

- [ ] **Step 2: 运行验证失败**

Run: `cmake --build modules/comm_base/comm/build && ctest --test-dir modules/comm_base/comm/build -R engine_gateway`
Expected: FAIL

- [ ] **Step 3: 实现 `wire/engine_gateway_msgs.h`**

对照 Spec §3.1/§3.2 逐字抄录（含注释里的字段语义，注释可精简为指向 Spec 节号 + 关键 why）；一个 `#pragma pack(push,1)` 包整个文件，尾部 `pack(pop)`。

- [ ] **Step 4: 运行验证通过**

Run: 同 Step 2。Expected: PASS（**若 static_assert 失败，说明抄录与 Spec 有出入，回头对照修正，禁止改尺寸迁就**）

- [ ] **Step 5: Commit**

```bash
git add modules/comm_base/comm/wire/engine_gateway_msgs.h modules/comm_base/comm/tests
git commit -m "feat: add engine<->gateway wire messages (13 structs, size frozen)"
```

### Task 6: wire/md_msgs.h（§3.3 行情三结构）

**Files:**
- Create: `modules/comm_base/comm/wire/md_msgs.h`
- Test: `modules/comm_base/comm/tests/test_md_msgs.cc`

**Interfaces:**
- Consumes: `wire/pod_check.h`
- Produces（`namespace lumin::wire`）: `PriceLevel`(16B)/`MdL1Snapshot`(276B)/`MdSignal`(80B)/`MdStatus`(36B)，字段照 Spec §3.3；`enum class MdSnapshotFlags : uint16_t`——`kSuspended=1<<0, kAuction=1<<1, kAtUpperLimit=1<<2, kAtLowerLimit=1<<3, kStatic=1<<4, kSourceDegraded=1<<5`（Spec §3.3 status_flags 位定义）；各结构 `LUMIN_POD_CHECK`

- [ ] **Step 1: 写失败测试**

sizeof 276/80/36/16；offsetof 抽查 `MdL1Snapshot.bids==112`、`asks==192`、`status_flags==272`、`MdSignal.model_version==60`；flags 位值断言（bit0..bit5 对应停牌/集合竞价/已涨停/已跌停/静止/源降级）；`MdL1Snapshot{};` 全零。

- [ ] **Step 2: 运行验证失败**

Run: `cmake --build modules/comm_base/comm/build && ctest --test-dir modules/comm_base/comm/build -R md_msgs`
Expected: FAIL

- [ ] **Step 3: 实现 `wire/md_msgs.h`**

照 Spec §3.3 抄录。

- [ ] **Step 4: 运行验证通过**

Run: 同 Step 2。Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add modules/comm_base/comm/wire/md_msgs.h modules/comm_base/comm/tests
git commit -m "feat: add market data wire messages (L1 snapshot, signal, status)"
```

### Task 7: byte_channel 进程内往返集成 + 模块 README

**Files:**
- Create: `modules/comm_base/comm/tests/test_channel_roundtrip.cc`
- Create: `modules/comm_base/comm/README.md`
- Modify: `modules/comm_base/comm/tests/CMakeLists.txt`（新测试 + byte_channel include 路径 `${CMAKE_CURRENT_SOURCE_DIR}/../../comm_base/byte_channel/core/ipc`）

**Interfaces:**
- Consumes: Task 4/5 的 `encode_frame/decode_frame/ChildOrderMsg/HeartbeatBody`；byte_channel `SpscPublisher/SpscSubscriber`（`MemoryType::Thread`）
- Produces: 集成测试证明「帧协议建于 byte_channel 之上」成立；README 说明模块定位/构建方式/指向 Spec

- [ ] **Step 1: 写失败测试**

进程内 `SpscPublisher.create(1<<16, topic, MemoryType::Thread)` + `SpscSubscriber.subscribe(publisher.shared_memory())`；连发 3 帧：heartbeat(seq=1)、ChildOrderMsg(seq=2, 全字段赋值含 symbol_set/"600519")、MdL1Snapshot(seq=3, bids[0]={123400,100})；逐帧 `try_pop` → `decode_frame` 0 → 与原结构 memcmp 相等、msg_type/seq 正确、`seq_gap` 连续无空洞。通道容量注意：单帧 ≤ 容量（帧头+96B 体 < 4096）。

- [ ] **Step 2: 运行验证失败**

Run: `cmake --build modules/comm_base/comm/build && ctest --test-dir modules/comm_base/comm/build -R roundtrip`
Expected: FAIL（测试文件空/未注册）

- [ ] **Step 3: 实现测试 + README**

README：模块定位（消息契约单一事实源，指向 `docs/specs/architecture/通信数据结构设计.md`）、目录结构、`cmake -S modules/comm_base/comm -B modules/comm_base/comm/build && cmake --build ... && ctest` 构建命令、演化规则一句话（只增不改不删，变更走架构评审，Spec §1.4/§8）。

- [ ] **Step 4: 全量测试 + clang-format**

Run: `clang-format -i modules/comm_base/comm/wire/*.h modules/comm_base/comm/codec/*.h modules/comm_base/comm/tests/*.cc && cmake --build modules/comm_base/comm/build && ctest --test-dir modules/comm_base/comm/build --output-on-failure`
Expected: 全部 PASS（format 后重编译无差异）

- [ ] **Step 5: Commit**

```bash
git add modules/comm_base/comm
git commit -m "feat: add byte_channel roundtrip integration test and comm module README"
```

---

## Self-Review 记录

- **Spec 覆盖**：§2.2 帧→T4；§2.3 分配表→T2；§3.1/§3.2→T5；§3.3→T6；§3.4→T2；§4.1/§4.2→T2；§4.3→T3；§1.3 定点/时间→T3；§8 错误码→T2/T4；§9 测试要点 1（往返+冻结）→T4/T5/T6/T7、要点 4（对拍）→T3。proto/config_schema 按 2026-11-05 范围确认**不在本次**。要点 2/3/8/9（seq 空洞告警联动、并发压测、shm 生命周期、RESYNC）属进程运行时行为，非数据结构层，已由 `seq_gap`/错误码留好接口。
- **类型一致**：`kErrFrameCheck` 等常量在 T2 定义、T4 消费；`epoch_ns_now` T3 定义、T4 `make_header` 消费；`MsgType` T2 定义、T4 消费。
- **尺寸核算**：13+4 个结构尺寸已手工逐字段核算与 Spec 一致（含 EntityCtrl 200B=104+8×12、MdL1Snapshot 276B=112+80+80+4）。
