# gRPC TLS 配置

`trade-manager` 提供交易命令和历史查询 gRPC；`query_gateway` 提供只读回报订阅和成交查询 gRPC。`trade_gateway`、`strategy_engine`、`t0_strategy` 和 `market_data` 继续通过 Shared byte_channel 通信。

## 本机开发

默认地址为 `127.0.0.1:55052` 和 `127.0.0.1:55054`。回环地址允许明文连接，现有 `scripts/run_process_smoke.sh` 与启动脚本可继续使用。客户端的无协议地址按 `http://` 处理；跨主机必须显式使用 `https://`。

## 服务端

在 `config/trade_manager.toml` 或 `config/query_gateway.toml` 的顶层设置以下字段，放在 `[timing]` 之前：

```toml
grpc_addr = "0.0.0.0:55052"
grpc_tls_cert_file = "/etc/lumin/tls/server.crt"
grpc_tls_key_file = "/etc/lumin/tls/server.key"
grpc_tls_client_ca_file = "/etc/lumin/tls/client-ca.crt"
grpc_tls_require_client_cert = true
```

查询网关使用对应的监听端口及证书。证书文件使用 PEM 格式，可包含证书链。证书和私钥必须成对配置；启用客户端证书强制验证时，还必须配置签发客户端证书的 CA。只需服务端 TLS 时，可省略客户端 CA，并将 `grpc_tls_require_client_cert` 设为 `false`。

非回环监听必须同时配置 TLS 和服务 token；缺少任一项会拒绝启动。token 可以通过 `grpc_token` 配置，也可由环境变量覆盖：

| 进程 | 环境变量 |
|---|---|
| trade-manager | `LUMIN_TRADE_MANAGER_GRPC_TOKEN` |
| query_gateway | `LUMIN_QUERY_GATEWAY_GRPC_TOKEN` |

客户端通过 `x-lumin-service-token` 元数据发送 token。双向 TLS 与此鉴权同时生效。

## BFF 客户端

在 `config/trade_backend.toml` 配置：

```toml
trade_manager_grpc_addr = "https://trade-manager.example:55052"
trade_manager_grpc_tls_ca_file = "/etc/lumin/tls/server-ca.crt"
trade_manager_grpc_tls_cert_file = "/etc/lumin/tls/trade-backend.crt"
trade_manager_grpc_tls_key_file = "/etc/lumin/tls/trade-backend.key"

query_gateway_grpc_addr = "https://query-gateway.example:55054"
query_gateway_grpc_tls_ca_file = "/etc/lumin/tls/server-ca.crt"
query_gateway_grpc_tls_cert_file = "/etc/lumin/tls/trade-backend.crt"
query_gateway_grpc_tls_key_file = "/etc/lumin/tls/trade-backend.key"
```

连接域名必须匹配服务端证书。CA 配置可省略，此时使用 Node.js 默认信任根；客户端证书和私钥仅在需要双向 TLS 时配置，且必须成对提供。客户端始终验证服务端证书。向明文地址配置 TLS 文件、使用不完整的证书配置或连接远程明文地址都会报错。

BFF 的 `trade_manager_grpc_token` 和 `query_gateway_grpc_token` 分别由 `TRADE_MANAGER_GRPC_TOKEN`、`QUERY_GATEWAY_GRPC_TOKEN` 环境变量覆盖，值应与对应服务端一致。命令请求、历史查询和回报流共用相同的 TLS 配置。

C++ 服务端按当前工作目录解析相对证书路径，仓库启动脚本会先切换到仓库根目录；BFF 按仓库根目录解析相对路径。部署配置建议使用绝对路径。

## 连接错误与验证

客户端同时检查初始响应头和尾部元数据中的 `grpc-status`，鉴权拒绝会明确报告错误。回报订阅失败后采用指数退避重连，默认从 500 毫秒增加至最多 30 秒，收到有效回报后重置；相同错误只记录一次，恢复后再次失败会重新记录。

```bash
cd modules/portal/backend/trade-backend
pnpm test
pnpm typecheck
```

测试包含 TLS 客户端连接、双向证书验证、不受信任证书拒绝、鉴权错误解析和重连退避。`modules/comm_base/tomlplusplus/tests/fixtures/tls/` 内的证书与私钥仅供自动测试使用。
