# toml++

[toml++](https://github.com/marzer/tomlplusplus) v3.4.0 的本地副本，header-only，MIT 许可证见 `LICENSE`。

只保留 `include/`，上游的测试、文档和单文件合并版没有带进来。解析 TOML 1.0，要求 C++17。

```cpp
#include "lumin/config/env.hpp"

const auto config = lumin::config::load_env("config/env.toml");
if (config) {
    // config->data_base、config->redis.host / port / password / database
}
```

`load_env` 用 toml++ 解析文件。文件缺失、TOML 非法，或 `redis_url` 存在但不能解析时返回空；
没有 `redis_url` 时 Redis 使用默认值。直接解析其他文件仍用 `#include <toml++/toml.hpp>`。

CMake：

```cmake
add_subdirectory(modules/comm_base/tomlplusplus)
target_link_libraries(your_target PRIVATE lumin::tomlplusplus)
```

`tomlplusplus::tomlplusplus` 是同一个目标的别名。
