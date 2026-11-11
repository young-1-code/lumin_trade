export type AdminRole = 'admin' | 'risk';
export type AdminUser = { id: string; role: AdminRole };
export type ApiEnvelope<T> = { code: number; message: string; data: T; requestId: string };
export type AdminOverview = {
  snapshotAt: string;
  stale: boolean;
  metrics: { childRate: number; engines: { total: number; running: number }; push: { connections: number; p99Ms: number }; riskBlockedToday: number };
  abnormalAccounts: Array<{ id: string; status: string; heartbeatMs: number | null; reconnects: number }>;
  alerts: Array<{ id?: string; title?: string; detail?: string; state?: string }>;
  recentAudits: Array<{ id: string; action: string; target: string; time: string }>;
};

const baseUrl = (import.meta.env.VITE_ADMIN_API_URL as string | undefined)?.replace(/\/$/, '') ?? '';
let accessToken = window.localStorage.getItem('lumin-admin-token') ?? '';

async function request<T>(path: string, init: RequestInit = {}): Promise<T> {
  const headers = new Headers(init.headers);
  headers.set('content-type', 'application/json');
  if (accessToken) headers.set('authorization', `Bearer ${accessToken}`);
  const response = await fetch(`${baseUrl}${path}`, { ...init, headers });
  const payload = (await response.json()) as ApiEnvelope<T>;
  if (!response.ok || payload.code !== 0) throw new Error(payload.message || `管理端请求失败 (${response.status})`);
  return payload.data;
}

export const adminApi = {
  get enabled() { return Boolean(baseUrl); },
  get token() { return accessToken; },
  async login(username: string, password: string, totp: string) {
    const data = await request<{ accessToken: string; user: AdminUser }>('/admin/auth/login', { method: 'POST', body: JSON.stringify({ username, password, totp }) });
    accessToken = data.accessToken;
    window.localStorage.setItem('lumin-admin-token', accessToken);
    return data.user;
  },
  async logout() { if (accessToken) await request<null>('/admin/auth/logout', { method: 'POST' }); accessToken = ''; window.localStorage.removeItem('lumin-admin-token'); },
  overview: () => request<AdminOverview>('/admin/monitor/overview'),
  brokerConnections: () => request<Array<{ id: string; productId: string; broker: string; status: string; heartbeatMs: number | null; reconnects: number }>>('/admin/monitor/broker-connections'),
};
