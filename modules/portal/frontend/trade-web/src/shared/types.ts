export type BizType = 'spot' | 'margin' | 'future';
export type Side = 'buy' | 'sell';
export type OrderType = 'limit' | 'counterparty' | 'queue' | 'market';
export type OrderStatus =
  | 'pending'
  | 'submitted'
  | 'partial'
  | 'filled'
  | 'cancelled'
  | 'rejected';
export type MarginType =
  | 'collat_buy'
  | 'collat_sell'
  | 'fin_buy'
  | 'sec_sell'
  | 'buy_to_cover'
  | 'direct_repay';
export type FutureFlag =
  | 'open_long'
  | 'open_short'
  | 'close_long'
  | 'close_short'
  | 'close_today';
export type ErrorCategory = 'param' | 'counterparty' | 'risk' | 'permission' | 'system';

export type ParentStatus = 'PENDING' | 'RUNNING' | 'PAUSED' | 'FINISHED';
export type ParentAction = 'start' | 'pause' | 'resume' | 'stop' | 'amend';
export type T0Status = 'LOADED' | 'RUNNING' | 'PAUSED' | 'FINISHED';
export type T0Action = 'start' | 'pause' | 'resume' | 'stop';
export type T0SignalSource = 'builtin' | 'ai' | 'hybrid';
export type AlertLevel = 'D0' | 'D1' | 'D2' | 'D5';

/** WS `risk:{acct}` 的标准化事件；字段对齐《风控设计规则》§8.2。 */
export interface RiskEvent {
  eventId: string;
  level: AlertLevel;
  rule: string;
  code?: number;
  message: string;
  ts: number;
  detail?: Record<string, string>;
}

export interface Envelope<T = unknown> {
  seq: number;
  topic: string;
  /** 事件类型，如 quote.snapshot / quote.tick / order.fill（《通信数据结构设计》§5.2）。 */
  type: string;
  ts: number;
  data: T;
}

export interface Account {
  acctId: string;
  name: string;
  /** Legacy cash/margin values remain supported; futures is a separate account type. */
  type: 'cash' | 'margin' | 'future';
  /** Account-level trading mode; optional for older sessions. */
  bizType?: BizType;
}

export interface CodeInfo {
  code: string;
  name: string;
  market: 'SH' | 'SZ' | 'CFFEX';
  lotSize: number;
}

export interface QuoteLevel {
  price: string;
  qty: number;
}

export interface Quote {
  code: string;
  last: string;
  prevClose: string;
  changePpm: number;
  bids: QuoteLevel[];
  asks: QuoteLevel[];
  ts: number;
}

/** 逐笔成交（V1 由 BFF 快照差分合成，synthetic=true）。 */
export interface QuoteTick {
  ts: number;
  price: string;
  qty: number;
  side: Side;
  synthetic?: boolean;
}

export type KlineInterval = '1m' | '5m' | '30m' | '60m' | '1d';

/** K-line service Bar. Integer and nanosecond fields stay strings over REST/WS. */
export interface KlineBar {
  symbol: string;
  interval: KlineInterval;
  trading_day: string;
  bucket_start_ns: string;
  bucket_end_ns: string;
  open_e4: string;
  high_e4: string;
  low_e4: string;
  close_e4: string;
  volume: string;
  amount_e4: string;
  source_seq_first: string;
  source_seq_last: string;
  status: 'normal' | 'partial' | 'source_degraded' | 'corrected' | string;
  is_final: boolean;
  version: number;
  updated_ts_ns: string;
  quality: string;
}

export interface Order {
  orderId: string;
  clientOrderId: string;
  parentId?: string;
  acctId: string;
  bizType: BizType;
  code: string;
  codeName: string;
  side: Side;
  orderType: OrderType;
  price: string | null;
  quantity: number;
  filledQty: number;
  avgPrice: string | null;
  status: OrderStatus;
  rejectReason?: string;
  errorCode?: number;
  errorCategory?: ErrorCategory;
  createdAt: number;
  updatedAt: number;
}

export interface Fill {
  fillId: string;
  orderId: string;
  acctId: string;
  code: string;
  codeName: string;
  side: Side;
  price: string;
  quantity: number;
  amount: string;
  tradedAt: number;
}

export interface Position {
  acctId: string;
  code: string;
  codeName: string;
  qty: number;
  availableQty: number;
  avgCost: string;
  last: string;
  marketValue: string;
  pnl: string;
  pnlPpm: number;
}

export interface Funds {
  acctId: string;
  available: string;
  frozen: string;
  marketValue: string;
  totalAsset: string;
}

export interface MarginDebt {
  acctId: string;
  debtBalance: string;
  interest: string;
  maintenanceRatioPpm: number;
}

export interface PositionsData {
  positions: Position[];
  funds: Funds;
  marginDebt: MarginDebt | null;
}

export interface ParentOrder {
  parentId: string;
  name: string;
  acctId: string;
  bizType: BizType;
  code: string;
  codeName: string;
  side: Side;
  /** 两融母单的具体委托方向；现货母单为空。 */
  marginType?: MarginType | null;
  targetQty: number;
  filledQty: number;
  progressPpm: number;
  status: ParentStatus;
  /** The latest control is waiting for strategy_engine CtrlAck. */
  controlPending?: boolean;
  /** Error code from the latest rejected strategy control. */
  controlErrorCode?: number;
  benchmarkPrice: string;
  avgPrice: string;
  slippagePpm: number;
  createdAt: number;
  updatedAt: number;
  signalParams: Record<string, string>;
}

export interface ChildOrder extends Order {
  parentId: string;
}

export interface ProgressPoint {
  ts: number;
  filled: number;
  benchmark: string;
}

export interface ParentDetail {
  parent: ParentOrder;
  children: ChildOrder[];
  progressSeries: ProgressPoint[];
}

export interface T0Instance {
  instanceId: string;
  code: string;
  codeName: string;
  acctId: string;
  status: T0Status;
  baseQty: number;
  buyQty: number;
  sellQty: number;
  netExposure: number;
  exposureLimit: number;
  tReturnPpm: number;
  /** T0 策略累计盈亏，使用与 Position.pnl 相同的 1e-4 定点金额。 */
  pnl: string;
  signalCount: number;
  forcedCloseAt: string;
  params: T0Params;
  updatedAt: number;
}

/** T0 创建后随实例保存的策略参数。比例类字段统一使用 ppm。 */
export interface T0Params {
  effectiveStartDate: string;
  effectiveEndDate: string;
  startTime: string;
  endTime: string;
  buySignalPpm: number;
  sellSignalPpm: number;
  qtyPerLevel: number;
  maxDeviationQty: number;
  bandStepPpm: number;
  bandLevels: number;
  confidenceLowPpm: number;
  confidenceHighPpm: number;
  signalStaleSeconds: number;
  panicMovePpm: number;
  forcedCloseAt: string;
  signalSource: T0SignalSource;
}

export interface T0Signal {
  ts: number;
  side: Side;
  price: string;
  qty: number;
}

export interface ExposurePoint {
  ts: number;
  exposure: number;
}

export interface T0Detail {
  instance: T0Instance;
  signals: T0Signal[];
  exposureSeries: ExposurePoint[];
  children: ChildOrder[];
}

export interface RiskAlert {
  alertId: string;
  level: AlertLevel;
  acctId?: string;
  code?: string;
  rule: string;
  message: string;
  ts: number;
  read: boolean;
}

export interface AuditLog {
  logId: string;
  actor: string;
  acctId?: string;
  action: string;
  target: string;
  detail: string;
  ts: number;
}

export interface BootData {
  accounts: Account[];
  codes: CodeInfo[];
  watchlist: string[];
  orders: Order[];
  serverTime: number;
}

export interface LoginResult {
  user: { userId: string; name: string; roles: string[] };
  token: string;
  wsToken: string;
  accounts: Account[];
}

export interface PlaceOrderRequest {
  /** Client generated correlation id; keeps optimistic and gateway rows stable. */
  clientOrderId?: string;
  acctId: string;
  bizType: BizType;
  code: string;
  side: Side;
  orderType: OrderType;
  price: string | null;
  quantity: number;
  marginType?: MarginType | null;
  futureFlag?: FutureFlag | null;
}

export interface OrderQuery {
  date: 'today' | string;
  acctId?: string;
  status?: OrderStatus;
}

export interface CancelBatchFilter {
  acctId?: string;
  ids?: string[];
  bizType?: BizType;
  code?: string;
}

export interface CreateParentRequest {
  name: string;
  acctId: string;
  bizType: BizType;
  code: string;
  side: Side;
  /** 两融母单的具体委托方向；现货母单不传。 */
  marginType?: MarginType | null;
  targetQty: number;
  benchmark: 'TWAP' | 'POV' | 'VWAP' | 'SMART';
  startTime: string;
  endTime: string;
  priceLimit: string;
}

export interface AmendParentRequest {
  /** 改单后的剩余未成交量；目标量由后端按已成交量重算。 */
  remainingQty: number;
  /** 价格约束描述，空串表示不限。 */
  priceLimit: string;
  /** 算法时间窗，如 09:30-14:30；留空表示不变。 */
  timeWindow?: string;
}

export interface CreateT0Request {
  acctId: string;
  code: string;
  baseQty: number;
  buySignalPpm: number;
  sellSignalPpm: number;
  /** 新版详细参数；省略时由后端填充默认值，兼容旧客户端。 */
  params?: Partial<T0Params>;
}
