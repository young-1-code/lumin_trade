export type AdminRole = 'admin' | 'risk';
export type AdminUser = { id: string; role: AdminRole; mustChangePassword?: boolean };
export type AdminApiError = Error & { code?: number; status?: number };
export type ApiEnvelope<T> = { code: number; message: string; data: T; requestId: string };
export type AdminAccount = { id: string; productId: string; broker: string; status: string; permissions: string[]; heartbeatMs: number | null; reconnects: number };
export type AdminProduct = { id: string; name: string; type: string; nav: string };
export type BrokerTemplate = { id: string; name: string; brokerType: string; protocolVersion: string };
export type AdminSettings = { marketSource: string; pushLagLineMs: number; tradeDay: string; calendar: Array<{ date: string; kind: string }> };
export type ManagedUser = { id: string; role: 'admin' | 'risk'; status: string; passwordChangeRequired?: boolean };
export type RiskVersion = { id: string; scope: string; state: string; payload: Record<string, unknown>; proposerId?: string; reviewerId?: string; publishedAt?: string };
export type BlacklistItem = { symbol: string; reason: string; createdAt?: string };
export type ApprovalConfig = { parentOrder: boolean; approverId: string };
export type AuditLog = { id: string; time: string; actor: string; role: string; ip?: string; action: string; target: string; result: string; before?: unknown; after?: unknown };
export type AdminAlert = { id?: string; title?: string; detail?: string; state?: string; assignee?: string; handlingNote?: string; handledBy?: string; handledAt?: string };
export type OpsEvidence = { ref?: string; kind?: string; source?: string; observedAt?: string; summary?: string; stale?: boolean };
export type OpsHypothesis = { description: string; confidence?: number; evidenceRefs?: string[] };
export type OpsDiagnosis = { diagnosisId?: string; incidentId?: string; summary?: string; impact?: string[]; hypotheses?: OpsHypothesis[]; recommendedChecks?: string[]; actionTaken?: boolean; modelName?: string; modelVersion?: string; createdAt?: string; evidenceRefs?: OpsEvidence[] };
export type OpsIncident = { id: string; incidentId?: string; title?: string; summary?: string; detail?: string; state?: string; severity?: string; service?: string; affectedServices?: string[]; firstSeenAt?: string; lastSeenAt?: string; occurredAt?: string; acknowledgedBy?: string; handlingNote?: string; stale?: boolean; evidenceCount?: number; currentDiagnosis?: OpsDiagnosis | null };
export type OpsIncidentList = { items: OpsIncident[]; total?: number; nextCursor?: string; snapshotAt?: string; stale?: boolean; agent?: OpsAgentSnapshot };
export type OpsTimelineItem = { id?: string; time?: string; type?: string; title?: string; detail?: string; severity?: string; evidenceRefs?: OpsEvidence[] };
export type OpsCheckRun = { id?: string; checkId?: string; target?: string; state?: string; result?: string; startedAt?: string; completedAt?: string; durationMs?: number; stale?: boolean; error?: string; dataSources?: Record<string, string> };
export type OpsAgentSnapshot = { state?: string; lastSeenAt?: string | null; cursor?: string | null; checks?: number | null; stale: boolean };
export type ManagementAccount = { id: string; role?: AdminRole; status: 'active' | 'locked' | string; passwordChangeRequired?: boolean; createdAt?: string | null; lastLoginAt?: string | null };
export type FundAccount = { id: string; productId: string; broker: string; status: string; permissions: string[]; heartbeatMs: number | null; reconnects: number };
export type TradingAccount = { id: string; name: string; status: string; fundAccountIds: string[]; fundAccounts: FundAccount[]; createdAt?: string };
export type AccountOpeningRequest = { id: string; accountType: 'fund' | 'trading' | string; name?: string; applicantName?: string; productId?: string | null; brokerType?: string; templateId?: string | null; connectionConfigId?: string | null; accountNoMasked?: string | null; permissions?: string[]; state: string; requestedBy?: string; reviewerId?: string | null; requestedAt?: string; reviewedAt?: string; updatedAt?: string; hasCredentials?: boolean };
export type Strategy = { id: string; name: string; productIds: string[]; accountIds?: string[]; status: string; createdAt?: string; updatedAt?: string };
export type AccountBinding = { id: string; accountType: 'fund' | 'trading' | string; accountId: string; productId?: string | null; strategyId?: string | null; status: string; createdAt?: string; updatedAt?: string };
export type ApprovalRecord = { id: string; targetType: string; targetId: string; action: string; state: string; actorId?: string | null; reviewerId?: string | null; reason?: string | null; createdAt: string };
export type ConnectionConfig = { id: string; name: string; templateId: string; brokerType: string; secretRef?: string; publicConfig?: Record<string, unknown>; state: string; version: number; createdAt?: string; updatedAt?: string };
export type ConfigVersion = { id: string; configType: string; version: number; state: string; payload: Record<string, unknown>; proposerId?: string | null; reviewerId?: string | null; publishedAt?: string | null; createdAt?: string; updatedAt?: string };
export type TradePerformance = { targetQty: number; filledQty: number; completionRate: number; childOrderCount: number; fillCount: number; filledNotional: number; avgPrice: number; benchmarkPrice: number; slippageBps: number; durationMs?: number; pnl?: number | null };
export type TradeParent = { id: string; name: string; type: 'split' | 't0' | string; accountId: string; fundAccountId: string; code: string; codeName: string; side: 'buy' | 'sell' | string; targetQty: number; filledQty: number; status: string; benchmarkPrice: number; avgPrice: number; slippageBps: number; createdAt: string; updatedAt: string; durationMs?: number; performance: TradePerformance };
export type TradeOrder = { id: string; parentId: string | null; fundAccountId: string; code: string; codeName: string; side: string; type: string; quantity: number; filledQty: number; price: number | null; avgPrice: number | null; status: string; createdAt: string };
export type TradeFill = { id: string; orderId: string; parentId?: string | null; fundAccountId: string; code: string; codeName: string; side: string; price: number; quantity: number; amount: number; tradedAt: string };
export type T0Projection = { id: string; parentId?: string; accountId: string; fundAccountId: string; code: string; codeName: string; status: string; baseQty: number; buyQty: number; sellQty: number; netExposure: number; returnBps: number; pnl: number; signalCount: number; updatedAt: string };
export type OpsMessage = { id: string; actor: string; direction: 'to-agent' | 'from-agent'; text: string; createdAt: string; state: string; modelName?: string; actionTaken?: boolean; requestId?: string };
export type OpsStreamEvent = { type: 'start' | 'delta' | 'done' | 'error' | 'end'; text?: string; reply?: OpsMessage & { diagnosis?: unknown }; message?: OpsMessage; readOnly?: boolean; actionTaken?: boolean; detail?: string };
export type EmergencyState = { global: string; accounts: Record<string, string> };
export type EngineSnapshot = { total: number; running: number; childRate: number };
export type PushSnapshot = { connections: number; p99Ms: number };
export type QuoteSnapshot = { name: string; state: string; lagMs: number };
export type DispatchRecord = { id: string; type: string; version: string; target: string; state: string; time: string };
export type AdminServiceStatus = { name: string; role?: string; state?: string; worker?: { state?: string; runCount?: number; lastRunAt?: string | null; lastError?: string | null } };
export type AdminOverview = {
  snapshotAt: string;
  stale: boolean;
  metrics: { childRate: number; engines: { total: number; running: number }; push: { connections: number; p99Ms: number }; riskBlockedToday: number };
  abnormalAccounts: Array<{ id: string; status: string; heartbeatMs: number | null; reconnects: number }>;
  alerts: Array<{ id?: string; title?: string; detail?: string; state?: string }>;
  recentAudits: Array<{ id: string; action: string; target: string; time: string }>;
  agent?: OpsAgentSnapshot;
};

const baseUrl = (import.meta.env.VITE_ADMIN_API_URL as string | undefined)?.replace(/\/$/, '') ?? '';
let accessToken = window.localStorage.getItem('lumin-admin-token') ?? '';
let currentUser: AdminUser | null = (() => {
  try {
    const value = JSON.parse(window.localStorage.getItem('lumin-admin-user') ?? 'null') as AdminUser | null;
    return value?.id && (value.role === 'admin' || value.role === 'risk') ? value : null;
  } catch {
    return null;
  }
})();

async function request<T>(path: string, init: RequestInit = {}): Promise<T> {
  const headers = new Headers(init.headers);
  headers.set('content-type', 'application/json');
  if (accessToken) headers.set('authorization', `Bearer ${accessToken}`);
  let response: Response;
  try {
    response = await fetch(`${baseUrl}${path}`, { ...init, headers });
  } catch {
    throw Object.assign(new Error('无法连接管理端服务，请确认 admin-backend 已启动'), { status: 0 }) as AdminApiError;
  }
  let payload: ApiEnvelope<T>;
  try {
    payload = (await response.json()) as ApiEnvelope<T>;
  } catch {
    throw Object.assign(new Error(`管理端服务返回了无效响应 (${response.status})`), { status: response.status }) as AdminApiError;
  }
  if (!response.ok || payload.code !== 0) {
    if (response.status === 401 || payload.code === 40101) {
      accessToken = '';
      currentUser = null;
      window.localStorage.removeItem('lumin-admin-token');
      window.localStorage.removeItem('lumin-admin-user');
      window.dispatchEvent(new Event('lumin-admin-session-expired'));
    }
    const failure = new Error(payload.message || `管理端请求失败 (${response.status})`) as AdminApiError;
    failure.code = payload.code;
    failure.status = response.status;
    throw failure;
  }
  return payload.data;
}

const command = <T>(path: string, method: 'POST' | 'PUT' | 'PATCH' | 'DELETE', body?: unknown) => request<T>(path, {
  method,
  headers: { 'idempotency-key': `admin-web-${Date.now()}-${Math.random().toString(36).slice(2)}` },
  ...(body === undefined ? {} : { body: JSON.stringify(body) }),
});

async function streamRequest(path: string, body: unknown, onEvent: (event: OpsStreamEvent) => void, signal?: AbortSignal): Promise<void> {
  const headers = new Headers({ 'content-type': 'application/json', 'accept': 'text/event-stream', 'idempotency-key': `admin-web-${Date.now()}-${Math.random().toString(36).slice(2)}` });
  if (accessToken) headers.set('authorization', `Bearer ${accessToken}`);
  const response = await fetch(`${baseUrl}${path}`, { method: 'POST', headers, body: JSON.stringify(body), signal });
  if (!response.ok || !response.body) {
    const payload = await response.json().catch(() => ({})) as ApiEnvelope<unknown>;
    throw Object.assign(new Error(payload.message || `管理端请求失败 (${response.status})`), { status: response.status, code: payload.code }) as AdminApiError;
  }
  const reader = response.body.getReader(); const decoder = new TextDecoder(); let buffer = '';
  let terminal = false;
  const consume = (chunk: string) => {
    buffer += chunk;
    let boundary;
    while ((boundary = buffer.indexOf('\n\n')) >= 0) {
      const frame = buffer.slice(0, boundary); buffer = buffer.slice(boundary + 2);
      const line = frame.split('\n').find((item) => item.startsWith('data:'));
      if (!line) continue;
      let event: OpsStreamEvent;
      try { event = JSON.parse(line.slice(5).trim()) as OpsStreamEvent; } catch { continue; }
      if (event.type === 'end' || event.type === 'error') terminal = true;
      onEvent(event);
    }
  };
  while (true) {
    const { value, done } = await reader.read();
    if (done) break;
    consume(decoder.decode(value, { stream: true }));
  }
  consume(decoder.decode());
  if (!terminal) throw Object.assign(new Error('流式连接提前结束'), { status: 502 }) as AdminApiError;
}

function toQuery(values: Record<string, string | undefined>): string {
  const search = new URLSearchParams();
  Object.entries(values).forEach(([key, value]) => { if (value) search.set(key, value); });
  const text = search.toString();
  return text ? `?${text}` : '';
}

function normalizeEvidence(value: any): OpsEvidence {
  if (typeof value === 'string') return { ref: value };
  return { ref: value?.ref ?? value?.evidence_ref, kind: value?.kind, source: value?.source, observedAt: value?.observedAt ?? value?.observed_at, summary: value?.summary, stale: value?.stale };
}

function normalizeDiagnosis(value: any): OpsDiagnosis {
  return {
    diagnosisId: value?.diagnosisId ?? value?.diagnosis_id,
    incidentId: value?.incidentId ?? value?.incident_id,
    summary: value?.summary,
    impact: value?.impact ?? value?.affected_services,
    hypotheses: (value?.hypotheses ?? []).map((item: any) => ({ description: item.description, confidence: item.confidence, evidenceRefs: item.evidenceRefs ?? item.evidence_refs })),
    recommendedChecks: value?.recommendedChecks ?? value?.recommended_checks,
    actionTaken: value?.actionTaken ?? value?.action_taken ?? false,
    modelName: value?.modelName ?? value?.model_name,
    modelVersion: value?.modelVersion ?? value?.model_version,
    createdAt: value?.createdAt ?? value?.created_at ?? value?.updated_at,
    evidenceRefs: (value?.evidenceRefs ?? value?.evidence_refs ?? []).map(normalizeEvidence),
  };
}

function normalizeIncident(value: any): OpsIncident {
  return {
    id: value?.id ?? value?.incidentId ?? value?.incident_id,
    incidentId: value?.incidentId ?? value?.incident_id ?? value?.id,
    title: value?.title,
    summary: value?.summary,
    detail: value?.detail ?? value?.description,
    state: value?.state ?? value?.status,
    severity: value?.severity,
    service: value?.service,
    affectedServices: value?.affectedServices ?? value?.affected_services,
    firstSeenAt: value?.firstSeenAt ?? value?.first_seen_at,
    lastSeenAt: value?.lastSeenAt ?? value?.last_seen_at ?? value?.updated_at,
    occurredAt: value?.occurredAt ?? value?.occurred_at,
    acknowledgedBy: value?.acknowledgedBy ?? value?.assignee ?? value?.acknowledged_by,
    handlingNote: value?.handlingNote ?? value?.resolution_note,
    stale: value?.stale,
    evidenceCount: value?.evidenceCount ?? (Array.isArray(value?.events) ? value.events.length : 0),
    currentDiagnosis: value?.currentDiagnosis ?? (value?.diagnoses?.[0] ? normalizeDiagnosis(value.diagnoses[0]) : null),
  };
}

function normalizeTimeline(value: any): OpsTimelineItem {
  return {
    id: value?.id ?? value?.event_id ?? value?.diagnosis_id,
    time: value?.time ?? value?.occurred_at ?? value?.updated_at ?? value?.received_at,
    type: value?.type ?? value?.event_type,
    title: value?.title ?? value?.check_id,
    detail: value?.detail ?? value?.summary ?? value?.message,
    severity: value?.severity,
    evidenceRefs: (value?.evidenceRefs ?? value?.evidence_refs ?? []).map(normalizeEvidence),
  };
}

export const adminApi = {
  // Empty baseUrl intentionally uses same-origin requests; Vite proxies /admin to admin-backend locally.
  get enabled() { return true; },
  get token() { return accessToken; },
  get user() { return currentUser; },
  async login(username: string, password: string, totp: string) {
    const data = await request<{ accessToken: string; mustChangePassword?: boolean; user: AdminUser }>('/admin/auth/login', { method: 'POST', body: JSON.stringify({ username, password, totp }) });
    data.user.mustChangePassword = Boolean(data.mustChangePassword ?? data.user.mustChangePassword);
    accessToken = data.accessToken;
    currentUser = data.user;
    window.localStorage.setItem('lumin-admin-token', accessToken);
    window.localStorage.setItem('lumin-admin-user', JSON.stringify(currentUser));
    return data.user;
  },
  async logout() { if (accessToken) await request<null>('/admin/auth/logout', { method: 'POST', headers: { 'idempotency-key': `admin-web-${Date.now()}-${Math.random().toString(36).slice(2)}` } }); this.clearLocalSession(); },
  async changePassword(oldPassword: string, newPassword: string) {
    const data = await request<{ id: string; mustChangePassword: boolean }>('/admin/auth/change-password', { method: 'POST', headers: { 'idempotency-key': `admin-web-${Date.now()}-${Math.random().toString(36).slice(2)}` }, body: JSON.stringify({ oldPassword, newPassword }) });
    if (currentUser) { currentUser = { ...currentUser, mustChangePassword: data.mustChangePassword }; window.localStorage.setItem('lumin-admin-user', JSON.stringify(currentUser)); }
    return data;
  },
  clearLocalSession() { accessToken = ''; currentUser = null; window.localStorage.removeItem('lumin-admin-token'); window.localStorage.removeItem('lumin-admin-user'); },
  managementAccounts: () => request<ManagementAccount[]>('/admin/management-accounts'),
  createManagementAccount: (body: { login: string; initialPassword: string; totp?: string }) => command<ManagementAccount>('/admin/management-accounts', 'POST', body),
  updateManagementAccount: (id: string, body: { status: 'active' | 'locked' }) => command<ManagementAccount>(`/admin/management-accounts/${encodeURIComponent(id)}`, 'PATCH', body),
  deleteManagementAccount: (id: string) => command<{ id: string; deleted: boolean }>(`/admin/management-accounts/${encodeURIComponent(id)}`, 'DELETE'),
  kickManagementAccount: (id: string) => command<{ id: string; kicked: boolean }>(`/admin/management-accounts/${encodeURIComponent(id)}/kick`, 'POST'),
  fundAccounts: () => request<FundAccount[]>('/admin/fund-accounts'),
  createFundAccount: (body: { id: string; productId?: string; broker?: string; permissions?: string[] }) => command<FundAccount>('/admin/fund-accounts', 'POST', body),
  updateFundAccount: (id: string, body: Record<string, unknown>) => command<FundAccount>(`/admin/fund-accounts/${encodeURIComponent(id)}`, 'PATCH', body),
  deleteFundAccount: (id: string) => command<{ id: string; deleted: boolean }>(`/admin/fund-accounts/${encodeURIComponent(id)}`, 'DELETE'),
  tradingAccounts: () => request<TradingAccount[]>('/admin/trading-accounts'),
  createTradingAccount: (body: { id?: string; name: string; fundAccountIds?: string[] }) => command<TradingAccount>('/admin/trading-accounts', 'POST', body),
  updateTradingAccount: (id: string, body: { name?: string; status?: string }) => command<TradingAccount>(`/admin/trading-accounts/${encodeURIComponent(id)}`, 'PATCH', body),
  updateTradingAccountPermissions: (id: string, permissions: string[]) => command<TradingAccount>(`/admin/trading-accounts/${encodeURIComponent(id)}/permissions`, 'PUT', { permissions }),
  deleteTradingAccount: (id: string) => command<{ id: string; deleted: boolean }>(`/admin/trading-accounts/${encodeURIComponent(id)}`, 'DELETE'),
  bindFundAccounts: (id: string, fundAccountIds: string[]) => command<TradingAccount>(`/admin/trading-accounts/${encodeURIComponent(id)}/fund-accounts`, 'POST', { fundAccountIds }),
  unbindFundAccount: (id: string, fundAccountId: string) => command<TradingAccount>(`/admin/trading-accounts/${encodeURIComponent(id)}/fund-accounts/${encodeURIComponent(fundAccountId)}`, 'DELETE'),
  accountOpeningRequests: (query: { state?: string; accountType?: string } = {}) => request<{ items: AccountOpeningRequest[]; total: number }>(`/admin/account-opening-requests${toQuery(query)}`),
  createAccountOpeningRequest: (body: Record<string, unknown>) => command<AccountOpeningRequest>('/admin/account-opening-requests', 'POST', body),
  reviewAccountOpeningRequest: (id: string, body: { action: 'approve' | 'reject'; reviewerId: string; reviewerPassword: string; reason?: string }) => command<AccountOpeningRequest>(`/admin/account-opening-requests/${encodeURIComponent(id)}/review`, 'POST', body),
  provisionAccountOpeningRequest: (id: string, body: { connected?: boolean } = {}) => command<AccountOpeningRequest>(`/admin/account-opening-requests/${encodeURIComponent(id)}/provision`, 'POST', body),
  strategies: () => request<Strategy[]>('/admin/strategies'),
  createStrategy: (body: { id?: string; name: string; productIds?: string[]; productId?: string }) => command<Strategy>('/admin/strategies', 'POST', body),
  updateStrategy: (id: string, body: Record<string, unknown>) => command<Strategy>(`/admin/strategies/${encodeURIComponent(id)}`, 'PATCH', body),
  accountBindings: (query: { accountId?: string; productId?: string; strategyId?: string } = {}) => request<AccountBinding[]>(`/admin/account-bindings${toQuery(query)}`),
  bindAccount: (body: { accountType: string; accountId: string; productId?: string; strategyId?: string }) => command<AccountBinding>('/admin/account-bindings', 'POST', body),
  unbindAccount: (id: string) => command<AccountBinding>(`/admin/account-bindings/${encodeURIComponent(id)}`, 'DELETE'),
  tradeParents: (query: { type?: string; status?: string } = {}) => request<{ items: TradeParent[]; total: number }>(`/admin/trades/parent-orders${toQuery(query)}`),
  tradeParent: (id: string) => request<{ parent: TradeParent; children: TradeOrder[]; fills: TradeFill[]; performance: TradePerformance }>(`/admin/trades/parent-orders/${encodeURIComponent(id)}`),
  tradePerformance: (id: string) => request<TradePerformance>(`/admin/trades/parent-orders/${encodeURIComponent(id)}/performance`),
  tradeT0: () => request<{ items: T0Projection[]; total: number }>('/admin/trades/t0'),
  tradeOrders: (query: { parentId?: string; status?: string } = {}) => request<{ items: TradeOrder[]; total: number }>(`/admin/trades/orders${toQuery(query)}`),
  tradeFills: (query: { parentId?: string } = {}) => request<{ items: TradeFill[]; total: number }>(`/admin/trades/fills${toQuery(query)}`),
  opsMessages: () => request<{ items: OpsMessage[]; total: number }>('/admin/ops/agent/messages'),
  sendOpsMessage: (text: string) => command<{ message: OpsMessage; reply: OpsMessage }>('/admin/ops/agent/messages', 'POST', { text }),
  sendOpsMessageStream: (text: string, onEvent: (event: OpsStreamEvent) => void, signal?: AbortSignal) => streamRequest('/admin/ops/agent/messages/stream', { text }, onEvent, signal),
  overview: () => request<AdminOverview>('/admin/monitor/overview'),
  brokerConnections: () => request<AdminAccount[]>('/admin/monitor/broker-connections'),
  accounts: () => request<AdminAccount[]>('/admin/accounts'),
  createAccount: (body: { id: string; productId: string; broker?: string; permissions?: string[] }) => command<AdminAccount>('/admin/accounts', 'POST', body),
  accountAction: (id: string, body: { action: 'reconnect' | 'disable' | 'enable'; reviewerId?: string; reviewerPassword?: string }) => command<{ commandId: string; account: AdminAccount }>(`/admin/accounts/${encodeURIComponent(id)}/actions`, 'POST', body),
  updateAccountPermissions: (id: string, permissions: string[]) => command<AdminAccount>(`/admin/accounts/${encodeURIComponent(id)}/permissions`, 'PUT', { permissions }),
  testAccountConnectivity: (id: string) => command<{ commandId: string; accountId: string; state: string; changedProductionState: boolean }>(`/admin/accounts/${encodeURIComponent(id)}/connectivity-test`, 'POST'),
  products: () => request<AdminProduct[]>('/admin/products'),
  createProduct: (body: { name: string; type?: string }) => command<AdminProduct>('/admin/products', 'POST', body),
  brokerTemplates: () => request<BrokerTemplate[]>('/admin/broker-templates'),
  createBrokerTemplate: (body: Record<string, unknown>) => command<BrokerTemplate>('/admin/broker-templates', 'POST', body),
  updateBrokerTemplate: (id: string, body: Record<string, unknown>) => command<BrokerTemplate>(`/admin/broker-templates/${encodeURIComponent(id)}`, 'PATCH', body),
  connectionConfigs: () => request<ConnectionConfig[]>('/admin/connection-configs'),
  createConnectionConfig: (body: Record<string, unknown>) => command<ConnectionConfig>('/admin/connection-configs', 'POST', body),
  updateConnectionConfig: (id: string, body: Record<string, unknown>) => command<ConnectionConfig>(`/admin/connection-configs/${encodeURIComponent(id)}`, 'PATCH', body),
  publishConnectionConfig: (id: string) => command<{ config: ConnectionConfig; dispatch: DispatchRecord }>(`/admin/connection-configs/${encodeURIComponent(id)}/publish`, 'POST'),
  approvalRecords: (query: { targetType?: string; targetId?: string; state?: string } = {}) => request<{ items: ApprovalRecord[]; total: number }>(`/admin/approval-records${toQuery(query)}`),
  configVersions: (query: { configType?: string; state?: string } = {}) => request<{ items: ConfigVersion[]; total: number }>(`/admin/config/versions${toQuery(query)}`),
  createConfigVersion: (body: { id?: string; configType: string; version?: number; payload: Record<string, unknown>; state?: string }) => command<ConfigVersion>('/admin/config/versions', 'POST', body),
  reviewConfigVersion: (id: string, body: { action: 'approve' | 'reject'; reviewerId: string; reviewerPassword: string; reason?: string }) => command<ConfigVersion>(`/admin/config/versions/${encodeURIComponent(id)}/review`, 'POST', body),
  publishConfigVersion: (id: string) => command<{ configVersion: ConfigVersion; dispatch: DispatchRecord }>(`/admin/config/versions/${encodeURIComponent(id)}/publish`, 'POST'),
  users: () => request<ManagedUser[]>('/admin/users'),
  createUser: (body: { login: string; role: 'admin' | 'risk'; initialPassword: string }) => command<{ id: string; role: string }>('/admin/users', 'POST', body),
  updateUser: (id: string, body: { role?: 'admin' | 'risk'; status?: string }) => command<ManagedUser>(`/admin/users/${encodeURIComponent(id)}`, 'PATCH', body),
  kickUser: (id: string) => command<{ userId: string; kicked: boolean }>(`/admin/users/${encodeURIComponent(id)}/kick`, 'POST'),
  settings: () => request<AdminSettings>('/admin/settings'),
  updateSettings: (body: Partial<Pick<AdminSettings, 'marketSource' | 'pushLagLineMs' | 'tradeDay'>>) => command<AdminSettings>('/admin/settings', 'PUT', body),
  codes: () => request<Array<{ symbol: string; name: string; state: string }>>('/admin/codes'),
  addCode: (body: { symbol: string; name?: string; state: string }) => command<{ symbol: string; name: string; state: string }>('/admin/codes', 'POST', body),
  publishCodes: (version: string) => command<{ version: string; count: number }>(`/admin/codes/${encodeURIComponent(version)}/publish`, 'POST'),
  riskThresholds: () => request<RiskVersion[]>('/admin/risk/thresholds'),
  createRiskThreshold: (body: { scope: string; payload: Record<string, unknown> }) => command<RiskVersion>('/admin/risk/thresholds', 'POST', body),
  reviewRiskThreshold: (id: string, body: { action: 'approve' | 'reject'; reviewerId: string; reviewerPassword: string }) => command<RiskVersion>(`/admin/risk/thresholds/${encodeURIComponent(id)}/review`, 'POST', body),
  blacklist: () => request<BlacklistItem[]>('/admin/risk/blacklist'),
  addBlacklist: (body: { symbol: string; reason: string }) => command<BlacklistItem>('/admin/risk/blacklist', 'POST', body),
  removeBlacklist: (symbol: string) => command<null>(`/admin/risk/blacklist/${encodeURIComponent(symbol)}`, 'DELETE'),
  approvalConfig: () => request<ApprovalConfig>('/admin/approval/config'),
  updateApprovalConfig: (body: ApprovalConfig) => command<ApprovalConfig>('/admin/approval/config', 'PUT', body),
  auditLogs: () => request<{ items: AuditLog[]; total: number }>('/admin/audit-logs'),
  exportAudit: (body: { actor?: string }) => command<{ exportId: string; state: string; rows: number; downloadUrl: string }>('/admin/audit-logs/export', 'POST', body),
  alerts: () => request<AdminAlert[]>('/admin/alerts'),
  claimAlert: (id: string) => command<AdminAlert>(`/admin/alerts/${encodeURIComponent(id)}/claim`, 'POST'),
  handleAlert: (id: string, note: string) => command<AdminAlert>(`/admin/alerts/${encodeURIComponent(id)}/handle`, 'POST', { note }),
  async incidents() {
    const value = await request<OpsIncidentList | OpsIncident[]>('/admin/incidents');
    if (Array.isArray(value)) return value.map(normalizeIncident);
    return { ...value, items: (value.items ?? []).map(normalizeIncident) };
  },
  async incident(id: string) { return normalizeIncident(await request<OpsIncident>(`/admin/incidents/${encodeURIComponent(id)}`)); },
  async incidentTimeline(id: string) {
    const value = await request<{ items?: unknown[] } | unknown[]>(`/admin/incidents/${encodeURIComponent(id)}/timeline`);
    return (Array.isArray(value) ? value : value.items ?? []).map(normalizeTimeline);
  },
  async incidentDiagnoses(id: string) {
    const value = await request<{ items?: unknown[] } | unknown[]>(`/admin/incidents/${encodeURIComponent(id)}/diagnosis`);
    return (Array.isArray(value) ? value : value.items ?? []).map(normalizeDiagnosis);
  },
  async checkRuns() {
    const value = await request<{ items?: unknown[] } | unknown[]>('/admin/monitor/check-runs');
    return (Array.isArray(value) ? value : value.items ?? []).map((item: any): OpsCheckRun => ({ id: item.id ?? item.check_run_id, checkId: item.checkId ?? item.check_id, target: item.target, state: item.state, result: item.result, startedAt: item.startedAt ?? item.started_at, completedAt: item.completedAt ?? item.completed_at ?? item.finished_at, durationMs: item.durationMs ?? item.duration_ms, stale: item.stale, error: item.error, dataSources: item.dataSources ?? item.data_sources }));
  },
  agent: () => request<OpsAgentSnapshot>('/admin/monitor/agent'),
  async ackIncident(id: string) { return normalizeIncident(await command<any>(`/admin/incidents/${encodeURIComponent(id)}/ack`, 'POST')); },
  async resolveIncident(id: string, note: string) { return normalizeIncident(await command<any>(`/admin/incidents/${encodeURIComponent(id)}/resolve`, 'POST', { note })); },
  emergencyState: () => request<EmergencyState>('/admin/emergency/state'),
  globalEmergency: (body: { action: 'stop' | 'resume'; reviewerId: string; reviewerPassword: string }) => command<{ commandId: string; state: string; reviewerId: string }>('/admin/emergency/global-stop', 'POST', body),
  freezeAccount: (id: string, body: { reviewerId: string; reviewerPassword: string }) => command<{ accountId: string; state: string; reviewerId: string }>(`/admin/emergency/accounts/${encodeURIComponent(id)}/freeze`, 'POST', body),
  engine: () => request<EngineSnapshot>('/admin/monitor/engine'),
  flowParents: () => request<unknown[]>('/admin/monitor/flow/parents'),
  push: () => request<PushSnapshot>('/admin/monitor/push'),
  services: () => request<AdminServiceStatus[]>('/admin/monitor/services'),
  hosts: () => request<unknown[]>('/admin/monitor/hosts'),
  quotes: () => request<QuoteSnapshot[]>('/admin/monitor/quotes'),
  dispatches: () => request<DispatchRecord[]>('/admin/config/dispatches'),
  retryDispatch: (id: string) => command<DispatchRecord>(`/admin/config/dispatches/${encodeURIComponent(id)}/retry`, 'POST'),
};
