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
import { ApiError, type LoginInput, type RestApi } from './client';
import { useSessionStore } from '../stores/session';

const API_BASE = (import.meta.env.VITE_API_BASE as string | undefined) ?? '';
const PREFIX = `${API_BASE}/api/v1`;

interface Envelope<T> {
  code: number;
  message: string;
  data: T;
}

async function request<T>(
  path: string,
  init: RequestInit = {},
  options: { idempotent?: boolean } = {},
): Promise<T> {
  const headers: Record<string, string> = {
    'Content-Type': 'application/json',
    ...(init.headers as Record<string, string> | undefined),
  };
  const token = useSessionStore.getState().token;
  if (token) {
    headers.Authorization = `Bearer ${token}`;
  }
  if (options.idempotent) {
    headers['Idempotency-Key'] = crypto.randomUUID();
  }
  const response = await fetch(`${PREFIX}${path}`, { ...init, headers });
  if (response.status === 204 || response.status === 304) {
    return undefined as T;
  }
  // 网关错误页/代理登录页可能返回 HTML，不能让 SyntaxError 绕过 ApiError。
  let body: Envelope<T> | null = null;
  try {
    body = (await response.json()) as Envelope<T>;
  } catch {
    body = null;
  }
  if (!response.ok || body === null || body.code !== 0) {
    throw new ApiError(body?.code ?? 50_000, body?.message ?? `HTTP ${response.status}`);
  }
  return body.data;
}

function query(params: Record<string, string | number | undefined>): string {
  const search = new URLSearchParams();
  for (const [key, value] of Object.entries(params)) {
    if (value !== undefined && value !== '') {
      search.set(key, String(value));
    }
  }
  const text = search.toString();
  return text ? `?${text}` : '';
}

export function createRealApi(): RestApi {
  return {
    login(input: LoginInput): Promise<LoginResult> {
      return request('/auth/login', { method: 'POST', body: JSON.stringify(input) });
    },
    logout() {
      return request('/auth/logout', { method: 'POST' });
    },
    boot() {
      return request<BootData>('/boot');
    },
    quotes(code: string) {
      return request<Quote>(`/quotes/${encodeURIComponent(code)}`);
    },
    bars(code: string, interval: KlineInterval, limit = 2_000) {
      return request<{ bars: KlineBar[] }>(`/market/bars${query({ symbol: code, interval, limit })}`).then((body) => body.bars);
    },
    placeOrder(input: PlaceOrderRequest) {
      return request<Order>(
        '/orders',
        { method: 'POST', body: JSON.stringify(input) },
        { idempotent: true },
      );
    },
    cancelOrder(orderId: string) {
      return request(`/orders/${encodeURIComponent(orderId)}`, { method: 'DELETE' });
    },
    cancelBatch(filter: CancelBatchFilter) {
      return request<{ cancelled: number }>(
        '/orders/cancel-batch',
        { method: 'POST', body: JSON.stringify(filter) },
        { idempotent: true },
      );
    },
    listOrders(q: OrderQuery) {
      return request<Order[]>(`/orders${query({ ...q })}`);
    },
    listFills(date: string, acctId?: string) {
      return request<Fill[]>(`/fills${query({ date, acctId })}`);
    },
    positions(acctId: string) {
      return request<PositionsData>(`/positions${query({ acct: acctId })}`);
    },
    listParents({ status }: { status?: ParentStatus }) {
      return request<ParentOrder[]>(`/parent-orders${query({ status })}`);
    },
    getParent(parentId: string) {
      return request<ParentDetail>(`/parent-orders/${encodeURIComponent(parentId)}`);
    },
    createParent(input: CreateParentRequest) {
      return request<ParentOrder>(
        '/parent-orders',
        { method: 'POST', body: JSON.stringify(input) },
        { idempotent: true },
      );
    },
    parentAction(parentId: string, action: ParentAction, params?: Record<string, unknown>) {
      return request<ParentOrder>(
        `/parent-orders/${encodeURIComponent(parentId)}/actions`,
        { method: 'POST', body: JSON.stringify({ action, ...params }) },
        { idempotent: true },
      );
    },
    listInstances(date?: string) {
      return request<T0Instance[]>(`/t0-instances${query({ date })}`);
    },
    getInstance(instanceId: string) {
      return request<T0Detail>(`/t0-instances/${encodeURIComponent(instanceId)}`);
    },
    createT0(input: CreateT0Request) {
      return request<T0Instance>(
        '/t0-instances',
        { method: 'POST', body: JSON.stringify(input) },
        { idempotent: true },
      );
    },
    instanceAction(instanceId: string, action: T0Action) {
      return request<T0Instance>(
        `/t0-instances/${encodeURIComponent(instanceId)}/actions`,
        { method: 'POST', body: JSON.stringify({ action }) },
        { idempotent: true },
      );
    },
    listRiskAlerts(date?: string) {
      return request<RiskAlert[]>(`/risk-alerts${query({ date })}`);
    },
    listAuditLogs() {
      return request<AuditLog[]>('/audit-logs');
    },
  };
}
