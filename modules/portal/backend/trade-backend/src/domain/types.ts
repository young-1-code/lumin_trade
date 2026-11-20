/** 与 trade-web `shared/types.ts` 对齐的领域类型。BFF 只持有这些形状，不定义第二套。 */

export type BizType = 'spot' | 'margin' | 'future';
export type Side = 'buy' | 'sell';
export type OrderType = 'limit' | 'counterparty' | 'queue' | 'market';
export type OrderStatus = 'pending' | 'submitted' | 'partial' | 'filled' | 'cancelled' | 'rejected';
export type MarginType =
  | 'collat_buy'
  | 'collat_sell'
  | 'fin_buy'
  | 'sec_sell'
  | 'buy_to_cover'
  | 'direct_repay';
export type FutureFlag = 'open_long' | 'open_short' | 'close_long' | 'close_short' | 'close_today';
export type ParentStatus = 'PENDING' | 'RUNNING' | 'PAUSED' | 'FINISHED';
export type ParentAction = 'start' | 'pause' | 'resume' | 'stop' | 'amend';
export type T0Status = 'LOADED' | 'RUNNING' | 'PAUSED' | 'FINISHED';
export type T0Action = 'start' | 'pause' | 'resume' | 'stop';
export type T0SignalSource = 'builtin' | 'ai' | 'hybrid';
export type AlertLevel = 'D0' | 'D1' | 'D2' | 'D5';

export interface Account {
  acctId: string;
  name: string;
  type: 'cash' | 'margin' | 'future';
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

export interface QuoteTick {
  ts: number;
  price: string;
  qty: number;
  side: Side;
  synthetic?: boolean;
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

/** trade_gateway lumin.gw.fanout 的 ExecutionReport 归一化形状。 */
export type GatewayReportType = 'ack' | 'fill' | 'cancelled' | 'cancel_rejected' | 'rejected';

export interface GatewayExecutionReport {
  reportSeq: string;
  clOrdId: string;
  clientOrderId?: string;
  /** Numeric parent id from the gateway wire report, when this is a child order. */
  parentId?: string;
  reportType: GatewayReportType;
  symbol?: string;
  acctId?: string;
  side?: Side;
  price?: string;
  qty?: number;
  filledQty?: number;
  avgFillPrice?: string;
  fillNo?: string;
  errorCode?: number;
  tsNs?: string;
}

/** Parent state projection streamed by query_gateway (ReportEvent.event_kind=2). */
export interface GatewayParentState {
  eventKind: 'parent_state';
  /** Kept optional for callers that inspect all decoded gateway events uniformly. */
  price?: string;
  parentId: string;
  state: number;
  termReason?: number;
  filledQty: number;
  avgFillPrice?: string;
  tsNs?: string;
}

/** Parent progress projection streamed by query_gateway (ReportEvent.event_kind=3). */
export interface GatewayParentProgress {
  eventKind: 'parent_progress';
  /** Kept optional for callers that inspect all decoded gateway events uniformly. */
  price?: string;
  parentId: string;
  targetQty: number;
  filledQty: number;
  avgFillPrice?: string;
  progressPpm: number;
  tsNs?: string;
}

/** Control acknowledgement from strategy_engine (ReportEvent.event_kind=4). */
export interface GatewayControlAck {
  eventKind: 'control_ack';
  /** Optional common field for callers that inspect decoded events uniformly. */
  price?: string;
  parentId: string;
  ctrlId: string;
  accepted: boolean;
  errorCode?: number;
  tsNs?: string;
}

/** T0EventMsg projection (ReportEvent.event_kind=5). */
export interface GatewayT0Event {
  eventKind: 't0_event';
  /** Common optional field retained for callers that inspect all events. */
  price?: string;
  parentId: string;
  event: number;
  signalId?: string;
  symbol?: string;
  direction?: number;
  deviationQty: number;
  carryQty: number;
  confidencePpm: number;
  armedMask: number;
  tsNs?: string;
}

/** ResvEvent projection (ReportEvent.event_kind=6). */
export interface GatewayReservationEvent {
  eventKind: 'reservation';
  /** Common optional field retained for callers that inspect all events. */
  price?: string;
  parentId: string;
  kind: number;
  event: number;
  delta: number;
  balance: number;
  errorCode?: number;
  requestId?: string;
  tsNs?: string;
}

export type GatewayReportEvent = GatewayExecutionReport | GatewayParentState | GatewayParentProgress | GatewayControlAck | GatewayT0Event | GatewayReservationEvent;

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
  /** True after a control RPC until strategy_engine emits CtrlAck. */
  controlPending?: boolean;
  /** Strategy rejection code from the latest failed control. */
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
  /** T0 策略累计盈亏，使用 1e-4 定点金额。 */
  pnl: string;
  signalCount: number;
  forcedCloseAt: string;
  params: T0Params;
  updatedAt: number;
  /** True while a T0 control command is waiting for the strategy event. */
  controlPending?: boolean;
  /** Strategy rejection code from the latest failed control. */
  controlErrorCode?: number;
}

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
  /** Current reference price used when creating the southbound strategy. */
  anchorPrice?: string;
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

export interface PlaceOrderRequest {
  /** Client generated correlation id used to reconcile asynchronous reports. */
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

export interface CreateT0Request {
  acctId: string;
  code: string;
  baseQty: number;
  buySignalPpm: number;
  sellSignalPpm: number;
  params?: Partial<T0Params>;
}

/** 下行帧，字段与前端 `Envelope` 一致。 */
export interface Envelope {
  seq: number;
  topic: string;
  type: string;
  ts: number;
  data: unknown;
}

export class ApiError extends Error {
  readonly code: number;
  readonly status: number;

  constructor(code: number, message: string, status = 400) {
    super(message);
    this.name = 'ApiError';
    this.code = code;
    this.status = status;
  }
}
