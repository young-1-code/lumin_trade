# MockAdapter 与回报模型

## 1. 适配器接口

```cpp
class ITradingAdapter {
public:
  virtual ~ITradingAdapter() = default;
  virtual void start() = 0;
  virtual void stop() = 0;
  virtual AdapterState state() const = 0;
  virtual SendResult place(const OrderRequest& request,
                           uint64_t cl_ord_id) = 0;
  virtual SendResult cancel(uint64_t cl_ord_id) = 0;
  virtual void set_report_sink(ReportSink sink) = 0;
};
```

适配器发送结果只表示“请求是否提交给适配器”，最终接受、拒绝、成交和撤单结果都必须通过回报事件返回。

## 2. MockAdapter 行为

MockAdapter 提供可编程行为：

- `ack`: 接受委托并返回 Ack；
- `reject`: 返回废单；
- `partial_fill`: 先 Ack，再返回一笔或多笔成交；
- `fill`: 直接完整成交；
- `cancel`: 返回撤单成功或撤单拒绝；
- `duplicate_report`: 重复发送指定回报；
- `out_of_order`: 按指定顺序发送回报；
- `disconnect`: 模拟适配器断连。

测试中应能控制回报是同步返回还是延迟返回，以验证核心不依赖回调时序。

## 3. 适配器会话

每次启动或重连产生新的 `adapter_session`。回报序号在会话内单调递增，Redis 状态镜像记录最后处理的会话和序号。重连不会重置网关物理 ClOrdID 序列；业务 `client_order_id` 由上游 Snowflake 生成并在回报中原样透传。

第一阶段的断连策略：

- 已经写入 Redis 且尚未确认发送结果的委托保留为 `未报`；
- 新委托返回 `ADAPTER_UNAVAILABLE`；
- 恢复连接后由恢复策略决定是否重试，默认不自动重发，避免重复下单；
- 需要重试的请求必须带明确的重试标记并经过幂等校验。
