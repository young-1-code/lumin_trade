# gateway 双进程通道平面骨架（modules/gateway）Implementation Plan

> 状态说明（2026-11-19）：本计划描述的通道平面与双进程接线已经落地。
> 后续实现以 `modules/gateway/README.md` 和 `docs/specs/gateway/05-实现计划与验收.md`
> 的当前边界为准；本文保留任务分解，避免把历史施工步骤误当成未实现能力。

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 建成 `modules/gateway/{trade_gateway,query_gateway}` 双进程的**通道平面骨架**：通道创建/陈旧 shm 恢复/订阅重试、统一帧收发、心跳与 3s 静默、boot_id 变化重订阅、fanout 线级投影、RESYNC 标记、query_gateway 只读副本——《通信数据结构设计》§2.5 恢复协议与《交易系统设计框架》V1.3 双网关拓扑的可运行落点。

**Architecture:** header-only 公共库 `lumin_gw_common`（include 根 = `modules/`，头文件 `gateway/common/*.h`）+ 两个可执行进程（`lumin-trade-gw` / `lumin-query-gw`）。App 类持有全部逻辑、main 只做接线与信号处理，测试以 Thread 模式直接驱动 App 的 `step()`。业务逻辑（风控闸/账本/Redis 状态镜像/gRPC）**全部不在本计划**——骨架只交付通道协议与进程壳，业务留接口钩子。

**Tech Stack:** C++17（g++ 11.4）、CMake ≥3.22、byte_channel（header-only，只读依赖）、`modules/comm_base/comm`（已交付的 lumin::comm/lumin::wire/lumin::codec）。

**Spec:** `docs/specs/architecture/通信数据结构设计.md` V0.9（锚文档：§2.2 帧/心跳/seq、§2.4 通道清单、§2.5 生命周期与恢复协议、§3.1/§3.2 消息、§8 错误码）+ `docs/specs/architecture/交易系统设计框架.md` V1.3（§1.1 拆分注、§2.1/§2.2 模块职责、§5.3 启动序列）。编码规范：`docs/standards/C与C++编码规范.md`。

## Global Constraints

- C++17，`-Wall -Wextra -Wpedantic` 零警告；无异常；可失败函数返回 `int`（0 成功，非 0 取 `comm::id_registry.h` 51xxx 常量）
- **帧编解码一律复用 `comm/wire/msg_header.h`（make_header/finalize_crc32/encode_frame/decode_frame/seq_gap），禁止重新实现帧逻辑**；消息结构复用 `comm/wire/engine_gateway_msgs.h` / `md_msgs.h`
- 本地节奏（心跳间隔/静默判定/重试周期）用 `CLOCK_MONOTONIC`（byte_channel `channel_comm.h` 的 `get_ns_monotonic()`，锚文档 §1.3：monotonic 不上传输、仅进程内计时）；帧内 `ts_ns` 用 `codec::epoch_ns_now()`
- 命名空间 `lumin::gw`；类型大驼峰、函数/变量 snake_case、常量 `k` 前缀、`enum class`；注释中文写 why（标注锚文档节号）；`#pragma once`；include 三段式（系统库/项目内排序，同 comm 模块风格）
- 不修改 `modules/comm_base/**`（byte_channel，含符号链接指向的主检出）、`modules/comm_base/comm/**`（已定版契约）、`docs/specs/**`、`docs/**`（本计划文件除外）
- 时间参数可注入：默认值 = 锚文档值（心跳 1000ms / 静默 3000ms / push 超时 200ms / 订阅重试 100ms），测试注入小值加速；Config 结构统一承载
- 提交前 `clang-format -i` 改动文件并重编译复验；沙盒注意：Bash 命令中路径用 `./src/...` 形式（裸 `source` 开头会被 hook 拦）

## 已定裁决（不再开放设计）

1. **fanout 转发的 seq 语义**：0x02xx 与 0x0105–0x0107 投影到 `lumin.gw.fanout` 时**重编帧头**——msg_type/src_id/ts_ns/body 原样保留（src_id 保持原值，锚 §2.3 注），`seq` 用 **fanout 通道自身的单调计数**。Why：§2.2「seq 通道内单调递增（生产者维护）」是逐通道契约；原帧的 seq 属于源通道计数空间，逐字照搬会让 fanout 消费端把两类帧交错误判为空洞。「线级投影/原帧直发」的承诺对象是 **body 不变形**（不做格式转换），不是复用源通道 seq。
2. **RESYNC 骨架口径**：trade_gateway 检测到引擎 boot_id 变化 → 在 `lumin.gw.reports` 发 `RESYNC_BEGIN` + `RESYNC_END(record_count=0)` 空对（src_id=网关，body=ResyncMark{boot_id=新引擎 boot}），并同发 fanout。全量补发是账本业务（后续计划），骨架只交付协议形态与两进程行为。
3. **心跳计数**：心跳帧参与通道 seq 递增（§2.2「生产者每 1s 一帧」+ seq 通道内单调 → 心跳也是帧）；生产者 `now - last_frame_ts >= interval` 才补心跳（业务帧刷新 last_frame_ts）。
4. **md 订阅骨架**：trade_gateway 订阅 `lumin.md.snapshot`（pop-lock 模式，锚 §2.4），骨架只计数 + 静默标记（M5 联动是业务）；本地标的位图过滤属业务，不做。
5. **query_gateway 无生产者**：byte_channel 平面纯消费（src_id 3 保留不分配，锚 §2.2）；
   其只读 ReportStream/GetFills gRPC 出口已在独立服务中实现。
6. **陈旧 shm 探测**（锚 §2.5）：`create` 返回 `kAlreadyExists` → 以订阅者身份 attach，`probe_silence` 内收到任何帧 → 通道存活 → 拒绝启动（双实例保护）；无帧 → unlink 共享内存路径后重建。探测超时可注入（默认 3s）。
7. **App 可测性**：`App::init(Config)` 后暴露 `reports_shm()/fanout_shm()` 原始指针、`attach_engine(void*)/attach_md(void*)` 注入口；Shared 模式按 topic 名订阅（main 用），Thread 模式靠指针接线（测试用）。Config 携带 `topic_suffix`（默认空，Shared 测试防串台用）。

## Review Focus

1. **生产者崩溃残留 shm**：`create_or_recover` 必须区分「活通道（心跳在跳）→ 拒绝启动」与「陈旧（probe 期内无帧）→ unlink 重建」，不得无条件覆盖 — Task 2 测试（Shared 模式：活通道拒绝 + 静默重建两分支）
2. **消费者先于生产者启动**：`subscribe_retry` 必须在 topic 尚未出现时按周期重试直至出现（锚 §2.5「消费者重试等待生产者」），不得立即失败 — Task 3/7 测试
3. **帧校验失败 = 致命**：decode 返回 `kErrFrameCheck`/`kErrVersionIncompatible` 时 pop_frame 必须把致命码上抛（锚 §2.5 首帧校验、拒绝启动），消费循环不得静默跳过继续读 — Task 3 测试
4. **fanout 投影的 seq/src_id 语义**：引擎源帧转发后 fanout 帧的 `src_id==1`（保持原值）、seq 属 fanout 单调空间；网关自产帧 `src_id==0` — Task 4/7 测试
5. **boot_id 变化 → 重订阅 + RESYNC → 副本重建**：引擎重启（心跳 boot_id 变化）→ trade_gateway 发 RESYNC 对 → query_gateway 副本清空重建；trade_gateway 自身重启（fanout 心跳 boot_id 变化）→ query_gateway 重订阅 + 清副本 — Task 7 测试

---

### Task 1: gateway 树骨架 + CMake + topics/boot 常量

**Files:**
- Create: `modules/gateway/CMakeLists.txt`
- Create: `modules/gateway/common/topics.h`
- Create: `modules/gateway/common/boot.h`
- Test: `modules/gateway/tests/CMakeLists.txt`、`modules/gateway/tests/test_gateway_skeleton.cc`

**Interfaces:**
- Consumes: `lumin::comm`（add_subdirectory 引入，`LUMIN_COMM_BUILD_TESTS=OFF`）；byte_channel 头（include 路径 `../../comm_base/byte_channel/core/ipc` 与 `../../comm_base/byte_channel/core`，channel_comm.h 在 core/ 下）
- Produces:
  - CMake 工程 `lumin_gateway`：C++17 + 三告警旗；`set(LUMIN_COMM_BUILD_TESTS OFF)` 后 `add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../comm_base/comm lumin_comm)`；INTERFACE 库 `lumin_gw_common` + ALIAS `lumin::gw`（include 根 = `modules/`，即 `${CMAKE_CURRENT_SOURCE_DIR}/..`）；选项 `LUMIN_GATEWAY_BUILD_TESTS`（默认 ON）→ `enable_testing()` + `add_subdirectory(tests)`。交易组件按功能目录共置头文件和实现文件，不增加 `include/`、`src/` 或 `lumin/<组件>` 包装目录。
  - `lumin::gw::inline constexpr const char* kTopicEngEvt = "lumin.eng.evt"; kTopicGwReports = "lumin.gw.reports"; kTopicGwFanout = "lumin.gw.fanout"; kTopicMdSnapshot = "lumin.md.snapshot"; kTopicMdSignal = "lumin.md.signal";`（锚 §2.4）
  - 容量常量：`kCapEngEvt = 1<<21, kCapGwReports = 1<<21, kCapGwFanout = 1<<21, kCapMdSnapshot = 1<<22, kCapMdSignal = 1<<20;`；`kMaxFrameBody = 276;`（当前最大体 MdL1Snapshot）
  - `lumin::gw::uint64_t generate_boot_id();`（`codec::epoch_ns_now()`，进程本次启动时刻；boot.h，含 why 注释：锚 §2.2 心跳 boot_id 语义）

- [ ] **Step 1: 写失败测试**

test_gateway_skeleton.cc：断言 5 个 topic 字符串与容量常量等于锚 §2.4 值；`kMaxFrameBody==276`；`generate_boot_id()` 非零且两次调用非递减（对齐 comm 测试口径：非递减断言）。

- [ ] **Step 2: 配置构建验证失败**

Run: `cmake -S ./modules/gateway -B ./modules/gateway/build && cmake --build ./modules/gateway/build`
Expected: FAIL（topics.h/boot.h 不存在，编译错误）

- [ ] **Step 3: 实现 CMakeLists + 两个头**

topics.h/boot.h 全 `inline constexpr`，注释标锚节号；tests/CMakeLists.txt 注册 test_gateway_skeleton（链 `lumin::gw` + `lumin::comm`，三告警旗 + `-UNDEBUG`——对齐 comm 测试的断言保活约定）。

- [ ] **Step 4: 构建并通过**

Run: `cmake --build ./modules/gateway/build && ctest --test-dir ./modules/gateway/build --output-on-failure`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add ./modules/gateway
git commit -m "feat: scaffold gateway tree with topics and boot id"
```

### Task 2: common/frame_publisher.h（create_or_recover + 帧推送 + 心跳 + 超时）

**Files:**
- Create: `modules/gateway/common/frame_publisher.h`
- Test: `modules/gateway/tests/test_frame_publisher.cc`

**Interfaces:**
- Consumes: `wire::make_header/finalize_crc32/encode_frame`（五参出参签名）、`codec::epoch_ns_now`、byte_channel `Pulisher`/`SpscPublisher`（`create(int, const std::string&, const MemoryType&)`、`try_push(const char*, int)`、`shared_memory()`）、`channel_status::*`、`mem_region.hpp` 的 `make_shared_path`/`DEFAULT_SHARED_MEMORY_PREFIX`（unlink 陈旧路径用）
- Produces（`namespace lumin::gw`，header-only 模板）:
  - `template <typename ChannelPub, typename ChannelSub> class FramePublisher;`——`ChannelPub` 取 `Pulisher` 或 `SpscPublisher`（二者 create/try_push/shared_memory 同形），`ChannelSub` 取 `Subscriber` 或 `SpscSubscriber`（探测用，`subscribe(const std::string&)` + `try_pop(char*, int)` 同形）
  - `int create_or_recover(int buffer_size, const std::string& topic, MemoryType type, const Timing& t);`——create → `kAlreadyExists` → 探测（attach 成功且 `t.probe_silence_ms` 内收到帧 → 返回 `comm::kErrChannelUnavailable` 拒绝启动；attach 失败或期内无帧 → `::unlink(make_shared_path(topic))` + 重建）；Timing 默认值：`{heartbeat_ms=1000, silence_ms=3000, push_timeout_ms=200, retry_ms=100, probe_silence_ms=3000}`
  - `int push(uint16_t msg_type, uint32_t src_id, const void* body, uint16_t body_len);`——seq++（成员 `seq_`，从 1 起）、make_header + finalize + encode_frame，`kWouldBlock` → `sched_yield` 自旋重试至 `push_timeout_ms` → 返回 `comm::kErrChannelTimeout` 且拥塞计数 `congestion_count()` +1
  - `int push_raw(const MsgHeader& hdr, const void* body, uint16_t body_len);`——投影用：**外部给定帧头原样编码**（fanout 转发重编 seq 的落点），仍走超时路径
  - `int send_heartbeat_if_due(uint64_t now_mono_ns);`——`now - last_frame_mono >= heartbeat_ms` 才发（body=`HeartbeatBody{boot_id_, 0}`，16B）；任何 push 成功都刷新 `last_frame_mono`
  - `uint64_t boot_id() const; uint64_t last_seq() const; uint64_t congestion_count() const; void* shm() const;`

- [ ] **Step 1: 写失败测试**

Thread 模式（`SpscPublisher`）：create → push 两帧 seq 依次 1/2 → 订阅端逐帧收回 msg_type/seq 相等；`send_heartbeat_if_due` 用注入时钟：首次调用即发（now - 0 ≥ 间隔）、间隔内第二次不发；容量 4096 push 超大小帧 → `comm::kErrChannelTimeout` 且 congestion_count>0。Shared 模式（`Pulisher`，topic 加 pid 后缀）：①活通道：建 P1 并周期心跳 → 第二个 FramePublisher::create_or_recover → `kErrChannelUnavailable`；②陈旧：建 P1 但**不推任何帧** → 第二个 create_or_recover（probe_silence_ms 注入 50ms）→ 成功（unlink 重建）。测试间 `::unlink` 清理 topic。

- [ ] **Step 2: 运行验证失败**

Run: `cmake --build ./modules/gateway/build && ctest --test-dir ./modules/gateway/build -R frame_publisher`
Expected: FAIL（头不存在）

- [ ] **Step 3: 实现头文件**

编码见上 Interfaces；自旋用 `std::this_thread::yield()`；heartbeat 与 push 共用 encode 路径（`push` 私有内联封装，DRY）。中文 why 注释标锚 §2.2/§2.5 节号与裁决 3。

- [ ] **Step 4: 运行验证通过**

Run: 同 Step 2。Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add ./modules/gateway/common/frame_publisher.h ./modules/gateway/tests
git commit -m "feat: add frame publisher with stale-shm recovery and heartbeat"
```

### Task 3: common/frame_subscriber.h（订阅重试 + 两段式取帧 + seq/boot/静默跟踪）

**Files:**
- Create: `modules/gateway/common/frame_subscriber.h`
- Test: `modules/gateway/tests/test_frame_subscriber.cc`

**Interfaces:**
- Consumes: `wire::decode_frame`（0/51003/51004）、`wire::seq_gap`、`wire::HeartbeatBody`、byte_channel 订阅端 API（`subscribe(const std::string&)`、`subscribe(void*)`、`try_pop(char*, int)`、`try_pop_lock(int)`/`pop_unlock()`、`unsubscribe()`、`enable_pop_lock_mode(int)`）
- Produces（`namespace lumin::gw`，header-only 模板）:
  - `enum class PopMode : uint8_t { kCopy = 0, kPopLock = 1 };`
  - `struct Frame { wire::MsgHeader hdr; char body[276]; uint16_t body_len; };`
  - `template <typename ChannelSub> class FrameSubscriber;`
  - `int attach(ChannelSub& sub, const std::string& topic, PopMode mode, const Timing& t);`——Thread 模式接线（`sub.subscribe(shm)`）；`int subscribe_retry(const std::string& topic, PopMode mode, const Timing& t);`——Shared 模式：`subscribe(topic)` 失败则 `t.retry_ms` 间隔重试（无上限，锚 §2.5「重试直至出现」）；kPopLock 时 `enable_pop_lock_mode(40 + 276)`
  - `int pop_frame(Frame& out);`——返回 0（取到）/ `kWouldBlock`（无完整帧）/ `kErrFrameCheck` / `kErrVersionIncompatible`（**致命，锚 §2.5 首帧校验**）；两段式：先取 40B 头（copy 模式 `try_pop` / pop-lock 模式 `try_pop_lock`+拷贝+`pop_unlock`），读 `body_len` 再取体；成功后自动跟踪：`seq_gap(last,cur)>0` → `holes_+=gap`；msg_type==0x0001 → 更新 `boot_id_`，boot 变化 → `boot_changed_=true`；刷新 `last_frame_mono`
  - `bool silent(uint64_t now_mono) const;`（now - last_frame_mono ≥ silence_ms）；`uint64_t holes() const; uint64_t boot_id() const; bool take_boot_changed();`（读后清）；`void resubscribe(const std::string& topic, const Timing& t);`（unsubscribe + subscribe_retry，锚 §2.5 重订阅循环）

- [ ] **Step 1: 写失败测试**

Thread 模式配对 `SpscPublisher`：①三帧往返（heartbeat/ChildOrderMsg 96B/ExecutionReport 124B），字段与体 memcmp 相等；②seq 空洞：手工构造 seq=1,2,5 三帧（make_header 指定 seq 直接推 raw）→ `holes()==2`；③boot 变化：先 heartbeat(boot A) 再 heartbeat(boot B) → `take_boot_changed()` 一次 true、再读 false；④致命帧：magic 破坏 → pop_frame 返回 `kErrFrameCheck`；⑤静默：Timing 注入 silence_ms=50，不推帧 sleep 60ms → `silent(now)` true；⑥pop-lock 模式：`PopMode::kPopLock` 下三帧往返相等（md 通道口径）；⑦订阅重试（Shared 模式，topic 加 pid）：topic 不存在 → subscribe_retry 起线程或先发起、期间主测试建生产者 → 最终 attach 成功并收到首帧。

- [ ] **Step 2: 运行验证失败**

Run: `cmake --build ./modules/gateway/build && ctest --test-dir ./modules/gateway/build -R frame_subscriber`
Expected: FAIL

- [ ] **Step 3: 实现头文件**

两段式取帧复用 Task 7（comm 模块 test_channel_roundtrip）已验证的「40B 头定界 → body_len 取体」口径；解码失败帧已消耗的字节**不回滚**（环形缓冲无回滚，致命即停循环——写明 why）。

- [ ] **Step 4: 运行验证通过**

Run: 同 Step 2。Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add ./modules/gateway/common/frame_subscriber.h ./modules/gateway/tests
git commit -m "feat: add frame subscriber with retry, seq/boot tracking and silence alarm"
```

### Task 4: trade_gateway App（三通道接线 + fanout 投影 + RESYNC 触发）

**Files:**
- Create: `modules/gateway/trade_gateway/trade_gw_app.h`
- Test: `modules/gateway/tests/test_trade_gw_app.cc`

**Interfaces:**
- Consumes: Task 2/3 的 FramePublisher/FrameSubscriber、`comm::MsgType`（kParentState=0x0105/kProgressSnapshot=0x0106/kT0Event=0x0107/kResyncBegin=0x0206/kResyncEnd=0x0207）、`comm::kSrcGateway=0/kSrcEngine=1`、`wire::ResyncMark`、`topics.h` 常量
- Produces（`namespace lumin::gw`，header-only）:
  - `struct TradeGwConfig { MemoryType type = MemoryType::Shared; std::string topic_suffix; Timing timing; };`
  - `class TradeGwApp;`：
    - `int init(const TradeGwConfig& cfg);`——`create_or_recover` reports（`SpscPublisher`）与 fanout（`Pulisher`）；`subscribe_retry` eng.evt（copy 模式）与 md.snapshot（pop-lock 模式）；启动失败返回 51xxx 致命（调用方拒绝启动，锚 §2.5）
    - `void attach_engine(void* shm); void attach_md(void* shm);`——Thread 模式注入口（init 前调用）
    - `void* reports_shm() const; void* fanout_shm() const;`——测试接线出口
    - `int step(uint64_t now_mono_ns);`——①排空 eng.evt：0x0105–0x0107 → `push_raw` 重编投影到 fanout（src_id 保持 1，裁决 1）；0x0101–0x0104 → `engine_msg_count_++`（业务钩子占位）；heartbeat → 引擎 boot 跟踪；**引擎 boot 变化 → 发 RESYNC_BEGIN+END(0) 对到 reports 并同发 fanout**（裁决 2，src_id=0）；②排空 md.snapshot：仅 `md_frame_count_++`；③两个生产者 `send_heartbeat_if_due`；致命码上抛
    - 观测口：`engine_boot_id()/engine_boot_changed()/fanout_last_seq()/reports_last_seq()/engine_msg_count()/md_frame_count()/fanout_congestion()/md_silent(now)`

- [ ] **Step 1: 写失败测试**

Thread 模式：init → attach 模拟引擎生产者 → 推 0x0105 ParentStateMsg（src_id=1）→ step → fanout 订阅端收回：msg_type==0x0105、src_id==1、**seq==fanout 自身计数（≠引擎帧 seq）**、body memcmp 相等；推 heartbeat(boot A) → step → `engine_boot_id()==A`；再推 heartbeat(boot B) → step → RESYNC 对出现在 reports 与 fanout（0x0206 + 0x0207，ResyncMark.boot_id==B，END 的 record_count==0，src_id==0）；md.snapshot 侧（`Pulisher`）推一帧 → `md_frame_count()==1`；心跳到期注入时钟 → 两个生产通道各出 0x0001。

- [ ] **Step 2: 运行验证失败**

Run: `cmake --build ./modules/gateway/build && ctest --test-dir ./modules/gateway/build -R trade_gw`
Expected: FAIL

- [ ] **Step 3: 实现**

App 内持有：`FramePublisher<SpscPublisher, SpscSubscriber> reports_`、`FramePublisher<Pulisher, Subscriber> fanout_`、`FrameSubscriber<SpscSubscriber> engine_`、`FrameSubscriber<Subscriber> md_`。投影路径共享一个私有 `project_to_fanout(hdr, body, len)`。boot 变化判定用 `engine_.take_boot_changed()`。

- [ ] **Step 4: 运行验证通过**

Run: 同 Step 2。Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add ./modules/gateway/trade_gateway ./modules/gateway/tests
git commit -m "feat: add trade_gateway app with fanout projection and resync trigger"
```

### Task 5: query_gateway 副本 + App

**Files:**
- Create: `modules/gateway/query_gateway/replica_store.h`
- Create: `modules/gateway/query_gateway/query_gw_app.h`
- Test: `modules/gateway/tests/test_replica_query_app.cc`

**Interfaces:**
- Consumes: Task 3 FrameSubscriber、`wire::ParentStateMsg/ProgressSnapshotMsg/T0EventMsg/ExecutionReport/ResyncMark`、`comm::MsgType`（kResyncBegin/kResyncEnd）
- Produces:
  - `class ReplicaStore;`（`namespace lumin::gw`）：`int on_frame(const wire::MsgHeader& hdr, const void* body);`——0x0105→`unordered_map<uint64_t, ParentStateMsg>`；0x0106→progress map；0x0107→t0 map（键=instance_id）；0x0201→`deque<ExecutionReport>` 上限 1024（超出丢最旧，计数 `dropped_fills()`）；0x0206→`clear()`+`resyncing_=true`；0x0207→`resyncing_=false, last_resync_count_=record_count`；查询口：`const ParentStateMsg* parent_state(uint64_t id) const; const ProgressSnapshotMsg* progress(uint64_t id) const; const T0EventMsg* t0_event(uint64_t id) const; size_t fill_count() const; const ExecutionReport* fill_at(size_t i) const; bool resyncing() const; void clear();`
  - `struct QueryGwConfig { MemoryType type = MemoryType::Shared; std::string topic_suffix; Timing timing; };`
  - `class QueryGwApp;`：`int init(const QueryGwConfig&);`（`subscribe_retry` fanout，copy 模式；Thread 模式 `attach_fanout(void*)`）；`int step(uint64_t now_mono_ns);`——排空 fanout → 致命码上抛；`take_boot_changed()` → **重订阅 + `replica_.clear()`**（锚 §2.5：副本依据 RESYNC 标记重建，清空在先）；每帧交 `replica_.on_frame`；观测口：`silent(now)/holes()/trade_boot_id()/replica()`

- [ ] **Step 1: 写失败测试**

Thread 模式：trade 侧直接用 `Pulisher` 手推 fanout 帧（绕过 TradeGwApp，本任务只测 query 侧）→ init/attach → 推 0x0105(两个 parent)+0x0106+0x0201 → step → `parent_state(id)` 字段相等、`fill_count()==1`；推 0x0206 → step → `resyncing()` true 且 map 清空；推 0x0207(count=2) → `resyncing()` false；heartbeat(boot A) 后 heartbeat(boot B) → step → 重订阅发生（fanout 订阅端 `boot_id()==B`）且副本为空。

- [ ] **Step 2: 运行验证失败**

Run: `cmake --build ./modules/gateway/build && ctest --test-dir ./modules/gateway/build -R query_gw`
Expected: FAIL

- [ ] **Step 3: 实现**

ReplicaStore 纯内存、无锁（单消费线程串行 on_frame）；map 用 `std::unordered_map`。中文 why 注释标锚 §2.5/裁决 5。

- [ ] **Step 4: 运行验证通过**

Run: 同 Step 2。Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add ./modules/gateway/query_gateway ./modules/gateway/tests
git commit -m "feat: add query_gateway replica store and app"
```

### Task 6: 两个进程 main + 可执行目标 + README

**Files:**
- Create: `modules/gateway/trade_gateway/main.cpp`
- Create: `modules/gateway/query_gateway/main.cpp`
- Create: `modules/gateway/README.md`
- Modify: `modules/gateway/CMakeLists.txt`（两个 add_executable + 各自 `--self-check` 冒烟注册）

**Interfaces:**
- Consumes: Task 4/5 的 App 类；`std::atomic<bool>` + `signal(SIGINT/SIGTERM)`
- Produces: 可执行文件 `lumin-trade-gw` / `lumin-query-gw`（运维文档命名口径）；main 流程：`--help` 打印 topic/参数并退出 0；`--self-check`：`init(Shared, topic_suffix="--pid-<pid>")` + `step` ×N + 正常退出（add_test 冒烟）；默认模式：固定 topic（锚 §2.4，无后缀）+ 无限循环 `step(get_ns_monotonic())` + `sleep_for(1ms)`，SIGINT/SIGTERM → 优雅停（日志留痕退出）；启动脚本默认顺序为 trade-manager→行情网关→策略引擎→trade_gateway→query_gateway，main 内不实现跨进程等待，依赖 subscribe_retry；日志用 `flux-log`（骨架历史版本曾使用 `fprintf`，现实现已统一）。
- README.md：gateway 树定位（双进程拆分，指向框架 §1.2/锚 §1.1）、目录结构、构建命令（`cmake -S modules/gateway -B modules/gateway/build && ...`）、通道接线表（哪个进程建/订哪个 topic）、骨架边界（业务钩子清单 + 后续计划指向）

- [ ] **Step 1: 实现 main ×2 + CMake 目标 + README**

（本任务无独立单测——App 逻辑已由 T4/T5 测试覆盖，main 只做接线；冒烟测试即验收）

- [ ] **Step 2: 构建并跑冒烟**

Run: `cmake --build ./modules/gateway/build && ctest --test-dir ./modules/gateway/build --output-on-failure`
Expected: 全部 PASS（含新 self-check×2 与既有测试）

- [ ] **Step 3: Commit**

```bash
git add ./modules/gateway
git commit -m "feat: add trade/query gateway process mains and smoke checks"
```

### Task 7: 双进程端到端集成测试（Thread 模式全链路）

**Files:**
- Create: `modules/gateway/tests/test_e2e_dual_gateway.cc`
- Modify: `modules/gateway/tests/CMakeLists.txt`（注册）

**Interfaces:**
- Consumes: TradeGwApp/QueryGwApp 全部观测口；模拟引擎 = `SpscPublisher`（eng.evt）+ `SpscSubscriber`（reports，用 `TradeGwApp::reports_shm()` attach）；模拟行情 = `Pulisher`（md.snapshot）
- Produces: 证明框架 V1.3 §1.1 拓扑与锚 §2.5 恢复协议在骨架上成立：引擎 → trade_gateway →（reports / fanout）→ query_gateway 副本

- [ ] **Step 1: 写测试（直接写完整用例，本任务无实现步骤）**

场景（Timing 全部注入小值：heartbeat 50ms / silence 150ms）：
1. **投影链路**：引擎推 heartbeat(boot A) → 0x0105(parent 100) → 0x0106 → 双 App 交替 step 各若干次 → query 副本 `parent_state(100)` 非空且字段与引擎原帧一致；reports 侧模拟引擎收到 heartbeat 心跳（trade 侧保活）
2. **seq/src_id 语义**（Review Focus 4）：fanout 订阅端逐帧校验——引擎源帧 src_id==1 且 fanout seq 单调无空洞；网关自产帧（RESYNC/心跳）src_id==0
3. **引擎重启**：新 heartbeat(boot B) → step → reports + fanout 各收到 RESYNC 对 → query 副本被清空后 `resyncing()` 归 false
4. **静默告警**：停止推帧、sleep 过 silence 阈值 → `md_silent()`/`silent()` 为 true（各一次）
5. **订阅等待生产者**（Review Focus 2）：先构造 QueryGwApp 对尚不存在的 fanout `subscribe_retry`（Shared 模式、pid 后缀 topic、retry 20ms），期间另一线程创建 trade 侧通道 → 最终收到首帧

- [ ] **Step 2: 运行验证**

Run: `cmake --build ./modules/gateway/build && ctest --test-dir ./modules/gateway/build -R e2e --output-on-failure`
Expected: PASS

- [ ] **Step 3: 全量回归 + clang-format**

Run: `clang-format -i ./modules/gateway/common/*.h ./modules/gateway/trade_gateway/*.h ./modules/gateway/query_gateway/*.h ./modules/gateway/tests/*.cc ./modules/gateway/trade_gateway/main.cpp ./modules/gateway/query_gateway/main.cpp && cmake --build ./modules/gateway/build && ctest --test-dir ./modules/gateway/build --output-on-failure`
Expected: 全部 PASS（含 comm 模块口径的 format 后零回归）

- [ ] **Step 4: Commit**

```bash
git add ./modules/gateway
git commit -m "feat: add dual-gateway end-to-end integration test"
```

---

## Self-Review 记录

- **Spec 覆盖（锚 §2.5 全协议项）**：生产者建通道/消费者重试→T1/T3；陈旧 shm 判活+unlink 重建+双实例保护→T2；首帧 magic/version 致命→T3；心跳 1s/静默 3s/boot_id 变化重订阅→T2/T3/T4/T5；引擎重启 RESYNC 对（骨架空对，裁决 2）→T4；query_gateway 重订阅+副本重建→T5/T7。**不在本计划**（后续计划）：gRPC（§5.2）、Redis 配置与状态镜像（§6）、风控闸/账本/回报路由业务（框架 §2.2）、md 订阅集/位图过滤（§3.3）、RESYNC 全量补发（账本数据）、p99 压测（§9 要点 7）。
- **类型一致**：Timing 结构 T2 定义、T3/T4/T5 消费；Frame/PopMode T3 定义、T4/T5/T7 消费；App 观测口命名 T4/T5 与 T7 测试引用一致；FramePublisher 模板两实例化（Spsc/Spsc 与 Pulisher/Subscriber）与 byte_channel 实际类名/签名核验一致（channel.hpp/spsc_channel.hpp/mem_region.hpp/channel_comm.h 实读）。
- **裁决 1 风险核验**：fanout 重编 seq 与锚文档「原帧直发」字面冲突——以 §2.2「seq 通道内单调（生产者维护）」为准（逐通道契约优先），已在裁决 1 写明理由与误判后果；终审时须复核此裁决。
- **比例**：7 任务、每任务 3–5 步，全部只定签名/值/测试名，无函数体转写。
