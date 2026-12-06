# lumin_comm — 通信契约单一事实源

五个基线核心进程（trade-manager / trade_gateway / query_gateway / 策略引擎 / market_data；启用时另加 t0_strategy）之间全部热路径线上消息的契约层。
header-only、C++17、无异常:消费进程以 `-I modules/comm_base` 引 `"comm/xxx.h"` 直接共享,
不产二进制、无链接边界,契约漂移在编译期暴露(`LUMIN_POD_CHECK` 尺寸冻结)。

**设计权威:`docs/specs/architecture/通信数据结构设计.md`**(下称 Spec)。本模块是它的可编译投影:
字段名/顺序/类型逐字抄录,任何「优化性」调整都是违约;实现与文档冲突时以 Spec 为准并回改实现。

## 目录结构

```
modules/comm_base/comm/
├─ id_registry.h                   # §2.3 msg_type 分配表 / src_id / 51xxx 错误码 / §4.2 u64 ID 位布局
├─ snowflake_id.h                  # 母单/子单 64 位 Snowflake 生成器（时间戳/worker/序号）
├─ wire/
│  ├─ msg_header.h                 # §2.2 40B 统一帧头 + CRC32 + encode/decode_frame + seq 空洞
│  ├─ engine_gateway_msgs.h        # §3.1/§3.2 引擎<->网关 13 结构(96B 子单/124B 回报/200B EntityCtrl...)
│  ├─ md_msgs.h                    # §3.3 行情扇出 4 结构(L1 快照/信号/通道状态)
│  └─ pod_check.h                  # §1.3 POD + 尺寸冻结编译期断言宏
├─ codec/                          # §1.3 定点/标的代码/signal_id/时间戳(C++/Python 对拍)
│  ├─ fixed_point.h  ├─ symbol.h  ├─ signal_id.h  ├─ time.h
│  └─ lumin_codec.py               # Python 侧同源实现(测试要点 4 对拍)
├─ proto/
│  └─ trading.proto                # §5.2 BFF ↔ trade-manager/query_gateway gRPC 契约
└─ tests/                          # 契约回归 + byte_channel 进程内往返集成
```

config_schema 仍属 Spec §6；`trading.proto` 的订单命令和历史查询由 `trade-manager`
承载，实时查询与 ReportStream 由 `query_gateway` 承载。交易路径的
`trade_gateway` 不实现 gRPC，只消费 trade-manager 投递的 byte_channel 命令。
C++ 服务在检测到 grpc++/protoc 时自动生成绑定。

## 构建与测试

```bash
cmake -S modules/comm_base/comm -B modules/comm_base/comm/build
cmake --build modules/comm_base/comm/build
ctest --test-dir modules/comm_base/comm/build --output-on-failure
```

依赖:仅 C++17 标准库。`test_channel_roundtrip` 额外引用工作区只读依赖
`modules/comm_base/byte_channel`(独立仓库),证明帧协议建在 SPSC 字节流之上成立;
该测试的 include 路径经 `tests/CMakeLists.txt` 指向 `../../../comm_base/byte_channel`,
在缺少该目录的检出里会编译失败——这是有意的:传输层契约必须有集成证明。

## 演化规则(一句话)

线上结构**只增不改不删**:新字段从 reserved 划出、`version+1`、双版本过渡;
msg_type/错误码等登记表只顺延不复用;一切变更走架构评审后合入(Spec §1.4/§8)。
