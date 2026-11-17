# lumin Web 交易终端首版 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 在 `modules/portal/frontend/trade-web/` 交付一个可运行、可测试的 React SPA，实现产品文档定义的三大交易页（普通委托 / 算法拆单 / T0）、公共壳层、消息中心与设置页；后端未就绪，全部数据由可替换的内存 Mock 层（REST + WS）驱动。

**Architecture:** 页面按路由懒加载；业务逻辑沉到 `features/*`，页面只做装配；服务端数据走 TanStack Query，行情热路径绕过 React 用 10Hz 合帧的外部 store，会话/UI 状态用 Zustand。`api/` 定义与 BFF 一致的 `RestApi` 接口，`ws/` 实现文档第 5 章的 seq 去重、空洞重同步、指数退避重连与 lastSeq 差量补推；Mock 后端与真实 fetch/WebSocket 实现同一接口，靠 `VITE_API_MODE` 切换。

**Tech Stack:** React 18.3 + TypeScript 5.6 + Vite 5 / Ant Design 5 / AG Grid Community 32 / ECharts 5（SVG renderer）/ TanStack Query 5 / Zustand 4 / React Router 6 / Vitest 2 + Testing Library。

**Spec:** `docs/specs/portal/web交易终端设计.md`（V1.1）

## Global Constraints

- 技术栈固定：React 18 + TypeScript + Vite；Ant Design 5；AG Grid Community；ECharts；TanStack Query；Zustand。不引入 UI 框架替换件。
- 路由固定：`/login`、`/order?biz=spot|margin|future`、`/algo?tab=list|create`、`/t0`、`/messages`、`/settings`；`/` 重定向 `/order`。
- 布局尺寸：顶栏 56px、左栏 224px（可折叠）、右栏 280px、底部状态栏 28px。
- REST 前缀 `/api/v1`，统一信封 `{code, message, data}`；数值以字符串传输（int64 万分之一、比例 ppm），前端不得用 float 做金额运算。
- 错误码分段：`1xxxx` 前置/参数、`2xxxx` 柜台拒绝、`3xxxx` 风控拦截（`31xxx` 资金闸、`32xxx` 价格闸、`33xxx` 数量闸、`34xxx` 频率闸、`35xxx` 名单闸、`36xxx` 级联闸、`37xxx` 盘中监控、`38xxx` 预占额度、`39xxx` 急停/禁开仓）、`4xxxx` 权限、`5xxxx` 系统异常（`51xxx` 通信层）。
- 变更类请求带 `Idempotency-Key`；同一草稿提交期间按钮必须禁用。
- WS 信封：`{seq, topic, type, ts, data}`；topic：`quote:{code}`、`orders:{acct}`、`parent:{id}`、`t0:{id}`、`risk:{acct}`、`account:{acct}`；seq 连接内单调；重连携带每 topic `lastSeq`；30s ping/pong；静默 45s 判死；重连退避 ≤3s。
- 中文交易配色：涨/买=红，跌/卖=绿。
- 本计划只做前端（`modules/portal/frontend/trade-web/`），不实现 BFF、不修改 `docs/specs/**`、`src/**`、`docs/**`。
- 测试命令：`npm test`（Vitest run）；构建命令：`npm run build`。

## Review Focus

- 定点数超过 JS 安全整数（`"9007199254740993"`）时，价格/金额/数量的格式化与回填仍逐位精确，不得出现 `...992` 之类的浮点尾差。
- WS 重连期间同一 topic 连续收到旧 seq（回放交叠）时，不重复插入委托/成交，也不跳过未见的 seq。
- 非法状态迁移（对 `FINISHED` 母单下发 `pause`）在 UI 上不可触发，且服务端返回 `40003` 时以可读方式呈现而非静默。
- 下单按钮连点、回车重复提交时只产生一笔委托（同一 Idempotency-Key，pending 期间禁用）。
- 行情高频推送（>100 次/秒）时渲染频率被压到 10Hz、store 只保留最新值，订阅取消后不再增长。

---

## File Structure

```
modules/portal/frontend/trade-web/
  package.json  tsconfig.json  tsconfig.node.json  vite.config.ts  vitest.config.ts
  index.html  .gitignore  README.md
  src/main.tsx                      # ReactDOM + Providers
  src/App.tsx                       # RouterProvider + 全局桥接
  src/router.tsx                    # 路由与懒加载
  src/styles/global.css             # 布局尺寸/交易配色/AG Grid 主题
  src/test/setup.ts                 # jest-dom、ResizeObserver/matchMedia polyfill
  src/test/render.tsx               # renderWithProviders（QueryClient+MemoryRouter）
  src/shared/types.ts               # 领域类型（Order/ParentOrder/T0Instance/...）
  src/shared/fixedpoint.ts          # BigInt 定点换算与展示
  src/shared/format.ts              # 数量/百分比/时间/涨跌格式
  src/shared/errors.ts              # 错误码分类与企业可读文案
  src/shared/constants.ts           # 导航、状态映射、业务枚举文案、路由常量
  src/api/client.ts                 # RestApi 接口、ApiError、Idempotency-Key
  src/api/mockBackend.ts            # 内存数据 + 状态机 + 事件源（singleton/reset）
  src/api/index.ts                  # api 单例（按 VITE_API_MODE 选择 mock/real）
  src/api/real.ts                   # fetch 实现（BFF 就绪后启用）
  src/api/hooks.ts                  # TanStack Query hooks
  src/ws/types.ts                   # Envelope、WsTransport、连接状态
  src/ws/seqTracker.ts              # 去重/空洞检测/lastSeq
  src/ws/backoff.ts                 # 指数退避
  src/ws/client.ts                  # 连接生命周期、订阅、ping/静默、resync
  src/ws/mockTransport.ts           # 与 mockBackend 事件源对接的 transport
  src/ws/realTransport.ts           # 浏览器 WebSocket transport
  src/ws/useRealtimeBridge.ts       # 订阅→Query cache / quoteStore / 告警
  src/stores/session.ts             # Zustand 会话（user/acct/biz/token）
  src/stores/ui.ts                  # 折叠、连接状态、未读告警、偏好
  src/stores/quoteStore.ts          # 10Hz 合帧外部 store
  src/stores/quoteHooks.ts          # useQuote / useQuoteSelector
  src/components/AppShell.tsx       # 四区布局 + Outlet
  src/components/TopNav.tsx
  src/components/LeftSidebar.tsx
  src/components/RightQuotePanel.tsx
  src/components/StatusBar.tsx
  src/components/DataGrid.tsx       # AG Grid 薄封装（主题/默认列/empty）
  src/components/Chart.tsx          # ECharts 薄封装（svg renderer）
  src/components/ConfirmOrderModal.tsx
  src/pages/LoginPage.tsx
  src/pages/OrderPage.tsx
  src/pages/AlgoPage.tsx
  src/pages/T0Page.tsx
  src/pages/MessagesPage.tsx
  src/pages/SettingsPage.tsx
  src/features/order-entry/orderDraft.ts        # 校验/预估金额/请求体
  src/features/order-entry/OrderEntryPanel.tsx
  src/features/order-entry/OrderTabs.tsx        # 六个 Tab 的列定义与网格
  src/features/parent-order/stateMachine.ts     # 状态-动作矩阵
  src/features/parent-order/ParentGrid.tsx
  src/features/parent-order/ParentDrawer.tsx
  src/features/parent-order/ImportWizard.tsx
  src/features/t0/countdown.ts
  src/features/t0/T0Grid.tsx
  src/features/t0/T0Drawer.tsx
  src/features/quote/Watchlist.tsx
  src/features/quote/OrderBook.tsx
  src/features/risk/AlertList.tsx
```

每个实现文件旁边放同名 `*.test.ts(x)`；纯逻辑优先测试，页面测试只断言可交互结果。

---

### Task 1: 脚手架与测试基线

**Files:**
- Create: `modules/portal/frontend/trade-web/package.json`, `modules/portal/frontend/trade-web/index.html`, `modules/portal/frontend/trade-web/tsconfig.json`, `modules/portal/frontend/trade-web/tsconfig.node.json`, `modules/portal/frontend/trade-web/vite.config.ts`, `modules/portal/frontend/trade-web/vitest.config.ts`, `modules/portal/frontend/trade-web/.gitignore`, `modules/portal/frontend/trade-web/README.md`
- Create: `modules/portal/frontend/trade-web/src/main.tsx`, `modules/portal/frontend/trade-web/src/App.tsx`, `modules/portal/frontend/trade-web/src/styles/global.css`
- Create: `modules/portal/frontend/trade-web/src/test/setup.ts`, `modules/portal/frontend/trade-web/src/test/render.tsx`
- Test: `modules/portal/frontend/trade-web/src/App.test.tsx`

**Interfaces:**
- Produces: `renderWithProviders(ui, { route? })` (在 `src/test/render.tsx`)；`App` 默认导出；scripts `dev/build/test/typecheck`。

- [ ] **Step 1: 写失败测试** `src/App.test.tsx`

```tsx
import { screen } from '@testing-library/react';
import { renderWithProviders } from './test/render';
import App from './App';

test('renders login page at /login', () => {
  renderWithProviders(<App />, { route: '/login' });
  expect(screen.getByRole('heading', { name: /登录/ })).toBeInTheDocument();
});
```

- [ ] **Step 2: 安装依赖并运行，确认失败**

Run: `cd modules/portal/frontend/trade-web && npm install && npm test -- src/App.test.tsx`
Expected: FAIL（`App`/登录页尚不存在，或模块解析失败）

- [ ] **Step 3: 写脚手架**

`package.json` 固定：`react@18.3.1`、`react-dom@18.3.1`、`antd@^5.22`、`@ant-design/icons@^5.6`、`react-router-dom@^6.30`、`@tanstack/react-query@^5.62`、`zustand@^4.5`、`ag-grid-community@32.3.7`、`ag-grid-react@32.3.7`、`echarts@^5.5`、`dayjs@^1.11`；dev：`vite@^5.4`、`@vitejs/plugin-react@^4.3`、`typescript@~5.6`、`vitest@^2.1`、`jsdom@^25`、`@testing-library/react@^16.1`、`@testing-library/user-event@^14.5`、`@testing-library/jest-dom@^6.6`、`@types/react@^18.3`、`@types/react-dom@^18.3`。scripts：`dev`、`build`=`tsc -b && vite build`、`preview`、`test`=`vitest run`、`typecheck`=`tsc -b --noEmit`。
`vite.config.ts` 配 `@`→`src` 别名与 `server.port=5173`；`vitest.config.ts` 用 `environment:'jsdom'`、`setupFiles:['./src/test/setup.ts']`、`globals:true`、相同的 `@` 别名。
`src/test/setup.ts` 引入 `@testing-library/jest-dom/vitest`，为 `ResizeObserver`、`matchMedia` 提供最小 polyfill。
`src/main.tsx` 挂载 `<App />`；`src/App.tsx` 暂时只渲染 `src/pages/LoginPage.tsx` 的占位标题「登录」。
`src/styles/global.css` 定义布局尺寸变量与红涨绿跌变量。

- [ ] **Step 4: 运行测试确认通过**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/App.test.tsx`
Expected: PASS 1/1

- [ ] **Step 5: 提交**

```bash
git add modules/portal/frontend/trade-web && git commit -m "feat(web): scaffold Vite React app with test baseline"
```

---

### Task 2: 定点数、错误码与领域类型

**Files:**
- Create: `modules/portal/frontend/trade-web/src/shared/types.ts`, `modules/portal/frontend/trade-web/src/shared/fixedpoint.ts`, `modules/portal/frontend/trade-web/src/shared/format.ts`, `modules/portal/frontend/trade-web/src/shared/errors.ts`, `modules/portal/frontend/trade-web/src/shared/constants.ts`
- Test: `modules/portal/frontend/trade-web/src/shared/fixedpoint.test.ts`, `modules/portal/frontend/trade-web/src/shared/errors.test.ts`, `modules/portal/frontend/trade-web/src/shared/format.test.ts`

**Interfaces:**
- Produces:
  - `type BizType = 'spot'|'margin'|'future'`; `type Side='buy'|'sell'`; `type OrderStatus='pending'|'submitted'|'partial'|'filled'|'cancelled'|'rejected'`; `type OrderType='limit'|'counterparty'|'queue'|'market'`。
  - `Order`, `Fill`, `Position`, `Funds`, `MarginDebt`, `ParentOrder`, `ChildOrder`, `T0Instance`, `RiskAlert`, `Account`, `CodeInfo`, `Envelope<T>`（均从 `shared/types.ts` 导出）。
  - `formatPrice(raw: string): string`、`formatMoney(raw: string): string`、`formatQty(n: number): string`、`formatPpm(ppm: number): string`、`parseUserPrice(input: string): string | null`、`estimateAmount(priceRaw: string, qty: number): string | null`。
  - `categorizeError(code: number): 'param'|'counterparty'|'risk'|'permission'|'system'`、`riskGateName(code: number): string | null`、`describeError(code: number, message?: string): {title:string; detail:string}`。
  - `ORDER_STATUS_TEXT`, `BIZ_TEXT`, `SIDE_TEXT`, `PARENT_STATUS_TEXT`, `T0_STATUS_TEXT` 常量映射。

- [ ] **Step 1: 写失败测试**

`fixedpoint.test.ts` 至少覆盖：

```ts
export {}; // 测试文件
test('formats price without float rounding', () => {
  expect(formatPrice('16880000')).toBe('1688.00');
  expect(formatPrice('16881234')).toBe('1688.1234');
  expect(formatPrice('9007199254740993')).toBe('900719925474.0993');
});
test('parses user price exactly into 1e-4 units', () => {
  expect(parseUserPrice('1688')).toBe('16880000');
  expect(parseUserPrice('1688.12')).toBe('16881200');
  expect(parseUserPrice('0.0001')).toBe('1');
  expect(parseUserPrice('1.23456')).toBeNull();      // 超过 4 位
  expect(parseUserPrice('abc')).toBeNull();
  expect(parseUserPrice('-1')).toBeNull();
});
test('estimates amount in 1e-4 units', () => {
  expect(estimateAmount('16880000', 100)).toBe('168800000000');
});
```

`errors.test.ts`：`categorizeError(10001)==='param'`、`20001`→`counterparty`、`31001`/`39001`→`risk`、`40003`→`permission`、`51005`→`system`；`riskGateName(33001)==='数量闸'`；`describeError(51005).detail` 含「序列空洞」。

`format.test.ts`：`formatPpm(12345)==='+1.2345%'`、`formatPpm(-500)==='-0.05%'`、`formatQty(1234567)==='1,234,567'`。

- [ ] **Step 2: 运行确认失败**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/shared`
Expected: FAIL（函数未定义）

- [ ] **Step 3: 实现**

`fixedpoint.ts` 用 `BigInt` 做十进制移位，禁止 `parseFloat`。`parseUserPrice` 正则 `^\d+(\.\d{1,4})?$`，右补零到 4 位小数。`formatPrice` 保留至少 2 位、最多 4 位小数并加千分位；`formatMoney` 同 scale=4 但固定 2 位小数。`errors.ts` 按 `Math.floor(code/10000)` 分类，`31xxx..39xxx` 用表返回闸门名；`51001..51006` 给通信层专属文案。

- [ ] **Step 4: 运行确认通过**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/shared`
Expected: PASS（全部）

- [ ] **Step 5: 提交**

```bash
git add modules/portal/frontend/trade-web/src/shared && git commit -m "feat(web): add fixed-point math, error taxonomy and domain types"
```

---

### Task 3: REST 接口与内存 Mock 后端

**Files:**
- Create: `modules/portal/frontend/trade-web/src/api/client.ts`, `modules/portal/frontend/trade-web/src/api/mockBackend.ts`, `modules/portal/frontend/trade-web/src/api/index.ts`, `modules/portal/frontend/trade-web/src/api/real.ts`
- Test: `modules/portal/frontend/trade-web/src/api/mockBackend.test.ts`

**Interfaces:**
- Produces:
  - `interface RestApi`（方法名与文档 §7.2 一一对应）：`login`, `logout`, `boot`, `quotes`, `placeOrder`, `cancelOrder`, `cancelBatch`, `listOrders`, `listFills`, `positions`, `listParents`, `getParent`, `createParent`, `parentAction`, `listInstances`, `getInstance`, `instanceAction`, `listRiskAlerts`, `listAuditLogs`。
  - `class ApiError extends Error { code: number; }`。
  - `createMockBackend()` 返回 `{ api: RestApi; events: EventSource; reset(): void; tickQuotes(): void }`；`EventSource` 具备 `subscribe(listener: (topic:string, payload:unknown)=>void): () => void`。
  - `export const api: RestApi`、`export const eventSource`（单例）。
- Consumes: Task 2 的类型与定点工具。

- [ ] **Step 1: 写失败测试** `mockBackend.test.ts`

```ts
test('places order, appears in today list and emits orders topic', async () => {
  const be = createMockBackend();
  const seen: string[] = [];
  be.events.subscribe((topic) => seen.push(topic));
  const order = await be.api.placeOrder({ acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy', orderType: 'limit', price: '16880000', quantity: 100 });
  expect(order.status).toBe('submitted');
  const list = await be.api.listOrders({ date: 'today', acctId: 'A1001' });
  expect(list.some((o) => o.orderId === order.orderId)).toBe(true);
  expect(seen).toContain('orders:A1001');
});
test('cancel moves order to cancelled and rejects unknown id with 20002', async () => {
  const be = createMockBackend();
  const o = await be.api.placeOrder({ acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy', orderType: 'limit', price: '16880000', quantity: 100 });
  await be.api.cancelOrder(o.orderId);
  expect((await be.api.listOrders({ date: 'today', acctId: 'A1001' })).find((x) => x.orderId === o.orderId)?.status).toBe('cancelled');
  await expect(be.api.cancelOrder('missing')).rejects.toMatchObject({ code: 20002 });
});
test('rejects illegal parent transition with 40003', async () => {
  const be = createMockBackend();
  const [p] = await be.api.listParents({});
  await be.api.parentAction(p.parentId, 'stop');
  await expect(be.api.parentAction(p.parentId, 'resume')).rejects.toMatchObject({ code: 40003 });
});
test('boot aggregates account, codes, watchlist and today orders', async () => {
  const be = createMockBackend();
  const boot = await be.api.boot();
  expect(boot.accounts.length).toBeGreaterThan(0);
  expect(boot.codes.some((c) => c.code === '600519')).toBe(true);
  expect(Array.isArray(boot.orders)).toBe(true);
});
```

- [ ] **Step 2: 运行确认失败**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/api/mockBackend.test.ts`
Expected: FAIL（`createMockBackend` 未定义）

- [ ] **Step 3: 实现**

`mockBackend` 内置：3 个账户（A1001/A1002/A1003）、12 个代码（含 600519、000001、IF2412）、自选、种子委托/成交/持仓/资金/母单（四种状态各一）/T0 实例（三种状态）/告警（D0/D1/D2/D5）。所有金额/价格字段用定点字符串；持仓与资金由种子数据固定，下单/成交只更新委托列表与母单/T0 进度。`parentAction` 用 Task 8 将实现的矩阵在 Mock 内先行内联（`PENDING: start|stop`、`RUNNING: pause|stop|amend`、`PAUSED: resume|stop|amend`），非法抛 `ApiError(40003,'非法状态迁移')`。每次写操作向 `events` 发对应 topic。`real.ts` 用 `fetch` 实现同一接口：拼接 `API_BASE + '/api/v1'`，解包 `{code,message,data}`，非 0 抛 `ApiError`，写方法生成 `crypto.randomUUID()` 作为 `Idempotency-Key`。

- [ ] **Step 4: 运行确认通过**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/api/mockBackend.test.ts`
Expected: PASS

- [ ] **Step 5: 提交**

```bash
git add modules/portal/frontend/trade-web/src/api && git commit -m "feat(web): add REST contract and in-memory mock backend"
```

---

### Task 4: WebSocket 协议层（去重/空洞/重连）

**Files:**
- Create: `modules/portal/frontend/trade-web/src/ws/types.ts`, `modules/portal/frontend/trade-web/src/ws/seqTracker.ts`, `modules/portal/frontend/trade-web/src/ws/backoff.ts`, `modules/portal/frontend/trade-web/src/ws/client.ts`, `modules/portal/frontend/trade-web/src/ws/mockTransport.ts`, `modules/portal/frontend/trade-web/src/ws/realTransport.ts`
- Test: `modules/portal/frontend/trade-web/src/ws/seqTracker.test.ts`, `modules/portal/frontend/trade-web/src/ws/backoff.test.ts`, `modules/portal/frontend/trade-web/src/ws/client.test.ts`

**Interfaces:**
- Produces:
  - `Envelope<T>`：`{seq:number; topic:string; type:'snapshot'|'update'|'event'|'ack'|'error'; ts:number; data:T}`。
  - `class SeqTracker { accept(env): 'ok'|'duplicate'|'gap'; lastSeq(topic): number; reset(topic?, seq?): void }`。
  - `nextBackoff(attempt: number): number` → 500,1000,2000,3000,3000...
  - `class WsClient`：`constructor(opts:{ transport: WsTransport; now?(): number; setTimeout?; clearTimeout?; onEnvelope?(env):void; onState?(s):void; onResync?(topic,lastSeq):void })`；方法 `connect()`, `close()`, `subscribe(topic)`, `unsubscribe(topic)`, `getState(): 'idle'|'connecting'|'open'|'closed'`。
  - `WsTransport`：`{ connect(); send(data: unknown); close(); onOpen(cb); onMessage(cb:(e:Envelope)=>void); onClose(cb) }`。
  - `mockTransport(eventSource)`、`realTransport(url, tokenProvider)`。
- Consumes: Task 2 的 `Envelope` 类型（`ws/types.ts` 重新导出）。

- [ ] **Step 1: 写失败测试**

`seqTracker.test.ts`：同 topic seq 1,2,3 → `ok`；重复 2 → `duplicate`；1,2,5 → 第 3 个 `gap` 且 `lastSeq` 仍为 2；`snapshot` 类型 seq 100 → 重置到 100。
`backoff.test.ts`：`[0,1,2,3,8].map(nextBackoff)` → `[500,1000,2000,3000,3000]`。
`client.test.ts`（fake timers + 手写 FakeTransport）：
1. `connect()` 后 open，`subscribe('quote:600519')` 发出的首帧为 `{op:'subscribe', topic, lastSeq:0}`；
2. 收到 seq 1、1、3 → `onEnvelope` 只触发 2 次（重复被吞），且 `onResync` 收到 `('quote:600519',1)`；
3. `send` 的 resync 帧为 `{op:'resync', topic, lastSeq:1}`；
4. 静默超过 45s → transport.close 被调用并进入重连；`advanceTimersByTime(500)` 后重新 connect；
5. 每次 open 后发送 `{op:'ping'}`，间隔 30s。

- [ ] **Step 2: 运行确认失败**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/ws`
Expected: FAIL（模块不存在）

- [ ] **Step 3: 实现**

`SeqTracker` 按 topic 存 `lastSeq`；`env.seq <= lastSeq` → duplicate；`env.seq === lastSeq+1` → ok；`>` → gap（不推进 lastSeq）。`type==='snapshot'` 无条件接受并把 lastSeq 设为该 seq。`WsClient` 维护 `open` 标志、每 topic 的 lastSeq、ping 定时器、45s 静默定时器（每次收到帧重置）；close 后按 `nextBackoff(attempt)` 重连，open 后 attempt 归零并重发全部 subscribe（带 lastSeq）。`mockTransport` 把订阅帧转给 `eventSource.subscribe`，并把事件包成递增 seq 的信封；`realTransport` 用浏览器 `WebSocket` 并按文档收发 JSON。

- [ ] **Step 4: 运行确认通过**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/ws`
Expected: PASS

- [ ] **Step 5: 提交**

```bash
git add modules/portal/frontend/trade-web/src/ws && git commit -m "feat(web): add seq-aware WebSocket client with reconnect"
```

---

### Task 5: 状态层（Query、会话、行情 10Hz）

**Files:**
- Create: `modules/portal/frontend/trade-web/src/stores/session.ts`, `modules/portal/frontend/trade-web/src/stores/ui.ts`, `modules/portal/frontend/trade-web/src/stores/quoteStore.ts`, `modules/portal/frontend/trade-web/src/stores/quoteHooks.ts`, `modules/portal/frontend/trade-web/src/api/hooks.ts`
- Test: `modules/portal/frontend/trade-web/src/stores/quoteStore.test.ts`, `modules/portal/frontend/trade-web/src/stores/session.test.ts`

**Interfaces:**
- Produces:
  - `useSessionStore`：`{ user, token, wsToken, acctId, bizType, login(result), logout(), setAcct(id), setBiz(biz) }`；登录态持久化到 `sessionStorage`（key `lumin.session`）。
  - `useUiStore`：`{ leftCollapsed, toggleLeft(), connState, setConnState(s), unreadAlerts, bumpAlerts(), clearAlerts(), prefs, setPrefs(p) }`；prefs 持久化到 `localStorage`（key `lumin.prefs`）。
  - `createQuoteStore(opts?:{flushMs?:number; scheduler?: (fn)=>void})` → `{ apply(code, quote), get(code), subscribe(cb):()=>void, flushNow(), stop() }`；`export const quoteStore`（默认 100ms）。
  - `useQuote(code): Quote | undefined`。
  - Query hooks：`useBoot()`, `useOrders(date)`, `useFills(date)`, `usePositions(acct)`, `useParents(status?)`, `useParent(id)`, `useT0Instances(date)`, `useT0Instance(id)`, `useRiskAlerts(date)`，均为 `useQuery` 包装并带稳定 `queryKey`。

- [ ] **Step 1: 写失败测试**

`quoteStore.test.ts`（fake timers）：

```ts
test('coalesces 100 updates into one notification at 10Hz', () => {
  const s = createQuoteStore({ flushMs: 100 });
  const listener = vi.fn();
  s.subscribe(listener);
  for (let i = 0; i < 100; i++) s.apply('600519', { code: '600519', last: String(10000 + i), changePpm: i, bids: [], asks: [], ts: i });
  expect(listener).not.toHaveBeenCalled();
  vi.advanceTimersByTime(100);
  expect(listener).toHaveBeenCalledTimes(1);
  expect(s.get('600519')?.last).toBe('10099');
  s.stop();
});
test('unsubscribe stops notifications and timers', () => { /* 略 */ });
```

`session.test.ts`：`login` 后 `acctId` 默认取第一个账户、`token` 写入 sessionStorage；`logout` 清空并移除 key；`setBiz('margin')` 改变 `bizType`。

- [ ] **Step 2: 运行确认失败**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/stores`
Expected: FAIL

- [ ] **Step 3: 实现**

`quoteStore` 用 `Map<string, Quote>` 存最新值、`Set<code>` 标记脏、单个 `setInterval(flushMs)` 惰性启动；`flushNow` 通知一次后清空脏集合。Zustand 用 `persist` + `createJSONStorage`；`sessionStorage` 在测试环境的 jsdom 中可用。Query hooks 只做参数→key 与 `api.*` 的映射，`staleTime: 5_000`、`refetchOnWindowFocus: false`。

- [ ] **Step 4: 运行确认通过**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/stores`
Expected: PASS

- [ ] **Step 5: 提交**

```bash
git add modules/portal/frontend/trade-web/src/stores modules/portal/frontend/trade-web/src/api/hooks.ts && git commit -m "feat(web): add session, UI and 10Hz quote stores with query hooks"
```

---

### Task 6: 登录、路由守卫与全局壳层

**Files:**
- Create: `modules/portal/frontend/trade-web/src/router.tsx`, `modules/portal/frontend/trade-web/src/pages/LoginPage.tsx`, `modules/portal/frontend/trade-web/src/components/AppShell.tsx`, `modules/portal/frontend/trade-web/src/components/TopNav.tsx`, `modules/portal/frontend/trade-web/src/components/LeftSidebar.tsx`, `modules/portal/frontend/trade-web/src/components/RightQuotePanel.tsx`, `modules/portal/frontend/trade-web/src/components/StatusBar.tsx`, `modules/portal/frontend/trade-web/src/features/quote/Watchlist.tsx`, `modules/portal/frontend/trade-web/src/features/quote/OrderBook.tsx`, `modules/portal/frontend/trade-web/src/ws/useRealtimeBridge.ts`
- Modify: `modules/portal/frontend/trade-web/src/App.tsx`, `modules/portal/frontend/trade-web/src/main.tsx`, `modules/portal/frontend/trade-web/src/styles/global.css`
- Test: `modules/portal/frontend/trade-web/src/pages/LoginPage.test.tsx`, `modules/portal/frontend/trade-web/src/components/AppShell.test.tsx`

**Interfaces:**
- Produces: `App` 渲染 `RouterProvider`；`RequireAuth` 守卫（无 token → `/login`）；`AppShell` 布局（`data-testid="app-shell"`，含 `top-nav`/`left-sidebar`/`right-quote-panel`/`status-bar`）；`useRealtimeBridge(acctId)` 把行情写入 `quoteStore`、把 `orders:{acct}` 事件写回 `['orders','today',acct]` 缓存、把 `risk:{acct}` 计入未读。
- Consumes: Task 2/3/5 的 store 与 hooks。

- [ ] **Step 1: 写失败测试**

```tsx
test('login with valid credentials navigates to order page', async () => {
  renderWithProviders(<App />, { route: '/login' });
  await userEvent.type(screen.getByLabelText('账号'), 'trader01');
  await userEvent.type(screen.getByLabelText('密码'), 'secret');
  await userEvent.type(screen.getByLabelText('动态验证码'), '123456');
  await userEvent.click(screen.getByRole('button', { name: '登录' }));
  expect(await screen.findByTestId('app-shell')).toBeInTheDocument();
  expect(screen.getByText('普通委托')).toBeInTheDocument();
});
test('guard redirects anonymous user to /login', () => {
  renderWithProviders(<App />, { route: '/order' });
  expect(screen.getByRole('heading', { name: /登录/ })).toBeInTheDocument();
});
test('shell exposes 56px top bar and 28px status bar markers', () => {
  /* 登录后断言 top-nav/status-bar 存在，且状态栏显示「连接中/已连接」 */
});
```

- [ ] **Step 2: 运行确认失败**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/pages/LoginPage.test.tsx src/components/AppShell.test.tsx`
Expected: FAIL

- [ ] **Step 3: 实现**

登录页用 AntD `Form`（账号/密码/动态验证码 6 位数字），提交调用 `api.login` 后写会话并 `navigate('/order')`；错误用 `Alert` 呈现 `describeError`。壳层用 CSS Grid：`56px / 224px 1fr 280px / 28px`，左栏折叠时 64px。顶栏含产品名、账户 Select、三个页面入口（当前高亮）、行情状态灯、告警铃铛与用户菜单。状态栏展示连接状态、市场状态、时钟（每秒）、seq 空洞数（来自 `WsClient` 统计，Mock 下为 0）。`useRealtimeBridge` 用 `useEffect` 创建 `WsClient` + `mockTransport(eventSource)`，订阅 `quote:{watchlist...}`、`orders:{acct}`、`risk:{acct}`，卸载时关闭。

- [ ] **Step 4: 运行确认通过**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/pages/LoginPage.test.tsx src/components/AppShell.test.tsx`
Expected: PASS

- [ ] **Step 5: 提交**

```bash
git add modules/portal/frontend/trade-web && git commit -m "feat(web): add login, guarded routes and terminal shell"
```

---

### Task 7: 普通委托页

**Files:**
- Create: `modules/portal/frontend/trade-web/src/features/order-entry/orderDraft.ts`, `modules/portal/frontend/trade-web/src/features/order-entry/OrderEntryPanel.tsx`, `modules/portal/frontend/trade-web/src/features/order-entry/OrderTabs.tsx`, `modules/portal/frontend/trade-web/src/components/DataGrid.tsx`, `modules/portal/frontend/trade-web/src/components/ConfirmOrderModal.tsx`, `modules/portal/frontend/trade-web/src/pages/OrderPage.tsx`
- Test: `modules/portal/frontend/trade-web/src/features/order-entry/orderDraft.test.ts`, `modules/portal/frontend/trade-web/src/pages/OrderPage.test.tsx`

**Interfaces:**
- Produces:
  - `validateDraft(draft: OrderDraft): Record<string,string>`；`buildPlaceOrderRequest(draft, acctId): PlaceOrderRequest`；`type OrderDraft = { bizType; code; side; orderType; priceInput; quantity; marginType?; futureFlag? }`。
  - `OrderPage` 路由内容：业务 Tab（现货/两融/期货）→ 左下单面板 + 右昨日/Tab 网格；确认弹窗 `ConfirmOrderModal`。
  - `OrderTabs` 六个页签：今日委托、今日成交、可撤单、持仓、资金、两融负债；可撤单支持多选 + 「批量撤单」。
- Consumes: Task 2 的定点/错误工具、Task 3 的 `api`、Task 5 的 query hooks。

- [ ] **Step 1: 写失败测试**

`orderDraft.test.ts`：
- 限价单缺价格 → `{price:'请输入价格'}`；市价单忽略价格；
- 两融单缺 `marginType` → 错误；期货单缺 `futureFlag` → 错误；
- 数量 ≤0 或非整数 → 错误；
- `buildPlaceOrderRequest` 输出 `price` 为 `parseUserPrice` 的定点字符串、`quantity` 为数字、`bizType` 透传。

`OrderPage.test.tsx`：
- 输入代码/价格/数量、点击「买入」→ 弹确认框显示预估金额 → 确认后网格出现一条状态「待报」→ 短暂后变「已报」；
- 连点确认两次只产生一条委托（mock 记录 `placeOrder` 调用次数为 1）；
- 柜台拒绝错误（mock 对代码 `600000` 返回 `20001`）显示红色错误与 hover 文案。

- [ ] **Step 2: 运行确认失败**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/features/order-entry src/pages/OrderPage.test.tsx`
Expected: FAIL

- [ ] **Step 3: 实现**

`OrderEntryPanel`：代码 `AutoComplete`（来自 boot.codes）、买卖 `Radio.Group` 热键 `F1`/`F2`、订单类型 `Select`（限价/对手方最优/本方最优/市价）、价格 `Input`（市价时禁用并显示「市价」）、数量 `InputNumber`、预估金额只读文本。提交先 `validateDraft`，弹 `ConfirmOrderModal`；确认后以 `id`=`temp-${uuid}` 乐观写入 `['orders','today',acct]` 缓存（`status:'pending'`，文案「待报」），调用 `api.placeOrder`，成功后替换为返回委托（`submitted`→「已报」），失败则移除乐观行并用 `message.error` + 行内红色错误展示 `describeError`。`OrderTabs` 用 `DataGrid`（AG Grid Community，`rowSelection:'multiple'`），列定义在文件内以 `colDefs` 常量给出；金额/价格列用 `formatPrice`/`formatMoney`，拒绝状态红字并 `tooltipValueGetter` 返回拒绝原因；「批量撤单」对选中项逐条 `cancelOrder`，失败汇总提示。

- [ ] **Step 4: 运行确认通过**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/features/order-entry src/pages/OrderPage.test.tsx`
Expected: PASS

- [ ] **Step 5: 提交**

```bash
git add modules/portal/frontend/trade-web && git commit -m "feat(web): implement order entry page with optimistic orders and grids"
```

---

### Task 8: 算法拆单页

**Files:**
- Create: `modules/portal/frontend/trade-web/src/features/parent-order/stateMachine.ts`, `modules/portal/frontend/trade-web/src/features/parent-order/ParentGrid.tsx`, `modules/portal/frontend/trade-web/src/features/parent-order/ParentDrawer.tsx`, `modules/portal/frontend/trade-web/src/features/parent-order/ImportWizard.tsx`, `modules/portal/frontend/trade-web/src/components/Chart.tsx`, `modules/portal/frontend/trade-web/src/pages/AlgoPage.tsx`
- Test: `modules/portal/frontend/trade-web/src/features/parent-order/stateMachine.test.ts`, `modules/portal/frontend/trade-web/src/pages/AlgoPage.test.tsx`

**Interfaces:**
- Produces:
  - `type ParentAction='start'|'pause'|'resume'|'stop'|'amend'`；`allowedActions(status: ParentStatus): ParentAction[]`；`canTransition(status, action): boolean`；矩阵：PENDING→[start,stop]、RUNNING→[pause,stop,amend]、PAUSED→[resume,stop,amend]、FINISHED→[]。
  - `Chart({ option, height?, testId? })` 用 ECharts SVG renderer，`useEffect` 初始化/`setOption`，卸载 `dispose`，`ResizeObserver` 自适应。
  - `AlgoPage`：`?tab=list|create`；列表网格（状态/标的/方向/业务/目标量/已成交/进度/滑点）、详情抽屉（进度条、均价 vs 基准、执行轨迹图、子单表、信号参数、动作按钮）、批量导入向导（上传→校验→提交）。
- Consumes: Task 3 `api`、Task 5 hooks、Task 2 定点与状态文案。

- [ ] **Step 1: 写失败测试**

`stateMachine.test.ts`：四种状态 → `allowedActions` 精确匹配；`canTransition('FINISHED','pause')===false`；`canTransition('RUNNING','pause')===true`。

`AlgoPage.test.tsx`：
- 列表显示种子母单及状态标签；点击行打开抽屉，包含「执行轨迹」图容器与子单表；
- 对 RUNNING 母单点「暂停」→ 状态变 PAUSED；对 FINISHED 母单抽屉不出现任何动作按钮；
- 创建表单必填校验（名称/代码/目标量），提交后列表新增一条 PENDING；
- 导入向导：粘贴两行 CSV，一行缺代码 → 校验表标红该行，提交按钮在存在错误行时禁用。

- [ ] **Step 2: 运行确认失败**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/features/parent-order src/pages/AlgoPage.test.tsx`
Expected: FAIL

- [ ] **Step 3: 实现**

`ParentGrid` 进度列用 AntD `Progress` `cellRenderer`；`ParentDrawer` 顶部 `Descriptions` + 动作按钮（仅渲染 `allowedActions`，非法动作不出现），中部 `Chart` 绘「累计成交 vs 基准 VWAP」两条线，子单用 `DataGrid`，信号参数用只读 `Descriptions`。`ImportWizard` 用 `Modal` + `Steps`：`Upload.Dragger` 只读文本（`beforeUpload` 返回 false），解析 `code,side,qty` 三列，逐行校验（代码存在、数量正整数），错误行红色 Tag；`commit` 逐行 `createParent`。抽屉与列表用 `queryClient.invalidateQueries(['parents'])` 刷新；动作失败弹 `message.error(describeError)`。

- [ ] **Step 4: 运行确认通过**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/features/parent-order src/pages/AlgoPage.test.tsx`
Expected: PASS

- [ ] **Step 5: 提交**

```bash
git add modules/portal/frontend/trade-web && git commit -m "feat(web): implement algo parent-order page with drawer and import wizard"
```

---

### Task 9: T0 交易页

**Files:**
- Create: `modules/portal/frontend/trade-web/src/features/t0/countdown.ts`, `modules/portal/frontend/trade-web/src/features/t0/T0Grid.tsx`, `modules/portal/frontend/trade-web/src/features/t0/T0Drawer.tsx`, `modules/portal/frontend/trade-web/src/pages/T0Page.tsx`
- Test: `modules/portal/frontend/trade-web/src/features/t0/countdown.test.ts`, `modules/portal/frontend/trade-web/src/pages/T0Page.test.tsx`

**Interfaces:**
- Produces: `msUntilForcedClose(now: Date, closeTime = '14:50'): number`（当日已过 → 0）；`formatCountdown(ms): 'HH:mm:ss'`；`T0Page` 列表 + 详情抽屉（分时图带 ▲买/▼卖 markPoint、敞口曲线、强制平仓倒计时、动作按钮）。
- Consumes: Task 3 `api`、Task 5 hooks、Task 2 定点工具、Task 8 的 `Chart`。

- [ ] **Step 1: 写失败测试**

`countdown.test.ts`：`2026-11-09T14:49:59` → 1000ms；`14:50:00` → 0；`15:00:00` → 0；`09:30:00` → `5h20m` 对应毫秒。`formatCountdown(3723000)==='01:02:03'`。

`T0Page.test.tsx`：列表显示种子实例与状态；点击 RUNNING 实例打开抽屉，显示「14:50 强平倒计时」与图容器；对 LOADED 实例点「启动」→ RUNNING；暂停后倒计时仍继续、状态为 PAUSED；非法动作（对 FINISHED 点启动）按钮不存在。

- [ ] **Step 2: 运行确认失败**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/features/t0 src/pages/T0Page.test.tsx`
Expected: FAIL

- [ ] **Step 3: 实现**

`T0Drawer` 用 `Chart` 的 markPoint 标注买卖信号（买 ▲ 红、卖 ▼ 绿），第二张图绘净敞口曲线；倒计时用 `useEffect` 每秒 `setInterval` 更新，为 0 时显示红色「已到强平时间」。动作按钮按状态矩阵：LOADED→start、RUNNING→pause/stop、PAUSED→resume/stop、FINISHED→无。动作后 `invalidateQueries(['t0'])`。

- [ ] **Step 4: 运行确认通过**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/features/t0 src/pages/T0Page.test.tsx`
Expected: PASS

- [ ] **Step 5: 提交**

```bash
git add modules/portal/frontend/trade-web && git commit -m "feat(web): implement T0 instance page with charts and countdown"
```

---

### Task 10: 消息中心、设置页与收尾

**Files:**
- Create: `modules/portal/frontend/trade-web/src/features/risk/AlertList.tsx`, `modules/portal/frontend/trade-web/src/pages/MessagesPage.tsx`, `modules/portal/frontend/trade-web/src/pages/SettingsPage.tsx`
- Modify: `modules/portal/frontend/trade-web/src/components/TopNav.tsx`, `modules/portal/frontend/trade-web/src/components/StatusBar.tsx`, `modules/portal/frontend/trade-web/src/router.tsx`, `modules/portal/frontend/trade-web/README.md`
- Test: `modules/portal/frontend/trade-web/src/pages/MessagesPage.test.tsx`, `modules/portal/frontend/trade-web/src/pages/SettingsPage.test.tsx`

**Interfaces:**
- Produces: 消息中心（按 D0/D1/D2/D5 分级筛选、标记已读、清空未读）；设置页（默认业务、行情刷新频率 100/200/500ms、下单二次确认开关），保存到 `useUiStore.prefs`；README 记录启动方式与 Mock/真实后端切换方法。
- Consumes: Task 5 的 `useUiStore`、Task 2 的错误/格式化工具。

- [ ] **Step 1: 写失败测试**

`MessagesPage.test.tsx`：默认显示全部告警；点击「D1」筛选只剩 D1；点击「全部已读」后顶栏铃铛角标消失（`unreadAlerts===0`）。
`SettingsPage.test.tsx`：切换默认业务为「期货」并保存 → `session.bizType==='future'`；关闭「下单二次确认」后，订单页点击买入直接提交（不出现确认弹窗）；刷新频率改为 200ms 写入 localStorage。

- [ ] **Step 2: 运行确认失败**

Run: `cd modules/portal/frontend/trade-web && npm test -- src/pages/MessagesPage.test.tsx src/pages/SettingsPage.test.tsx`
Expected: FAIL

- [ ] **Step 3: 实现**

`AlertList` 用 AntD `List` + 等级 `Tag`（D0/D1/D2/D5 对应红/橙/金/蓝）。设置页 `Form` 初值来自 `prefs`，保存时写 store（persist 自动落 localStorage）。顶栏铃铛 `Badge count={unreadAlerts}`，点击进 `/messages`。状态栏补充：行情延迟（`now - lastTickTs`）、WS 重连次数。README 写清 `npm install && npm run dev`、`VITE_API_MODE=mock|real`、`npm test`、`npm run build`。

- [ ] **Step 4: 运行确认通过**

Run: `cd modules/portal/frontend/trade-web && npm test`
Expected: PASS（全量），无 console.error

- [ ] **Step 5: 构建验证**

Run: `cd modules/portal/frontend/trade-web && npm run build`
Expected: 退出码 0，产物在 `dist/`

- [ ] **Step 6: 提交**

```bash
git add modules/portal/frontend/trade-web && git commit -m "feat(web): add alerts center, settings and docs"
```

---

## Self-Review

**Spec coverage：** 三个交易页 + 登录/消息/设置路由（Task 6–10）；布局尺寸（Task 6）；REST 契约与 Mock（Task 3）；WS 协议与可靠性（Task 4）；三层状态（Task 5）；定点数与错误码（Task 2）；下单乐观更新/批量撤单（Task 7）；母单状态矩阵/导入（Task 8）；T0 倒计时与图表（Task 9）；行情 10Hz（Task 5）。BFF 本身不在本计划范围（文档 §6），由后续计划实现。

**Step scan：** 每个 Step 有可执行命令与期望结果；Mock 的状态矩阵在 Task 3 内联，Task 8 抽出为共享模块并以测试锁死，二者语义一致（PENDING: start|stop 等）。

**Type consistency：** `ParentStatus`/`ParentAction` 在 Task 2/8 同名；`Envelope` 仅在 `ws/types.ts` 定义并由 `shared/types.ts` 重导出；`createMockBackend().events.subscribe(topic,payload)` 与 `mockTransport(eventSource)` 对齐；`quoteStore.apply(code, quote)` 与 `useRealtimeBridge` 对齐。

**Review Focus 对应测试：** 大整数定点（Task 2）、WS 重连回放去重（Task 4 client 测试）、非法迁移（Task 8 状态机 + 抽屉无按钮）、连点幂等（Task 7 页面测试）、10Hz 合帧（Task 5 quoteStore 测试）。
