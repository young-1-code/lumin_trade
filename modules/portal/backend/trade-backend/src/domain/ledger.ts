import { canTransition, canTransitionT0, isCancellable, nextParentStatus, nextT0Status } from './stateMachine.js';
import {
  ACCOUNTS,
  CODES,
  PRICE_BASE,
  WATCHLIST,
  codeName,
  seedAlerts,
  seedAudits,
  seedFills,
  seedInstances,
  seedOrders,
  seedParents,
} from './seed.js';
import {
  ApiError,
  type Account,
  type AuditLog,
  type CancelBatchFilter,
  type ChildOrder,
  type CodeInfo,
  type CreateParentRequest,
  type CreateT0Request,
  type Fill,
  type GatewayExecutionReport,
  type GatewayParentProgress,
  type GatewayParentState,
  type GatewayControlAck,
  type GatewayReservationEvent,
  type GatewayReportEvent,
  type GatewayT0Event,
  type MarginType,
  type Order,
  type ParentAction,
  type ParentDetail,
  type ParentOrder,
  type ParentStatus,
  type PlaceOrderRequest,
  type ProgressPoint,
  type PositionsData,
  type Quote,
  type QuoteTick,
  type RiskAlert,
  type T0Action,
  type T0Detail,
  type T0Instance,
  type T0Params,
  type T0Signal,
  type ExposurePoint,
} from './types.js';
import type { MarketReplay } from '../replay/marketReplay.js';

export interface DomainEvent {
  topic: string;
  type: string;
  data: unknown;
}

export type EventSink = (event: DomainEvent) => void;

const MARGIN_TYPE_VALUES: readonly MarginType[] = [
  'collat_buy',
  'collat_sell',
  'fin_buy',
  'sec_sell',
  'buy_to_cover',
  'direct_repay',
];

const MARGIN_BUY_TYPES: ReadonlySet<MarginType> = new Set([
  'collat_buy',
  'fin_buy',
  'buy_to_cover',
]);

const MARGIN_TYPE_TEXT: Record<MarginType, string> = {
  collat_buy: '担保品买入',
  collat_sell: '担保品卖出',
  fin_buy: '融资买入',
  sec_sell: '融券卖出',
  buy_to_cover: '买券还券',
  direct_repay: '直接还款',
};

function isMarginType(value: unknown): value is MarginType {
  return typeof value === 'string' && MARGIN_TYPE_VALUES.includes(value as MarginType);
}

export interface LedgerOptions {
  /** Optional deterministic captured-market provider used by local experiments. */
  replay?: MarketReplay;
  /** Production starts with an empty projection; demo seed data is opt-in. */
  seedData?: boolean;
  /** Metadata loaded from the real admin/trade storage adapters. */
  accounts?: Account[];
  codes?: CodeInfo[];
  watchlist?: string[];
  /** Synthetic quotes are only enabled by the explicit local test mode. */
  allowSyntheticQuotes?: boolean;
}

/** 价格定点（万分之一）相乘，结果仍是定点字符串，全程不用浮点。 */
function mulFixed(price: string, qty: number): string {
  return (BigInt(price) * BigInt(qty)).toString();
}

function resolveT0Params(input: CreateT0Request): T0Params {
  const params: T0Params = {
    effectiveStartDate: '2000-01-01',
    effectiveEndDate: '2099-12-31',
    startTime: '09:30',
    endTime: '14:50',
    buySignalPpm: input.buySignalPpm,
    sellSignalPpm: input.sellSignalPpm,
    qtyPerLevel: 100,
    maxDeviationQty: 1_000,
    bandStepPpm: 10_000,
    bandLevels: 3,
    confidenceLowPpm: 600_000,
    confidenceHighPpm: 750_000,
    signalStaleSeconds: 180,
    panicMovePpm: 20_000,
    forcedCloseAt: '14:55',
    signalSource: 'builtin',
    ...input.params,
  };
  return {
    ...params,
    // Keep the legacy top-level thresholds authoritative when both shapes are sent.
    buySignalPpm: input.buySignalPpm,
    sellSignalPpm: input.sellSignalPpm,
  };
}

/** 把 `today` 或 `YYYY-MM-DD` 解析成当天的毫秒区间，解析不了返回 null。 */
function dayRange(date: string | undefined): { start: number; end: number } | null {
  if (!date) {
    return null;
  }
  const target = date === 'today' ? new Date() : new Date(`${date}T00:00:00`);
  if (Number.isNaN(target.getTime())) {
    return null;
  }
  const start = new Date(target.getFullYear(), target.getMonth(), target.getDate()).getTime();
  return { start, end: start + 24 * 60 * 60 * 1000 };
}

function epochNsToMs(value: string): number {
  try {
    const milliseconds = Number(BigInt(value) / 1_000_000n);
    return Number.isFinite(milliseconds) && milliseconds > 0 ? milliseconds : Date.now();
  } catch {
    return Date.now();
  }
}

/** Gateway allocates numeric parent ids while the local seed uses P-<id>. */
function parentIdKey(value: string): string {
  return value.replace(/^(?:P-|T0-|parent-)/i, '');
}

function stateToParentStatus(state: number): ParentStatus {
  switch (state) {
    case 1: return 'RUNNING';
    case 2: return 'PAUSED';
    case 0: return 'PENDING';
    // Strategy engine also reports STOPPED/REJECTED (4/5). The web contract
    // represents both terminal outcomes as FINISHED and keeps the reason in
    // the gateway event rather than inventing a second status vocabulary.
    case 3:
    case 4:
    case 5:
    default: return 'FINISHED';
  }
}

function stateToT0Status(state: number): T0Instance['status'] | undefined {
  switch (state) {
    case 0: return 'LOADED';
    case 1: return 'RUNNING';
    case 2: return 'PAUSED';
    case 3:
    case 4: return 'FINISHED';
    default: return undefined;
  }
}

function clockSeconds(value: string): number | null {
  const match = /^(\d{2}):(\d{2})(?::(\d{2}))?$/.exec(value ?? '');
  if (!match) return null;
  const hours = Number(match[1]);
  const minutes = Number(match[2]);
  const seconds = Number(match[3] ?? 0);
  if (hours > 23 || minutes > 59 || seconds > 59) return null;
  return hours * 3600 + minutes * 60 + seconds;
}

function quoteFor(code: string, now: number): Quote {
  const base = PRICE_BASE[code] ?? '1000000';
  const baseInt = BigInt(base);
  return {
    code,
    last: base,
    prevClose: base,
    changePpm: 0,
    bids: Array.from({ length: 5 }, (_, i) => ({
      price: (baseInt - BigInt(i + 1) * 1000n).toString(),
      qty: 100 * (i + 1),
    })),
    asks: Array.from({ length: 5 }, (_, i) => ({
      price: (baseInt + BigInt(i + 1) * 1000n).toString(),
      qty: 100 * (i + 1),
    })),
    ts: now,
  };
}

function childrenOf(parent: ParentOrder): ChildOrder[] {
  const count = parent.status === 'PENDING' ? 0 : 4;
  const chunk = Math.floor(parent.targetQty / Math.max(count, 1));
  return Array.from({ length: count }, (_, i) => {
    const filled = parent.status === 'FINISHED' || i < 2 ? chunk : 0;
    return {
      orderId: `${parent.parentId}-C${i + 1}`,
      clientOrderId: `${parent.parentId}-CC${i + 1}`,
      parentId: parent.parentId,
      acctId: parent.acctId,
      bizType: parent.bizType,
      code: parent.code,
      codeName: parent.codeName,
      side: parent.side,
      orderType: 'limit',
      price: parent.benchmarkPrice,
      quantity: chunk,
      filledQty: filled,
      avgPrice: filled > 0 ? parent.avgPrice : null,
      status: filled === chunk ? 'filled' : filled > 0 ? 'partial' : 'submitted',
      createdAt: parent.createdAt + i * 60_000,
      updatedAt: parent.updatedAt,
    };
  });
}

/**
 * 内存账本。交易核心的 gRPC 就绪后，写路径换成 trade-manager、读路径换成
 * query_gateway，这里方法签名就是 BFF 适配边界。
 */
export class Ledger {
  private orders: Order[];
  private fills: Fill[];
  private parents: ParentOrder[];
  private instances: T0Instance[];
  private alerts: RiskAlert[];
  private audits: AuditLog[];
  private counter = 1000;
  private readonly lastQuote = new Map<string, Quote>();
  private readonly replay?: MarketReplay;
  private readonly accountCatalog: Account[];
  private readonly codeCatalog: CodeInfo[];
  private readonly watchlistCatalog: string[];
  private readonly allowSyntheticQuotes: boolean;
  private readonly processedGatewayReports = new Set<string>();
  /** Per-child cumulative quantities let parent progress aggregate split orders. */
  private readonly gatewayChildFills = new Map<string, number>();
  private readonly gatewayProgress = new Map<string, ProgressPoint[]>();
  private readonly processedParentStates = new Map<string, string>();
  private readonly processedParentProgress = new Map<string, string>();
  /** Full optimistic snapshot while a strategy control is awaiting CtrlAck. */
  private readonly pendingParentControls = new Map<string, ParentOrder>();
  /** A create-parent CtrlAck can beat the local row creation; hold it briefly. */
  private readonly pendingGatewayControlAcks = new Map<string, GatewayControlAck[]>();
  private readonly pendingT0ControlAcks = new Map<string, GatewayControlAck[]>();
  /**
   * CtrlAck is delivered through a replayable report stream. Keep the
   * strategy control id so a retried stream frame cannot emit a second
   * parent.updated event or re-apply a rejected action.
   */
  private readonly processedControlAcks = new Set<string>();
  /** Highest numeric CtrlAck id applied for each parent. */
  private readonly latestControlAckIds = new Map<string, bigint>();
  private readonly latestParentEventNs = new Map<string, bigint>();
  private readonly pendingT0Controls = new Map<string, T0Action | 'create'>();
  /** Unique T0 event identities already projected. Replay streams may resend old events. */
  private readonly processedT0Events = new Set<string>();
  /** Timestamp watermarks are tracked per instance and event kind. A signal and
   * exposure event may legitimately share a timestamp or arrive out of order. */
  private readonly latestT0EventNs = new Map<string, bigint>();
  private readonly processedT0States = new Map<string, string>();
  private readonly latestT0StateNs = new Map<string, bigint>();
  /** Live T0 facts received from query_gateway while this BFF is running. */
  private readonly t0Signals = new Map<string, T0Signal[]>();
  private readonly t0ExposureSeries = new Map<string, ExposurePoint[]>();
  /** Authorization-only ownership cache for durable entities not hydrated into this ledger. */
  private readonly gatewayEntityAccounts = new Map<string, string>();

  constructor(private readonly sink: EventSink = () => {}, options: LedgerOptions = {}) {
    this.replay = options.replay;
    this.accountCatalog = (options.accounts ?? ACCOUNTS).map((item) => ({ ...item }));
    this.codeCatalog = (options.codes ?? CODES).map((item) => ({ ...item }));
    this.watchlistCatalog = [...(options.watchlist ?? WATCHLIST)];
    this.allowSyntheticQuotes = options.allowSyntheticQuotes ?? true;
    const base = Date.now();
    if (options.seedData ?? true) {
      this.orders = seedOrders(base);
      this.fills = seedFills(base);
      this.parents = seedParents(base);
      this.instances = seedInstances(base);
      this.alerts = seedAlerts(base);
      this.audits = seedAudits(base);
    } else {
      this.orders = [];
      this.fills = [];
      this.parents = [];
      this.instances = [];
      this.alerts = [];
      this.audits = [];
    }
  }

  private nextId(prefix: string): string {
    this.counter += 1;
    return `${prefix}-${Date.now().toString(36)}-${this.counter.toString(36)}`;
  }

  private emit(topic: string, type: string, data: unknown): void {
    this.sink({ topic, type, data });
  }

  private record(actor: string, action: string, target: string, detail: string, acctId?: string): void {
    this.audits = [
      { logId: this.nextId('LOG'), actor, acctId, action, target, detail, ts: Date.now() },
      ...this.audits,
    ];
  }

  accounts() {
    return this.accountCatalog.map((item) => ({ ...item }));
  }

  codes() {
    return this.codeCatalog.map((item) => ({ ...item }));
  }

  /** Restore the durable trade-manager projection before serving HTTP/WS reads. */
  hydrateHistory(snapshot: { orders: Order[]; fills: Fill[]; parents?: ParentOrder[] }): void {
    const allowed = new Set(this.accountCatalog.map((account) => account.acctId));
    const orders = snapshot.orders.filter((order) => allowed.has(order.acctId));
    const byId = new Map(this.orders.map((order) => [order.orderId, order]));
    for (const order of orders) {
      const existing = byId.get(order.orderId);
      // History can overlap with a live report during startup or be replayed
      // after a reconnect. Never let an older durable row roll back a newer
      // projection, and keep one row per gateway order id.
      if (existing) {
        if (order.updatedAt >= existing.updatedAt) Object.assign(existing, order);
      } else {
        const restored = { ...order };
        this.orders.push(restored);
        byId.set(restored.orderId, restored);
      }
    }
    const knownFills = new Set(this.fills.map((fill) => fill.fillId));
    for (const fill of snapshot.fills) {
      if (!allowed.has(fill.acctId) || knownFills.has(fill.fillId)) continue;
      this.fills.push({ ...fill });
      knownFills.add(fill.fillId);
    }
    const parentsById = new Map(this.parents.map((parent) => [parentIdKey(parent.parentId), parent]));
    for (const parent of snapshot.parents ?? []) {
      if (!allowed.has(parent.acctId)) continue;
      const key = parentIdKey(parent.parentId);
      const existing = parentsById.get(key);
      if (existing) {
        if (parent.updatedAt >= existing.updatedAt) {
          Object.assign(existing, parent, { signalParams: { ...parent.signalParams } });
        }
      } else {
        const restored = { ...parent, signalParams: { ...parent.signalParams } };
        this.parents.push(restored);
        parentsById.set(key, restored);
      }
    }
    this.orders.sort((a, b) => b.updatedAt - a.updatedAt);
    this.fills.sort((a, b) => b.tradedAt - a.tradedAt);
  }

  watchlist() {
    return [...this.watchlistCatalog];
  }

  boot(accountIds?: readonly string[], includeOrders = true) {
    return {
      accounts: this.accounts().filter((account) => !accountIds || accountIds.includes(account.acctId)),
      codes: this.codes(),
      watchlist: this.watchlist(),
      orders: includeOrders ? this.listOrders({ accountIds }) : [],
      serverTime: Date.now(),
    };
  }

  /** Resolve the account owning a private push topic. */
  accountForTopic(topic: string): string | undefined {
    const direct = /^(?:orders|risk|account):([^:]+)$/.exec(topic);
    if (direct && this.accountCatalog.some((account) => account.acctId === direct[1])) return direct[1];
    const parent = /^parent:([^:]+)$/.exec(topic);
    if (parent) return this.findParentByGatewayId(parent[1])?.acctId
      ?? this.gatewayEntityAccounts.get(parentIdKey(parent[1]));
    const instance = /^t0:([^:]+)$/.exec(topic);
    if (instance) return this.instances.find((item) => item.instanceId === instance[1])?.acctId
      ?? this.gatewayEntityAccounts.get(parentIdKey(instance[1]));
    return undefined;
  }

  /** Register ownership for a durable parent/T0 row before its first WS event. */
  registerGatewayEntityAccount(entityId: string, acctId: string): void {
    if (entityId && acctId && this.accountCatalog.some((account) => account.acctId === acctId)) {
      this.gatewayEntityAccounts.set(parentIdKey(entityId), acctId);
    }
  }

  /** Register a durable parent row so asynchronous state/progress reports can
   * be projected before the history query catches up. */
  registerGatewayParent(parent: ParentOrder): void {
    const existing = this.findParentByGatewayId(parent.parentId);
    if (existing) {
      if (parent.updatedAt >= existing.updatedAt) {
        Object.assign(existing, parent, { signalParams: { ...parent.signalParams } });
      }
    } else {
      this.parents = [{ ...parent, signalParams: { ...parent.signalParams } }, ...this.parents];
    }
    this.registerGatewayEntityAccount(parent.parentId, parent.acctId);
    const stored = this.findParentByGatewayId(parent.parentId);
    if (stored) this.drainGatewayControlAcks(stored);
  }

  quote(code: string): Quote {
    if (!this.codeCatalog.some((item) => item.code === code)) {
      throw new ApiError(10002, '标的不存在', 404);
    }
    const replayQuote = this.replay?.quote(code);
    if (!replayQuote && !this.allowSyntheticQuotes) {
      throw new ApiError(50301, '行情源未连接，暂时无法提供行情', 503);
    }
    const quote = replayQuote ?? quoteFor(code, Date.now());
    this.lastQuote.set(code, quote);
    return quote;
  }

  /**
   * 行情一跳：最新价在基准上下小幅摆动，并按上一跳差分出一笔合成逐笔。
   * 返回需要推送的帧，调用方决定发给谁。
   */
  tick(code: string): { quote: Quote; tick: QuoteTick | null } {
    if (!this.codeCatalog.some((item) => item.code === code)) {
      throw new ApiError(10002, '标的不存在', 404);
    }
    const replayTick = this.replay?.tick(code, this.lastQuote.get(code));
    if (replayTick) {
      this.lastQuote.set(code, replayTick.quote);
      return replayTick;
    }
    if (!this.allowSyntheticQuotes) {
      throw new ApiError(50301, '行情源未连接，暂时无法提供行情', 503);
    }
    const prev = this.lastQuote.get(code) ?? quoteFor(code, Date.now());
    const base = BigInt(PRICE_BASE[code] ?? '1000000');
    const swing = BigInt((this.counter % 9) - 4) * 1000n;
    const last = (base + swing).toString();
    const changePpm = Number(((BigInt(last) - base) * 1_000_000n) / base);
    const quote: Quote = { ...quoteFor(code, Date.now()), last, changePpm };
    this.lastQuote.set(code, quote);
    const delta = BigInt(last) - BigInt(prev.last);
    const tick: QuoteTick | null =
      delta === 0n
        ? null
        : {
            ts: quote.ts,
            price: last,
            qty: 100,
            side: delta > 0n ? 'buy' : 'sell',
            synthetic: true,
          };
    return { quote, tick };
  }

  placeOrder(input: PlaceOrderRequest, actor: string): Order {
    if (!this.accountCatalog.some((item) => item.acctId === input.acctId)) {
      throw new ApiError(10004, '账户不存在');
    }
    if (!this.codeCatalog.some((item) => item.code === input.code)) {
      throw new ApiError(10002, '标的不存在');
    }
    if (!Number.isInteger(input.quantity) || input.quantity <= 0) {
      throw new ApiError(10001, '数量必须为正整数');
    }
    if (input.bizType === 'margin' && !input.marginType) {
      throw new ApiError(10001, '两融委托必须选择委托类型');
    }
    if (input.bizType === 'future' && !input.futureFlag) {
      throw new ApiError(10001, '期货委托必须选择开平方向');
    }
    if (
      input.orderType === 'limit' &&
      (!input.price || !/^\d+$/.test(input.price) || input.price === '0')
    ) {
      throw new ApiError(10001, '限价单必须填写价格');
    }
    const stamp = Date.now();
    const order: Order = {
      orderId: this.nextId('ORD'),
      clientOrderId: input.clientOrderId ?? this.nextId('C'),
      acctId: input.acctId,
      bizType: input.bizType,
      code: input.code,
      codeName: codeName(input.code),
      side: input.side,
      orderType: input.orderType,
      price: input.orderType === 'market' ? null : input.price,
      quantity: input.quantity,
      filledQty: 0,
      avgPrice: null,
      status: 'submitted',
      createdAt: stamp,
      updatedAt: stamp,
    };
    // 600000 固定被柜台拒绝，用来对齐前端的拒绝展示。
    if (input.code === '600000') {
      order.status = 'rejected';
      order.rejectReason = '柜台拒绝：该标的暂停交易';
      order.errorCode = 20001;
    }
    this.orders = [order, ...this.orders];
    if (order.status === 'rejected') {
      // 停牌标的走柜台拒绝，同时记一条当笔拦截，供消息中心与 risk: topic 推送。
      const alert: RiskAlert = {
        alertId: this.nextId('ALERT'),
        level: 'D1',
        acctId: order.acctId,
        code: input.code,
        rule: 'G1-交易状态',
        message: order.rejectReason ?? '委托被拒绝',
        ts: stamp,
        read: false,
      };
      this.alerts = [alert, ...this.alerts];
      this.emit(`risk:${order.acctId}`, 'risk.blocked', {
        eventId: alert.alertId,
        action: alert.level,
        rule: alert.rule,
        code: order.errorCode,
        message: alert.message,
        ts: stamp,
        detail: { code: input.code },
      });
    }
    this.emit(`orders:${order.acctId}`, order.status === 'rejected' ? 'order.reject' : 'order.accept', {
      ...order,
    });
    this.record(actor, 'placeOrder', order.orderId, `${input.side} ${input.code} ${input.quantity}`, order.acctId);
    return { ...order };
  }

  /** Store the authoritative order returned by trade_gateway's write RPC. */
  ingestGatewayOrder(order: Order, actor: string): Order {
    // A report may race the synchronous gRPC response. Match the manager's
    // durable client id as well as order_id so the late response does not
    // create a second row in the BFF mirror.
    const existingByClient = order.clientOrderId
      ? this.orders.find((item) => item.clientOrderId === order.clientOrderId)
      : undefined;
    const existing = existingByClient ?? this.orders.find((item) => item.orderId === order.orderId);
    if (existing) return { ...existing };
    this.orders = [order, ...this.orders];
    this.emit(`orders:${order.acctId}`, order.status === 'rejected' ? 'order.reject' : 'order.accept', { ...order });
    this.record(actor, 'placeOrder', order.orderId, `${order.side} ${order.code} ${order.quantity}`, order.acctId);
    return { ...order };
  }

  /**
   * 将 query_gateway/fanout 转出的异步回报合并到 BFF 账本。
   * 回报以 trade-manager client_order_id 为业务主键，cl_ord_id 只作网关物理引用；
   * reportSeq 在同一委托内去重，重复 ACK
   * 或网络重放不会重复推送成交和账户变更。
   */
  ingestGatewayReport(event: GatewayReportEvent): Order | ParentOrder | null {
    if ('eventKind' in event) {
      if (event.eventKind === 'parent_state') return this.ingestGatewayParentState(event);
      if (event.eventKind === 'control_ack') return this.ingestGatewayControlAck(event);
      if (event.eventKind === 't0_event') {
        this.ingestGatewayT0Event(event);
        return null;
      }
      if (event.eventKind === 'reservation') {
        this.ingestGatewayReservation(event);
        return null;
      }
      return this.ingestGatewayParentProgress(event);
    }
    const report = event;
    const numericId = report.clOrdId.replace(/^GW-/, '');
    const clientId = report.clientOrderId?.replace(/^GW-/, '');
    // Resolve the durable manager client id first. The gateway cl_ord_id is a
    // physical reference and can differ from the manager order id; preferring
    // it would resurrect a second BFF row when reports race history hydration.
    let order = clientId !== undefined
      ? this.orders.find((item) => item.orderId === `GW-${clientId}` || item.clientOrderId === `GW-${clientId}`)
      : undefined;
    order ??= this.orders.find((item) => item.orderId === `GW-${numericId}` || item.clientOrderId === `GW-${numericId}`);
    // Child reports carry the parent id and arrive before the BFF has a local
    // child row. Materialize that row from the authoritative gateway report so
    // parent detail and account/order WS topics expose the real execution.
    if (!order && report.parentId && numericId !== '0') {
      const parent = this.findParentByGatewayId(report.parentId);
      const t0 = this.findT0ByGatewayId(report.parentId);
      if (parent || t0) {
        const quantity = Math.max(0, Math.trunc(report.qty ?? report.filledQty ?? 0));
        if (quantity > 0) {
          const stamp = report.tsNs ? epochNsToMs(report.tsNs) : Date.now();
          order = {
            orderId: report.clientOrderId ? `GW-${clientId ?? numericId}` : `GW-${numericId}`,
            clientOrderId: report.clientOrderId ? `GW-${clientId ?? numericId}` : `GW-${numericId}`,
            parentId: parent?.parentId ?? t0!.instanceId,
            acctId: report.acctId ?? parent?.acctId ?? t0!.acctId,
            bizType: parent?.bizType ?? 'spot',
            code: report.symbol ?? parent?.code ?? t0!.code,
            codeName: codeName(report.symbol ?? parent?.code ?? t0!.code),
            side: report.side ?? parent?.side ?? 'buy',
            orderType: 'limit',
            price: report.price ?? parent?.benchmarkPrice ?? t0!.params.anchorPrice ?? PRICE_BASE[t0!.code] ?? null,
            quantity,
            filledQty: 0,
            avgPrice: null,
            status: 'submitted',
            createdAt: stamp,
            updatedAt: stamp,
          };
          this.orders = [order, ...this.orders];
          this.emit(`orders:${order.acctId}`, 'order.accept', { ...order });
        }
      }
    }
    // A fresh BFF has no local seed rows in production. Materialize an order
    // directly from the authoritative query_gateway report so historical
    // orders/fills survive a restart and become visible immediately.
    if (!order && numericId !== '0' && report.acctId && report.symbol && this.accountCatalog.some((item) => item.acctId === report.acctId)) {
      const stamp = report.tsNs ? epochNsToMs(report.tsNs) : Date.now();
      // The manager's client_order_id is the durable business identity. A
      // report may arrive before the PlaceOrder response, so materialize the
      // row under that identity; cl_ord_id is only the gateway physical key.
      const canonicalOrderId = report.clientOrderId ? `GW-${clientId ?? numericId}` : `GW-${numericId}`;
      const quantity = Math.max(1, Math.trunc(Math.max(report.qty ?? 0, report.filledQty ?? 0)));
      const filledQty = Math.max(0, Math.trunc(report.filledQty ?? (report.reportType === 'fill' ? quantity : 0)));
      const status: Order['status'] = report.reportType === 'rejected'
        ? 'rejected'
        : report.reportType === 'cancelled'
          ? 'cancelled'
          : report.reportType === 'fill' && filledQty >= quantity
            ? 'filled'
            : report.reportType === 'fill' && filledQty > 0
              ? 'partial'
              : 'submitted';
      order = {
        orderId: canonicalOrderId,
        clientOrderId: report.clientOrderId ? `GW-${clientId ?? numericId}` : `GW-${numericId}`,
        ...(report.parentId ? { parentId: `P-${parentIdKey(report.parentId)}` } : {}),
        acctId: report.acctId,
        bizType: this.accountCatalog.find((item) => item.acctId === report.acctId)?.bizType ?? 'spot',
        code: report.symbol,
        codeName: codeName(report.symbol),
        side: report.side ?? 'buy',
        orderType: 'limit',
        price: report.price ?? null,
        quantity,
        filledQty: Math.min(quantity, filledQty),
        avgPrice: report.avgFillPrice ?? (report.price && filledQty > 0 ? report.price : null),
        status,
        ...(report.errorCode ? { errorCode: report.errorCode, rejectReason: `柜台拒绝（${report.errorCode}）` } : {}),
        createdAt: stamp,
        updatedAt: stamp,
      };
      this.orders = [order, ...this.orders];
      this.emit(`orders:${order.acctId}`, status === 'rejected' ? 'order.reject' : 'order.ack', { ...order });
    }
    if (!order) return null;

    const dedupeKey = `${order.orderId}:${report.reportSeq}`;
    if (report.reportSeq && this.processedGatewayReports.has(dedupeKey)) {
      return { ...order };
    }
    if (report.reportSeq) this.processedGatewayReports.add(dedupeKey);

    const now = report.tsNs ? epochNsToMs(report.tsNs) : Date.now();
    const quantity = Number.isFinite(report.qty) ? Math.max(0, Math.trunc(report.qty ?? 0)) : 0;
    switch (report.reportType) {
      case 'ack':
        if (order.status !== 'filled' && order.status !== 'cancelled') order.status = 'submitted';
        this.emit(`orders:${order.acctId}`, 'order.ack', { ...order });
        break;
      case 'fill': {
        const nextFilled = report.filledQty === undefined
          ? order.filledQty + quantity
          : Math.max(order.filledQty, Math.trunc(report.filledQty));
        order.filledQty = Math.min(order.quantity, nextFilled);
        if (report.avgFillPrice !== undefined) order.avgPrice = report.avgFillPrice;
        else if (report.price !== undefined && order.filledQty > 0) order.avgPrice = report.price;
        order.status = order.filledQty >= order.quantity ? 'filled' : 'partial';
        if (quantity > 0) {
          // A fill number is normally gateway-global, but including the order
          // keeps the local mirror safe if a venue restarts its sequence or
          // multiplexes reports from multiple sessions.
          const fillId = `GW-FILL-${order.orderId}-${report.fillNo ?? report.reportSeq}`;
          if (!this.fills.some((fill) => fill.fillId === fillId)) {
            const price = report.price ?? order.avgPrice ?? order.price ?? '0';
            this.fills = [{
              fillId,
              orderId: order.orderId,
              acctId: order.acctId,
              code: order.code,
              codeName: order.codeName,
              side: order.side,
              price,
              quantity,
              amount: mulFixed(price, quantity),
              tradedAt: now,
            }, ...this.fills];
          }
        }
        this.emit(`orders:${order.acctId}`, 'order.fill', { ...order });
        this.emit(`account:${order.acctId}`, 'account.changed', { acctId: order.acctId, reason: 'fill' });
        break;
      }
      case 'cancelled':
        if (order.status !== 'filled') order.status = 'cancelled';
        this.emit(`orders:${order.acctId}`, 'order.cancel', { ...order });
        this.emit(`account:${order.acctId}`, 'account.changed', { acctId: order.acctId, reason: 'cancel' });
        break;
      case 'cancel_rejected':
        if (order.status !== 'filled' && order.status !== 'cancelled') {
          order.status = order.filledQty > 0 ? 'partial' : 'submitted';
        }
        this.emit(`orders:${order.acctId}`, 'order.cancel.reject', { ...order, errorCode: report.errorCode });
        break;
      case 'rejected':
        if (order.status !== 'filled') order.status = 'rejected';
        order.errorCode = report.errorCode;
        order.rejectReason = report.errorCode ? `柜台拒绝（${report.errorCode}）` : '柜台拒绝';
        this.emit(`orders:${order.acctId}`, 'order.reject', { ...order });
        break;
    }
    order.updatedAt = now;
    if (report.parentId) {
      this.ingestGatewayChildReport(report);
      const t0 = this.findT0ByGatewayId(report.parentId);
      if (t0) {
        const children = this.orders.filter((item) => item.parentId !== undefined &&
          parentIdKey(item.parentId) === parentIdKey(t0.instanceId));
        t0.buyQty = children.filter((item) => item.side === 'buy').reduce((sum, item) => sum + item.filledQty, 0);
        t0.sellQty = children.filter((item) => item.side === 'sell').reduce((sum, item) => sum + item.filledQty, 0);
        t0.updatedAt = now;
        this.emit(`t0:${t0.instanceId}`, 't0.updated', { ...t0 });
      }
    }
    return { ...order };
  }

  ingestGatewayParentState(event: GatewayParentState): ParentOrder | null {
    const t0 = this.findT0ByGatewayId(event.parentId);
    if (t0) {
      const eventKey = `${event.state}:${event.filledQty}:${event.avgFillPrice ?? ''}:${event.tsNs ?? ''}`;
      if (this.processedT0States.get(t0.instanceId) === eventKey) return null;
      this.processedT0States.set(t0.instanceId, eventKey);
      if (event.tsNs) {
        try {
          const ts = BigInt(event.tsNs);
          const previous = this.latestT0StateNs.get(t0.instanceId);
          if (previous !== undefined && ts < previous) return null;
          this.latestT0StateNs.set(t0.instanceId, ts);
        } catch {
          // Keep compatibility with older producers that omit timestamps.
        }
      }
      const state = stateToT0Status(event.state);
      // A create snapshot can arrive after a start command was dispatched;
      // it must not regress the pending start back to LOADED.
      if (state !== undefined && !(state === 'LOADED' && this.pendingT0Controls.get(t0.instanceId) === 'start')) {
        t0.status = state;
        t0.controlPending = false;
        delete t0.controlErrorCode;
        t0.updatedAt = event.tsNs ? epochNsToMs(event.tsNs) : Date.now();
        this.emit(`t0:${t0.instanceId}`, 't0.updated', { ...t0 });
      }
      return null;
    }
    const parent = this.findParentByGatewayId(event.parentId);
    if (!parent) return null;
    const eventKey = `${event.state}:${event.filledQty}:${event.avgFillPrice ?? ''}:${event.tsNs ?? ''}`;
    if (this.processedParentStates.get(parent.parentId) === eventKey) {
      return { ...parent, signalParams: { ...parent.signalParams } };
    }
    this.processedParentStates.set(parent.parentId, eventKey);
    if (!this.acceptParentEvent(parent.parentId, event.tsNs)) return { ...parent, signalParams: { ...parent.signalParams } };
    const status = stateToParentStatus(event.state);
    if (parent.status === 'FINISHED' && status !== 'FINISHED') return { ...parent, signalParams: { ...parent.signalParams } };
    // Create emits an initial PENDING state asynchronously. An optimistic
    // REST start can therefore be visible before that event arrives; never
    // let the initial snapshot regress a newer local RUNNING/PAUSED state.
    if (status === 'PENDING' && parent.status !== 'PENDING') {
      return { ...parent, signalParams: { ...parent.signalParams } };
    }
    parent.status = status;
    parent.filledQty = Math.min(parent.targetQty, Math.max(parent.filledQty, Math.max(0, Math.trunc(event.filledQty))));
    if (event.avgFillPrice !== undefined) parent.avgPrice = event.avgFillPrice;
    parent.progressPpm = parent.targetQty > 0
      ? Math.min(1_000_000, Math.round((parent.filledQty / parent.targetQty) * 1_000_000))
      : 0;
    parent.updatedAt = event.tsNs ? epochNsToMs(event.tsNs) : Date.now();
    this.emit(`parent:${parent.parentId}`, 'parent.updated', { ...parent, signalParams: { ...parent.signalParams } });
    return { ...parent, signalParams: { ...parent.signalParams } };
  }

  ingestGatewayParentProgress(event: GatewayParentProgress): ParentOrder | null {
    const parent = this.findParentByGatewayId(event.parentId);
    if (!parent) return null;
    const eventKey = `${event.targetQty}:${event.filledQty}:${event.progressPpm}:${event.avgFillPrice ?? ''}:${event.tsNs ?? ''}`;
    if (this.processedParentProgress.get(parent.parentId) === eventKey) {
      return { ...parent, signalParams: { ...parent.signalParams } };
    }
    this.processedParentProgress.set(parent.parentId, eventKey);
    if (!this.acceptParentEvent(parent.parentId, event.tsNs)) return { ...parent, signalParams: { ...parent.signalParams } };
    if (event.targetQty > 0) parent.targetQty = Math.trunc(event.targetQty);
    parent.filledQty = Math.min(parent.targetQty, Math.max(parent.filledQty, Math.max(0, Math.trunc(event.filledQty))));
    const derivedPpm = parent.targetQty > 0 ? Math.round((parent.filledQty / parent.targetQty) * 1_000_000) : 0;
    parent.progressPpm = Math.max(0, Math.min(1_000_000, Math.trunc(event.progressPpm || derivedPpm)));
    if (event.avgFillPrice !== undefined) parent.avgPrice = event.avgFillPrice;
    parent.updatedAt = event.tsNs ? epochNsToMs(event.tsNs) : Date.now();
    const point: ProgressPoint = { ts: parent.updatedAt, filled: parent.filledQty, benchmark: parent.benchmarkPrice };
    const points = this.gatewayProgress.get(parent.parentId) ?? [];
    if (points.at(-1)?.ts === point.ts) points[points.length - 1] = point;
    else points.push(point);
    if (points.length > 200) points.splice(0, points.length - 200);
    this.gatewayProgress.set(parent.parentId, points);
    this.emit(`parent:${parent.parentId}`, 'parent.updated', { ...parent, signalParams: { ...parent.signalParams } });
    return { ...parent, signalParams: { ...parent.signalParams } };
  }

  /** Apply an asynchronous strategy control acknowledgement to the optimistic parent mirror. */
  ingestGatewayControlAck(event: GatewayControlAck): ParentOrder | null {
    const t0 = this.findT0ByGatewayId(event.parentId);
    if (t0) {
      const pending = this.pendingT0Controls.get(t0.instanceId);
      if (!event.accepted) {
        t0.controlPending = false;
        t0.controlErrorCode = event.errorCode || 40003;
        this.pendingT0Controls.delete(t0.instanceId);
      } else if (pending === 'create') {
        t0.controlPending = false;
        delete t0.controlErrorCode;
        this.pendingT0Controls.delete(t0.instanceId);
      }
      t0.updatedAt = Date.now();
      this.emit(`t0:${t0.instanceId}`, 't0.updated', { ...t0 });
      return null;
    }
    if (this.isT0GatewayId(event.parentId)) {
      const queued = this.pendingT0ControlAcks.get(event.parentId) ?? [];
      if (!queued.some((item) => item.ctrlId === event.ctrlId)) queued.push(event);
      this.pendingT0ControlAcks.set(event.parentId, queued);
      return null;
    }
    const parent = this.findParentByGatewayId(event.parentId);
    if (!parent) {
      this.queueGatewayControlAck(event);
      return null;
    }
    const ackKey = `${parent.parentId}:${event.ctrlId}`;
    if (this.processedControlAcks.has(ackKey)) {
      return { ...parent, signalParams: { ...parent.signalParams } };
    }
    // CtrlAck has no wire timestamp, so use the strategy's monotonic control
    // id to reject a delayed acknowledgement from an older command. The
    // gateway uses decimal uint64 ids; malformed/non-numeric ids retain the
    // exact-key de-duplication above and remain valid for compatibility.
    try {
      const ctrlId = BigInt(event.ctrlId);
      if (ctrlId > 0n) {
        const latest = this.latestControlAckIds.get(parent.parentId);
        if (latest !== undefined && ctrlId < latest) {
          this.processedControlAcks.add(ackKey);
          return { ...parent, signalParams: { ...parent.signalParams } };
        }
        this.latestControlAckIds.set(parent.parentId, ctrlId);
      }
    } catch {
      // Keep compatibility with older report producers that omitted ctrl_id.
    }
    this.processedControlAcks.add(ackKey);
    if (event.tsNs && !this.acceptParentEvent(parent.parentId, event.tsNs)) {
      return { ...parent, signalParams: { ...parent.signalParams } };
    }
    const previous = this.pendingParentControls.get(parent.parentId);
    if (event.accepted) {
      this.pendingParentControls.delete(parent.parentId);
      delete parent.controlErrorCode;
      parent.controlPending = false;
    } else {
      if (previous) {
        Object.assign(parent, this.cloneParent(previous));
      }
      parent.controlPending = false;
      parent.controlErrorCode = event.errorCode || 40003;
      this.pendingParentControls.delete(parent.parentId);
    }
    parent.updatedAt = event.tsNs ? epochNsToMs(event.tsNs) : Date.now();
    this.emit(`parent:${parent.parentId}`, 'parent.updated', { ...parent, signalParams: { ...parent.signalParams } });
    return { ...parent, signalParams: { ...parent.signalParams } };
  }

  private findT0ByGatewayId(value: string): T0Instance | undefined {
    const numeric = value.match(/(?:T0-)?(\d+)$/i)?.[1];
    if (!numeric) return undefined;
    return this.instances.find((item) => item.instanceId === value || item.instanceId === `T0-${numeric}`);
  }

  private isT0GatewayId(value: string): boolean {
    if (/^T0-/i.test(value)) return true;
    try { return BigInt(value) >= (1n << 63n); } catch { return false; }
  }

  private ingestGatewayT0Event(event: GatewayT0Event): T0Instance | null {
    const instance = this.findT0ByGatewayId(event.parentId);
    if (!instance) return null;
    // Include every wire field that contributes to the projection. Keeping a
    // set (rather than only the last key) makes replay/reconnect idempotent even
    // when an older event is delivered after a newer signal or exposure event.
    const eventKey = `${instance.instanceId}:${event.event}:${event.symbol ?? ''}:${event.direction ?? 0}:${event.signalId ?? ''}:${event.deviationQty}:${event.carryQty}:${event.confidencePpm}:${event.armedMask}:${event.tsNs ?? ''}`;
    if (this.processedT0Events.has(eventKey)) return { ...instance };
    this.processedT0Events.add(eventKey);
    if (event.tsNs) {
      try {
        const ts = BigInt(event.tsNs);
        const watermarkKey = `${instance.instanceId}:${event.event}`;
        const previous = this.latestT0EventNs.get(watermarkKey);
        if (previous !== undefined && ts < previous) return { ...instance };
        this.latestT0EventNs.set(watermarkKey, ts);
      } catch {
        // Keep compatibility with older producers that omit/garble timestamps.
      }
    }
    if (event.event === 2) {
      instance.signalCount += 1;
      const signals = this.t0Signals.get(instance.instanceId) ?? [];
      signals.push({
        ts: event.tsNs ? epochNsToMs(event.tsNs) : Date.now(),
        side: event.direction === 1 ? 'sell' : 'buy',
        price: instance.params.anchorPrice ?? PRICE_BASE[instance.code] ?? '0',
        qty: instance.params.qtyPerLevel,
      });
      if (signals.length > 200) signals.splice(0, signals.length - 200);
      this.t0Signals.set(instance.instanceId, signals);
    }
    if (event.event === 3) {
      instance.netExposure = Math.trunc(event.deviationQty);
      const exposure = this.t0ExposureSeries.get(instance.instanceId) ?? [];
      const point = { ts: event.tsNs ? epochNsToMs(event.tsNs) : Date.now(), exposure: instance.netExposure };
      if (exposure.at(-1)?.ts === point.ts) exposure[exposure.length - 1] = point;
      else exposure.push(point);
      if (exposure.length > 200) exposure.splice(0, exposure.length - 200);
      this.t0ExposureSeries.set(instance.instanceId, exposure);
    }
    instance.updatedAt = event.tsNs ? epochNsToMs(event.tsNs) : Date.now();
    this.emit(`t0:${instance.instanceId}`, 't0.updated', { ...instance });
    return { ...instance };
  }

  private ingestGatewayReservation(event: GatewayReservationEvent): T0Instance | null {
    const instance = this.findT0ByGatewayId(event.parentId);
    if (!instance) return null;
    if (event.errorCode && event.errorCode > 0) {
      instance.controlPending = false;
      instance.controlErrorCode = event.errorCode;
      this.pendingT0Controls.delete(instance.instanceId);
    } else if (event.event === 1 && this.pendingT0Controls.get(instance.instanceId) === 'start') {
      // Reserve confirmation is the authority that allows a T0 start.
      instance.status = 'RUNNING';
      instance.controlPending = false;
      delete instance.controlErrorCode;
      this.pendingT0Controls.delete(instance.instanceId);
    } else if ((event.event === 3 || event.event === 4) &&
               this.pendingT0Controls.get(instance.instanceId) === 'stop') {
      instance.status = 'FINISHED';
      instance.controlPending = false;
      delete instance.controlErrorCode;
      this.pendingT0Controls.delete(instance.instanceId);
    }
    instance.updatedAt = event.tsNs ? epochNsToMs(event.tsNs) : Date.now();
    this.emit(`t0:${instance.instanceId}`, 't0.updated', { ...instance });
    return { ...instance };
  }

  private acceptParentEvent(parentId: string, tsNs?: string): boolean {
    if (!tsNs) return true;
    let current: bigint;
    try { current = BigInt(tsNs); } catch { return true; }
    const previous = this.latestParentEventNs.get(parentId);
    if (previous !== undefined && current < previous) return false;
    this.latestParentEventNs.set(parentId, current);
    return true;
  }

  private findParentByGatewayId(parentId: string): ParentOrder | undefined {
    const key = parentIdKey(parentId);
    return this.parents.find((item) => item.parentId === parentId || parentIdKey(item.parentId) === key);
  }

  private cloneParent(parent: ParentOrder): ParentOrder {
    return { ...parent, signalParams: { ...parent.signalParams } };
  }

  private queueGatewayControlAck(event: GatewayControlAck): void {
    const key = parentIdKey(event.parentId);
    const queued = this.pendingGatewayControlAcks.get(key) ?? [];
    if (!queued.some((item) => item.ctrlId === event.ctrlId)) queued.push(event);
    this.pendingGatewayControlAcks.set(key, queued);
  }

  private drainGatewayControlAcks(parent: ParentOrder): void {
    const key = parentIdKey(parent.parentId);
    const queued = this.pendingGatewayControlAcks.get(key);
    if (!queued) return;
    this.pendingGatewayControlAcks.delete(key);
    for (const event of queued) this.ingestGatewayControlAck(event);
  }

  private ingestGatewayChildReport(report: Extract<GatewayReportEvent, { reportType: GatewayExecutionReport['reportType'] }>): ParentOrder | null {
    if (!report.parentId) return null;
    const parent = this.findParentByGatewayId(report.parentId);
    if (!parent || report.reportType !== 'fill') return parent ? { ...parent, signalParams: { ...parent.signalParams } } : null;
    const dedupeKey = `${parent.parentId}:${report.reportSeq}`;
    if (report.reportSeq && this.processedGatewayReports.has(dedupeKey)) return { ...parent, signalParams: { ...parent.signalParams } };
    if (report.reportSeq) this.processedGatewayReports.add(dedupeKey);
    const childKey = `${parent.parentId}:${report.clOrdId || report.clientOrderId || report.reportSeq}`;
    const previousChild = this.gatewayChildFills.get(childKey) ?? 0;
    const qty = Math.max(0, Math.trunc(report.qty ?? 0));
    const nextChild = Math.max(previousChild, report.filledQty && report.filledQty > 0 ? Math.trunc(report.filledQty) : previousChild + qty);
    this.gatewayChildFills.set(childKey, nextChild);
    const delta = nextChild - previousChild;
    if (delta <= 0) return { ...parent, signalParams: { ...parent.signalParams } };
    const previousParent = parent.filledQty;
    parent.filledQty = Math.min(parent.targetQty, previousParent + delta);
    const fillPrice = report.price ?? report.avgFillPrice;
    if (fillPrice !== undefined && parent.filledQty > 0) {
      parent.avgPrice = ((BigInt(parent.avgPrice || '0') * BigInt(previousParent) + BigInt(fillPrice) * BigInt(delta)) /
        BigInt(parent.filledQty)).toString();
    }
    parent.progressPpm = parent.targetQty > 0 ? Math.round((parent.filledQty / parent.targetQty) * 1_000_000) : 0;
    if (parent.filledQty >= parent.targetQty) parent.status = 'FINISHED';
    parent.updatedAt = report.tsNs ? epochNsToMs(report.tsNs) : Date.now();
    this.emit(`parent:${parent.parentId}`, 'parent.updated', { ...parent, signalParams: { ...parent.signalParams } });
    this.emit(`account:${parent.acctId}`, 'account.changed', { acctId: parent.acctId, reason: 'parent.fill' });
    return { ...parent, signalParams: { ...parent.signalParams } };
  }

  private findOrder(orderId: string): Order {
    const order = this.orders.find((item) => item.orderId === orderId);
    if (!order) {
      throw new ApiError(20002, '委托不存在', 404);
    }
    return order;
  }

  getOrder(orderId: string): Order {
    return { ...this.findOrder(orderId) };
  }

  cancelOrder(orderId: string, actor: string): void {
    const order = this.findOrder(orderId);
    if (order.status === 'filled') {
      throw new ApiError(20003, '委托已成交，无法撤单');
    }
    if (!isCancellable(order.status)) {
      throw new ApiError(40003, '非法状态迁移：委托不可撤销');
    }
    order.status = 'cancelled';
    order.updatedAt = Date.now();
    this.emit(`orders:${order.acctId}`, 'order.cancel', { ...order });
    // 撤单释放冻结资金，持仓与资金快照需要刷新。
    this.emit(`account:${order.acctId}`, 'account.changed', { acctId: order.acctId, reason: 'cancel' });
    this.record(actor, 'cancelOrder', orderId, `撤单 ${order.code}`, order.acctId);
  }

  cancelBatch(filter: CancelBatchFilter, actor: string, accountIds?: readonly string[]): { cancelled: number } {
    const targets = this.orders.filter((order) => {
      if (accountIds && !accountIds.includes(order.acctId)) {
        return false;
      }
      if (filter.ids?.length) {
        return filter.ids.includes(order.orderId);
      }
      if (filter.acctId && order.acctId !== filter.acctId) {
        return false;
      }
      if (filter.bizType && order.bizType !== filter.bizType) {
        return false;
      }
      if (filter.code && order.code !== filter.code) {
        return false;
      }
      return true;
    });
    let cancelled = 0;
    const cancelledAccounts = new Set<string>();
    for (const order of targets) {
      if (!isCancellable(order.status)) {
        continue;
      }
      order.status = 'cancelled';
      order.updatedAt = Date.now();
      cancelled += 1;
      cancelledAccounts.add(order.acctId);
      this.emit(`orders:${order.acctId}`, 'order.cancel', { ...order });
    }
    if (cancelled > 0) {
      const acctIds = new Set(targets.filter((order) => order.status === 'cancelled').map((order) => order.acctId));
      for (const acctId of acctIds) {
        this.emit(`account:${acctId}`, 'account.changed', { acctId, reason: 'cancel' });
      }
    }
    const auditAccount = filter.acctId ?? (cancelledAccounts.size === 1 ? [...cancelledAccounts][0] : undefined);
    this.record(actor, 'cancelBatch', filter.acctId ?? '*', `撤单 ${cancelled} 笔`, auditAccount);
    return { cancelled };
  }

  listOrders(query: { acctId?: string; status?: string; accountIds?: readonly string[] }): Order[] {
    return this.orders
      .filter((order) => !query.accountIds || query.accountIds.includes(order.acctId))
      .filter((order) => !query.acctId || order.acctId === query.acctId)
      .filter((order) => !query.status || order.status === query.status)
      .map((order) => ({ ...order }))
      .sort((a, b) => b.createdAt - a.createdAt);
  }

  /**
   * 成交查询。`date` 为 `today` 时只返回当天，具体日期按 `YYYY-MM-DD` 过滤，
   * 缺省或无法解析时不限日期。调用方通过 `acctId`/`accountIds` 收窄账户范围。
   */
  listFills(query: { acctId?: string; date?: string; accountIds?: readonly string[] }): Fill[] {
    const range = dayRange(query.date);
    return this.fills
      .filter((fill) => !query.accountIds || query.accountIds.includes(fill.acctId))
      .filter((fill) => !query.acctId || fill.acctId === query.acctId)
      .filter((fill) => !range || (fill.tradedAt >= range.start && fill.tradedAt < range.end))
      .map((fill) => ({ ...fill }));
  }

  positions(acctId: string): PositionsData {
    if (!this.accountCatalog.some((item) => item.acctId === acctId)) {
      throw new ApiError(10004, '账户不存在', 404);
    }
    const held = this.orders.filter(
      (order) => order.acctId === acctId && order.filledQty > 0 && order.side === 'buy',
    );
    const positions = held.map((order) => {
      const last = PRICE_BASE[order.code] ?? order.avgPrice ?? '0';
      const marketValue = mulFixed(last, order.filledQty);
      const cost = mulFixed(order.avgPrice ?? '0', order.filledQty);
      const pnl = (BigInt(marketValue) - BigInt(cost)).toString();
      return {
        acctId,
        code: order.code,
        codeName: order.codeName,
        qty: order.filledQty,
        availableQty: order.filledQty,
        avgCost: order.avgPrice ?? '0',
        last,
        marketValue,
        pnl,
        pnlPpm: BigInt(cost) === 0n ? 0 : Number((BigInt(pnl) * 1_000_000n) / BigInt(cost)),
      };
    });
    const marketValue = positions
      .reduce((sum, item) => sum + BigInt(item.marketValue), 0n)
      .toString();
    const funds = {
      acctId,
      available: '1000000000000',
      frozen: '0',
      marketValue,
      totalAsset: (1_000_000_000_000n + BigInt(marketValue)).toString(),
    };
    const account = this.accountCatalog.find((item) => item.acctId === acctId);
    const marginDebt =
      account?.type === 'margin'
        ? { acctId, debtBalance: '5000000000', interest: '12000000', maintenanceRatioPpm: 2_500_000 }
        : null;
    return { positions, funds, marginDebt };
  }

  listParents(status?: ParentStatus, accountIds?: readonly string[]): ParentOrder[] {
    return this.parents
      .filter((parent) => !accountIds || accountIds.includes(parent.acctId))
      .filter((parent) => !status || parent.status === status)
      .map((parent) => ({ ...parent, signalParams: { ...parent.signalParams } }));
  }

  getParent(parentId: string): ParentDetail {
    const parent = this.findParentByGatewayId(parentId);
    if (!parent) {
      throw new ApiError(20002, '母单不存在', 404);
    }
    const progressSeries = this.gatewayProgress.get(parent.parentId) ?? Array.from({ length: 20 }, (_, i) => ({
      ts: parent.createdAt + i * 120_000,
      filled: Math.round((parent.filledQty * (i + 1)) / 20),
      benchmark: parent.benchmarkPrice,
    }));
    const gatewayChildren = this.orders
      .filter((item) => item.parentId === parent.parentId)
      .map((item): ChildOrder => ({ ...item, parentId: parent.parentId }));
    return {
      parent: { ...parent, signalParams: { ...parent.signalParams } },
      children: gatewayChildren.length > 0 ? gatewayChildren : childrenOf(parent),
      progressSeries,
    };
  }

  /** Validate a parent request without mutating the in-memory ledger. */
  validateCreateParent(input: CreateParentRequest): void {
    if (!input.name || !input.code) {
      throw new ApiError(10001, '名称与代码不能为空');
    }
    if (!this.accountCatalog.some((item) => item.acctId === input.acctId)) {
      throw new ApiError(10004, '账户不存在');
    }
    if (!Number.isInteger(input.targetQty) || input.targetQty <= 0) {
      throw new ApiError(10001, '目标数量必须为正整数');
    }
    if (input.side !== 'buy' && input.side !== 'sell') {
      throw new ApiError(10001, '母单方向无效');
    }
    if (input.benchmark !== 'TWAP' && input.benchmark !== 'POV' && input.benchmark !== 'VWAP' && input.benchmark !== 'SMART') {
      throw new ApiError(10001, '算法类型无效');
    }
    const startSeconds = clockSeconds(input.startTime);
    const endSeconds = clockSeconds(input.endTime);
    if (startSeconds === null || endSeconds === null || endSeconds <= startSeconds) {
      throw new ApiError(10001, '母单时间窗无效');
    }
    if (!this.codeCatalog.some((item) => item.code === input.code)) {
      throw new ApiError(10002, '标的不存在');
    }
    if (input.bizType === 'future') {
      throw new ApiError(10001, '期货账号暂不支持算法拆单');
    }
    const marginType = input.bizType === 'margin' ? input.marginType : null;
    if (input.bizType === 'margin' && !isMarginType(marginType)) {
      throw new ApiError(10001, '两融母单必须选择交易方向');
    }
    if (marginType && input.side !== (MARGIN_BUY_TYPES.has(marginType) ? 'buy' : 'sell')) {
      throw new ApiError(10001, '母单方向与两融交易方向不一致');
    }
  }

  createParent(input: CreateParentRequest, actor: string, parentIdOverride?: string): ParentOrder {
    this.validateCreateParent(input);
    const marginType = input.bizType === 'margin' ? input.marginType ?? null : null;
    const stamp = Date.now();
    const parent: ParentOrder = {
      parentId: parentIdOverride ?? this.nextId('P'),
      name: input.name,
      acctId: input.acctId,
      bizType: input.bizType,
      code: input.code,
      codeName: codeName(input.code),
      side: input.side,
      marginType,
      targetQty: input.targetQty,
      filledQty: 0,
      progressPpm: 0,
      status: 'PENDING',
      benchmarkPrice: PRICE_BASE[input.code] ?? '1000000',
      avgPrice: '0',
      slippagePpm: 0,
      createdAt: stamp,
      updatedAt: stamp,
      signalParams: {
        算法: input.benchmark,
        时间窗: `${input.startTime}-${input.endTime}`,
        价格上限: input.priceLimit || '未设置',
        ...(marginType ? { 两融方向: MARGIN_TYPE_TEXT[marginType] } : {}),
      },
    };
    this.parents = [parent, ...this.parents];
    this.emit(`parent:${parent.parentId}`, 'parent.updated', { ...parent });
    this.record(actor, 'createParent', parent.parentId, input.name, parent.acctId);
    return { ...parent, signalParams: { ...parent.signalParams } };
  }

  /** Mark a remotely enqueued create control as awaiting strategy confirmation. */
  markParentControlPending(parentId: string): ParentOrder {
    const parent = this.findParentByGatewayId(parentId);
    if (!parent) throw new ApiError(20002, '母单不存在', 404);
    this.pendingParentControls.set(parent.parentId, this.cloneParent(parent));
    parent.controlPending = true;
    delete parent.controlErrorCode;
    parent.updatedAt = Date.now();
    this.emit(`parent:${parent.parentId}`, 'parent.updated', { ...parent, signalParams: { ...parent.signalParams } });
    this.drainGatewayControlAcks(parent);
    return this.cloneParent(parent);
  }

  /** Restore the pre-action snapshot when the gateway RPC itself fails. */
  rollbackParentControl(parentId: string): ParentOrder {
    const parent = this.findParentByGatewayId(parentId);
    if (!parent) throw new ApiError(20002, '母单不存在', 404);
    const previous = this.pendingParentControls.get(parent.parentId);
    if (!previous) return this.cloneParent(parent);
    Object.assign(parent, this.cloneParent(previous));
    parent.controlPending = false;
    this.pendingParentControls.delete(parent.parentId);
    parent.updatedAt = Date.now();
    this.emit(`parent:${parent.parentId}`, 'parent.updated', { ...parent, signalParams: { ...parent.signalParams } });
    return this.cloneParent(parent);
  }

  parentAction(
    parentId: string,
    action: ParentAction,
    params: Record<string, unknown> | undefined,
    actor: string,
  ): ParentOrder {
    const parent = this.findParentByGatewayId(parentId);
    if (!parent) {
      throw new ApiError(20002, '母单不存在', 404);
    }
    if (!canTransition(parent.status, action)) {
      throw new ApiError(40003, '非法状态迁移');
    }
    let amendRemainingQty: number | undefined;
    if (action === 'amend') {
      const remainingQty = Number(params?.remainingQty);
      if (!Number.isInteger(remainingQty) || remainingQty <= 0) {
        throw new ApiError(40001, '剩余量必须为正整数');
      }
      amendRemainingQty = remainingQty;
    }
    // Capture every mutable field before amend/status changes so a rejected
    // CtrlAck or a failed gateway RPC can restore the complete parent view.
    this.pendingParentControls.set(parent.parentId, this.cloneParent(parent));
    if (action === 'amend') {
      const remainingQty = amendRemainingQty as number;
      parent.targetQty = parent.filledQty + remainingQty;
      parent.progressPpm = Math.round((parent.filledQty / parent.targetQty) * 1_000_000);
      if (typeof params?.priceLimit === 'string') {
        parent.signalParams['价格上限'] = params.priceLimit || '未设置';
      }
      if (typeof params?.timeWindow === 'string' && params.timeWindow.trim()) {
        parent.signalParams['时间窗'] = params.timeWindow.trim();
      }
    }
    parent.status = nextParentStatus(parent.status, action);
    parent.controlPending = true;
    delete parent.controlErrorCode;
    parent.updatedAt = Date.now();
    if (parent.status === 'FINISHED') {
      parent.filledQty = parent.targetQty;
      parent.progressPpm = 1_000_000;
    }
    this.emit(`parent:${parent.parentId}`, 'parent.updated', { ...parent });
    this.record(actor, `parent.${action}`, parentId, parent.name, parent.acctId);
    return { ...parent, signalParams: { ...parent.signalParams } };
  }

  listInstances(accountIds?: readonly string[]): T0Instance[] {
    return this.instances
      .filter((item) => !accountIds || accountIds.includes(item.acctId))
      .map((item) => ({ ...item }));
  }

  hasInstance(instanceId: string): boolean {
    return this.instances.some((item) => item.instanceId === instanceId);
  }

  /** Register the durable T0 row returned by trade-manager before live events arrive. */
  registerGatewayT0Instance(instance: T0Instance): void {
    const existing = this.instances.find((item) => item.instanceId === instance.instanceId);
    if (existing) {
      // Operational query is a durable snapshot and may lag the live report
      // stream. Never roll a newer local lifecycle/exposure projection back.
      if (instance.updatedAt >= existing.updatedAt) {
        Object.assign(existing, instance, { params: { ...instance.params } });
      }
    } else {
      this.instances = [{ ...instance, params: { ...instance.params } }, ...this.instances];
    }
    this.registerGatewayEntityAccount(instance.instanceId, instance.acctId);
  }

  /** Overlay live report-stream facts onto a durable operational-query detail. */
  mergeGatewayT0Detail(detail: T0Detail): T0Detail {
    this.registerGatewayT0Instance(detail.instance);
    const local = this.getInstance(detail.instance.instanceId);
    const liveOrders = new Map(local.children.map((order) => [order.orderId, order]));
    return {
      instance: { ...detail.instance, ...local.instance, params: { ...detail.instance.params, ...local.instance.params } },
      signals: local.signals.length > 0 ? local.signals : detail.signals.map((signal) => ({ ...signal })),
      exposureSeries: local.exposureSeries.length > 0 ? local.exposureSeries : detail.exposureSeries.map((point) => ({ ...point })),
      children: [
        ...local.children.filter((order) => !detail.children.some((item) => item.orderId === order.orderId)),
        ...detail.children.map((order) => liveOrders.get(order.orderId) ?? { ...order }),
      ],
    };
  }

  getInstance(instanceId: string): T0Detail {
    const instance = this.instances.find((item) => item.instanceId === instanceId);
    if (!instance) {
      throw new ApiError(20002, 'T0 实例不存在', 404);
    }
    const count = Math.min(instance.signalCount, 12);
    const recordedSignals = this.t0Signals.get(instance.instanceId) ?? [];
    const signals = recordedSignals.length > 0 ? recordedSignals.map((signal) => ({ ...signal })) : Array.from({ length: count }, (_, i) => ({
      ts: instance.updatedAt - (count - i) * 300_000,
      side: (i % 2 === 0 ? 'buy' : 'sell') as 'buy' | 'sell',
      price: PRICE_BASE[instance.code] ?? '1000000',
      qty: 100 * ((i % 4) + 1),
    }));
    const recordedExposure = this.t0ExposureSeries.get(instance.instanceId) ?? [];
    const exposureSeries = recordedExposure.length > 0 ? recordedExposure.map((point) => ({ ...point })) : Array.from({ length: 20 }, (_, i) => ({
      ts: instance.updatedAt - (20 - i) * 180_000,
      exposure: Math.round((instance.netExposure * (i + 1)) / 20),
    }));
    const liveChildren = this.orders
      .filter((order) => order.orderId !== instance.instanceId && order.parentId !== undefined &&
        parentIdKey(order.parentId) === parentIdKey(instance.instanceId))
      .map((order) => ({ ...order, parentId: order.parentId! }));
    const children: ChildOrder[] = liveChildren.length > 0 ? liveChildren : signals.slice(0, 4).map((signal, i) => ({
      orderId: `${instance.instanceId}-C${i + 1}`,
      clientOrderId: `${instance.instanceId}-CC${i + 1}`,
      parentId: instance.instanceId,
      acctId: instance.acctId,
      bizType: 'spot',
      code: instance.code,
      codeName: instance.codeName,
      side: signal.side,
      orderType: 'limit',
      price: signal.price,
      quantity: signal.qty,
      filledQty: signal.qty,
      avgPrice: signal.price,
      status: 'filled',
      createdAt: signal.ts,
      updatedAt: signal.ts,
    }));
    return { instance: { ...instance }, signals, exposureSeries, children };
  }

  /** Validate a T0 request before crossing the trade-manager process boundary. */
  validateCreateInstance(input: CreateT0Request): void {
    if (!this.accountCatalog.some((item) => item.acctId === input.acctId)) {
      throw new ApiError(10004, '账户不存在');
    }
    if (!this.codeCatalog.some((item) => item.code === input.code)) {
      throw new ApiError(10002, '标的不存在');
    }
    if (!Number.isInteger(input.baseQty) || input.baseQty <= 0) {
      throw new ApiError(10001, '底仓数量必须为正整数');
    }
    if (!Number.isInteger(input.buySignalPpm) || input.buySignalPpm < 0) {
      throw new ApiError(10001, '买入信号阈值必须为非负整数');
    }
    if (!Number.isInteger(input.sellSignalPpm) || input.sellSignalPpm < 0) {
      throw new ApiError(10001, '卖出信号阈值必须为非负整数');
    }
    const params = resolveT0Params(input);
    if (!Number.isInteger(params.qtyPerLevel) || params.qtyPerLevel <= 0) {
      throw new ApiError(10001, '单档下单量必须为正整数');
    }
    if (!Number.isInteger(params.maxDeviationQty) || params.maxDeviationQty < 0) {
      throw new ApiError(10001, '日内敞口上限必须为非负整数');
    }
    if (!Number.isInteger(params.bandStepPpm) || params.bandStepPpm <= 0) {
      throw new ApiError(10001, '价格保护带必须为正整数');
    }
    if (!Number.isInteger(params.bandLevels) || params.bandLevels < 1 || params.bandLevels > 20) {
      throw new ApiError(10001, '网格档位必须为 1 到 20');
    }
    if (
      !Number.isInteger(params.confidenceLowPpm) ||
      !Number.isInteger(params.confidenceHighPpm) ||
      params.confidenceLowPpm < 0 ||
      params.confidenceHighPpm > 1_000_000 ||
      params.confidenceLowPpm > params.confidenceHighPpm
    ) {
      throw new ApiError(10001, '信号置信度区间无效');
    }
    if (!Number.isInteger(params.signalStaleSeconds) || params.signalStaleSeconds <= 0) {
      throw new ApiError(10001, '信号有效期必须为正整数');
    }
    if (!/^([01]\d|2[0-3]):[0-5]\d$/.test(params.forcedCloseAt)) {
      throw new ApiError(10001, '强平时间格式应为 HH:mm');
    }
    if (
      !/^([01]\d|2[0-3]):[0-5]\d$/.test(params.startTime) ||
      !/^([01]\d|2[0-3]):[0-5]\d$/.test(params.endTime)
    ) {
      throw new ApiError(10001, '开始/结束时间格式应为 HH:mm');
    }
    if (params.endTime <= params.startTime) {
      throw new ApiError(10001, '结束时间必须晚于开始时间，按单个交易日执行');
    }
    if (
      !/^\d{4}-\d{2}-\d{2}$/.test(params.effectiveStartDate) ||
      !/^\d{4}-\d{2}-\d{2}$/.test(params.effectiveEndDate) ||
      params.effectiveEndDate < params.effectiveStartDate
    ) {
      throw new ApiError(10001, '生效日期区间无效');
    }
    if (!['builtin', 'ai', 'hybrid'].includes(params.signalSource)) {
      throw new ApiError(10001, '信号源类型无效');
    }
  }

  createInstance(input: CreateT0Request, actor: string, instanceIdOverride?: string): T0Instance {
    this.validateCreateInstance(input);
    const params = resolveT0Params(input);
    if (instanceIdOverride !== undefined && !/^T0-\d+$/.test(instanceIdOverride)) {
      throw new ApiError(20002, '交易管理器返回了无效 T0 实例号', 502);
    }
    const instance: T0Instance = {
      instanceId: instanceIdOverride ?? this.nextId('T0'),
      code: input.code,
      codeName: codeName(input.code),
      acctId: input.acctId,
      status: 'LOADED',
      baseQty: input.baseQty,
      buyQty: 0,
      sellQty: 0,
      netExposure: 0,
      exposureLimit: params.maxDeviationQty,
      tReturnPpm: 0,
      pnl: '0',
      signalCount: 0,
      forcedCloseAt: params.forcedCloseAt,
      params,
      updatedAt: Date.now(),
    };
    this.instances = [instance, ...this.instances];
    this.emit(`t0:${instance.instanceId}`, 't0.updated', { ...instance });
    this.record(actor, 'createInstance', instance.instanceId, input.code, instance.acctId);
    return { ...instance };
  }

  drainT0ControlAcks(instanceId: string): void {
    const numeric = instanceId.replace(/^T0-/i, '');
    const queued = this.pendingT0ControlAcks.get(instanceId) ?? this.pendingT0ControlAcks.get(numeric);
    if (!queued) return;
    this.pendingT0ControlAcks.delete(instanceId);
    this.pendingT0ControlAcks.delete(numeric);
    for (const ack of queued) this.ingestGatewayControlAck(ack);
  }

  /** Mark a command as dispatched without claiming that the strategy accepted it. */
  markT0ControlPending(instanceId: string, action: T0Action | 'create' = 'start'): T0Instance {
    const instance = this.instances.find((item) => item.instanceId === instanceId);
    if (!instance) throw new ApiError(20002, 'T0 实例不存在', 404);
    instance.controlPending = true;
    delete instance.controlErrorCode;
    this.pendingT0Controls.set(instanceId, action);
    instance.updatedAt = Date.now();
    this.emit(`t0:${instance.instanceId}`, 't0.updated', { ...instance });
    return { ...instance };
  }

  hasPendingT0Action(instanceId: string): boolean {
    const action = this.pendingT0Controls.get(instanceId);
    return action !== undefined && action !== 'create';
  }

  /** Restore a T0 projection when the manager RPC itself failed. */
  rollbackT0Control(instanceId: string): T0Instance {
    const instance = this.instances.find((item) => item.instanceId === instanceId);
    if (!instance) throw new ApiError(20002, 'T0 实例不存在', 404);
    delete instance.controlPending;
    delete instance.controlErrorCode;
    this.pendingT0Controls.delete(instanceId);
    instance.updatedAt = Date.now();
    this.emit(`t0:${instance.instanceId}`, 't0.updated', { ...instance });
    return { ...instance };
  }

  instanceAction(instanceId: string, action: T0Action, actor: string): T0Instance {
    const instance = this.instances.find((item) => item.instanceId === instanceId);
    if (!instance) {
      throw new ApiError(20002, 'T0 实例不存在', 404);
    }
    if (!canTransitionT0(instance.status, action)) {
      throw new ApiError(40003, '非法状态迁移');
    }
    instance.status = nextT0Status(instance.status, action);
    instance.updatedAt = Date.now();
    this.emit(`t0:${instance.instanceId}`, 't0.updated', { ...instance });
    this.record(actor, `t0.${action}`, instanceId, instance.code, instance.acctId);
    return { ...instance };
  }

  listAlerts(accountIds?: readonly string[]): RiskAlert[] {
    return this.alerts
      .filter((item) => !accountIds || (item.acctId !== undefined && accountIds.includes(item.acctId)))
      .map((item) => ({ ...item }));
  }

  /** 记录一条审计。供推送层回写越权订阅这类不经过账本的安全事件。 */
  audit(actor: string, action: string, target: string, detail: string, acctId?: string): void {
    this.record(actor, action, target, detail, acctId);
  }

  listAudits(accountIds?: readonly string[]): AuditLog[] {
    return this.audits
      .filter((item) => !accountIds || (item.acctId !== undefined && accountIds.includes(item.acctId)))
      .map((item) => ({ ...item }));
  }
}
