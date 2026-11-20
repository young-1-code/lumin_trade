# modules/comm_base

基础公共组件目录，供 trade-manager、交易网关、策略引擎和其他 C++ 进程复用。

| 组件 | 作用 | 版本/构建 |
|---|---|---|
| `comm/` | lumin 线上通信契约、POD 报文、帧编解码和 ID 登记表 | C++17，`cmake -S modules/comm_base/comm -B /tmp/lumin_comm` |
| `redis_cache/` | Redis 客户端抽象、两级缓存和状态镜像基础设施 | C++17，作为网关子目录依赖 |
| `tomlplusplus/` | TOML 1.0 配置解析（toml++ v3.4.0 本地副本） | header-only，C++17，MIT |
| `byte_channel/` | SPSC/多订阅者字节流和共享内存 IPC | Git 子模块，当前固定到 `b2c795a` |
| `flux-log/` | 异步日志库 | Git 子模块，当前固定到 `eafd749`，C++20 |

`tomlplusplus/` 是直接放进仓库的头文件，不是子模块。它同时提供统一的部署配置读取，
包含路径是 `modules/comm_base/tomlplusplus/include`：

```cpp
#include "lumin/config/env.hpp"  // 读取 config/env.toml 的 data_base / redis_url

const auto config = lumin::config::load_env("config/env.toml");
```

配置测试：

```bash
cmake -S modules/comm_base/tomlplusplus/tests -B /tmp/lumin_config_build
cmake --build /tmp/lumin_config_build -j2
ctest --test-dir /tmp/lumin_config_build --output-on-failure
```

`byte_channel` 和 `flux-log` 使用 Git 子模块管理。首次检出后执行：

```bash
git submodule update --init --recursive
```

`byte_channel` 的头文件由网关和通信契约测试直接引用：

```text
modules/comm_base/byte_channel/core/ipc
modules/comm_base/byte_channel/core
```

`flux-log` 保持独立 CMake 工程，公共头文件位于 `include/flux`，要求 C++20。
交易网关、行情网关和算法拆单进程已经链接该库，进程级诊断统一通过
`flux-log` 输出；通信契约、Redis 缓存和 TOML 配置组件可独立使用 C++17，
T0 策略进程使用 C++20。
其上游实现支持 macOS 和 Linux，构建命令以该子模块 README 为准。

`t0_strategy` 使用 `flux-log` 的 C++20 接口，因此该进程和策略库按 C++20
构建；C++17 口径仅适用于 `comm`、`redis_cache` 和 `tomlplusplus`。

通信契约测试：

```bash
cmake -S modules/comm_base/comm -B /tmp/lumin_comm_build
cmake --build /tmp/lumin_comm_build -j2
ctest --test-dir /tmp/lumin_comm_build --output-on-failure
```
