import type {
  AuditLog,
  BootData,
  CancelBatchFilter,
  CreateParentRequest,
  CreateT0Request,
  Fill,
  LoginResult,
  Order,
  OrderQuery,
  ParentAction,
  ParentDetail,
  ParentOrder,
  ParentStatus,
  PlaceOrderRequest,
  PositionsData,
  Quote,
  RiskAlert,
  T0Action,
  T0Detail,
  T0Instance,
  KlineBar,
  KlineInterval,
} from '../shared/types';

export class ApiError extends Error {
  readonly code: number;

  constructor(code: number, message: string) {
    super(message);
    this.name = 'ApiError';
    this.code = code;
  }
}

export interface LoginInput {
  username: string;
  password: string;
  totp: string;
}

export interface RestApi {
  login(input: LoginInput): Promise<LoginResult>;
  logout(): Promise<void>;
  boot(): Promise<BootData>;
  quotes(code: string): Promise<Quote>;
  bars(code: string, interval: KlineInterval, limit?: number): Promise<KlineBar[]>;
  placeOrder(input: PlaceOrderRequest): Promise<Order>;
  cancelOrder(orderId: string): Promise<void>;
  cancelBatch(filter: CancelBatchFilter): Promise<{ cancelled: number }>;
  listOrders(query: OrderQuery): Promise<Order[]>;
  listFills(date: string, acctId?: string): Promise<Fill[]>;
  positions(acctId: string): Promise<PositionsData>;
  listParents(query: { status?: ParentStatus }): Promise<ParentOrder[]>;
  getParent(parentId: string): Promise<ParentDetail>;
  createParent(input: CreateParentRequest): Promise<ParentOrder>;
  parentAction(
    parentId: string,
    action: ParentAction,
    params?: Record<string, unknown>,
  ): Promise<ParentOrder>;
  listInstances(date?: string): Promise<T0Instance[]>;
  getInstance(instanceId: string): Promise<T0Detail>;
  createT0(input: CreateT0Request): Promise<T0Instance>;
  instanceAction(instanceId: string, action: T0Action): Promise<T0Instance>;
  listRiskAlerts(date?: string): Promise<RiskAlert[]>;
  listAuditLogs(): Promise<AuditLog[]>;
}

export type EventListener = (topic: string, payload: unknown, type?: string) => void;

export interface EventSource {
  subscribe(listener: EventListener): () => void;
}
