# Journal 与恢复

## 1. 目标

Journal 是网关订单状态和账本变更的顺序事实源。第一阶段采用追加写 WAL 文件，事件成功写入并 `fsync` 后才向核心确认。

每条记录包含：

```text
magic | version | record_length | journal_seq | event_type |
cl_ord_id | timestamp | payload | checksum
```

payload 使用版本化二进制结构；第一阶段可以使用稳定的内部编码，但必须保留版本字段和校验和。

## 2. 写入原则

以下事件必须先写 Journal，再修改内存状态或发布回报：

- `ORDER_ACCEPTED`；
- `ORDER_SENT`；
- `ORDER_ACKED`；
- `ORDER_REJECTED`；
- `FILL_RECEIVED`；
- `CANCEL_REQUESTED`；
- `CANCELLED`；
- `CANCEL_REJECTED`；
- `ACCOUNT_FREEZE`、`ACCOUNT_RELEASE`、`ACCOUNT_FILL`。

同一核心线程中，Journal 顺序就是状态迁移顺序。写入失败时停止接收新请求并进入只读故障状态。

## 3. 启动恢复

启动流程：

1. 顺序扫描 Journal；
2. 校验 magic、长度、版本和 checksum；
3. 遇到尾部不完整记录时截断到最后一条完整记录；
4. 按 `journal_seq` 重放订单、幂等表、账本和 ClOrdID 分配器；
5. 检查未终态订单；
6. MockAdapter 恢复为可用后，将未决订单标记为 `RECOVERY_REVIEW`，第一阶段不自动重发；
7. 恢复完成后开放新请求。

ClOrdID 序列必须从重放结果继续，不能因为进程重启而归零。

## 4. 账本恢复

第一阶段账本只维护最小集合：

- 可用现金；
- 冻结现金；
- 持仓总量；
- 可卖数量；
- 在途订单冻结。

成交释放相应冻结并增加持仓，撤单释放剩余冻结。恢复后的账本必须与 Journal 中的订单终态和成交累计量一致；不一致时网关拒绝进入交易态并报告恢复错误。
