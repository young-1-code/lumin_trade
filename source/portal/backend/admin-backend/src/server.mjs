import { createServer } from 'node:http';
import { randomBytes, randomUUID, scryptSync, timingSafeEqual } from 'node:crypto';

const PORT = Number(process.env.PORT || 19991);
const HOST = process.env.HOST || '127.0.0.1';
const ACCESS_TTL_MS = 15 * 60 * 1000;

const hash = (value, salt = randomBytes(16).toString('hex')) => `${salt}:${scryptSync(value, salt, 32).toString('hex')}`;
const verify = (value, encoded) => {
  const [salt, digest] = String(encoded).split(':');
  if (!salt || !digest) return false;
  const actual = scryptSync(value, salt, 32);
  const expected = Buffer.from(digest, 'hex');
  return expected.length === actual.length && timingSafeEqual(actual, expected);
};

const now = () => new Date().toISOString();
const users = new Map([
  ['wangmin', { id: 'wangmin', role: 'admin', passwordHash: hash('admin-password-2026'), totp: '000000', status: 'active' }],
  ['zhangwei', { id: 'zhangwei', role: 'risk', passwordHash: hash('risk-password-2026'), totp: '000000', status: 'active' }],
  ['lina', { id: 'lina', role: 'risk', passwordHash: hash('risk-password-2026'), totp: '000000', status: 'active' }],
]);

const state = {
  sessions: new Map(), idempotency: new Map(), audits: [], alerts: [],
  products: [{ id: 'P001', name: '星辰1号', type: '股票多头', nav: '1.0000' }],
  accounts: [{ id: 'A1001', productId: 'P001', broker: 'LDP', status: 'ok', permissions: ['现货', '两融'], heartbeatMs: 40, reconnects: 0 }],
  templates: [{ id: 'TPL-LDP', name: 'LDP-生产', brokerType: 'LDP', protocolVersion: 'LDP 1.0', front: '***' }, { id: 'TPL-CTP', name: 'CTP-生产', brokerType: 'CTP', protocolVersion: 'CTP 6.7', front: '***' }],
  settings: { marketSource: '主行情源', pushLagLineMs: 300, tradeDay: '2026-10-12', calendar: [{ date: '2026-10-12', kind: '交易日' }, { date: '2026-10-17', kind: '休市' }] },
  riskVersions: [{ id: 'v20261012-01', scope: '全部产品', state: '生效中', payload: { fundPct: 5, priceBandPct: 1, limitBlock: true } }],
  blacklist: [{ symbol: '600123', reason: '停牌期间禁止买入' }], codes: [], marginPool: [], approvals: { parentOrder: false, approverId: 'zhangwei' },
  emergency: { global: 'RUNNING', accounts: new Map() }, dispatches: [],
  metrics: { childRate: 320, engines: { total: 8, running: 8 }, push: { connections: 24, p99Ms: 87 }, riskBlockedToday: 12 },
};

const json = async (req) => {
  let body = ''; for await (const chunk of req) body += chunk;
  if (!body) return {};
  try { return JSON.parse(body); } catch { throw error(42201, '请求体不是有效 JSON'); }
};
const error = (code, message, status = code === 40101 ? 401 : code === 40301 ? 403 : code >= 40900 && code < 41000 ? 409 : 422) => Object.assign(new Error(message), { code, status });
const send = (res, status, body) => { res.writeHead(status, { 'content-type': 'application/json; charset=utf-8', 'cache-control': 'no-store' }); res.end(JSON.stringify(body)); };
const ok = (data, requestId) => ({ code: 0, message: 'ok', data, requestId });
const route = (method, pattern, path) => { const a = pattern.split('/').filter(Boolean), b = path.split('/').filter(Boolean); if (a.length !== b.length) return null; const params = {}; for (let i = 0; i < a.length; i += 1) { if (a[i].startsWith(':')) params[a[i].slice(1)] = decodeURIComponent(b[i]); else if (a[i] !== b[i]) return null; } return params; };

function audit(actor, action, target, result, before = null, after = null) {
  state.audits.unshift({ id: randomUUID(), time: now(), actor: actor.id, role: actor.role, ip: actor.ip, action, target, result, before, after });
}
function tokenFor(user) { const token = randomBytes(32).toString('base64url'); state.sessions.set(token, { userId: user.id, role: user.role, createdAt: Date.now(), lastSeen: Date.now() }); return token; }
function actor(req) {
  const token = String(req.headers.authorization || '').replace(/^Bearer\s+/i, ''); const session = state.sessions.get(token);
  if (!session || Date.now() - session.lastSeen > 15 * 60 * 1000) throw error(40101, '登录已失效');
  session.lastSeen = Date.now(); return { ...users.get(session.userId), ip: req.socket.remoteAddress || 'unknown', token };
}
function requireRole(user, roles) { if (!roles.includes(user.role)) throw error(40301, '无权执行此操作'); }
function requireReviewer(user, body, requiredRole = null) {
  if (!body.reviewerId || !body.reviewerPassword) throw error(42202, '敏感操作必须提供复核人和复核密码');
  const reviewer = users.get(body.reviewerId); if (!reviewer || reviewer.id === user.id || reviewer.status !== 'active') throw error(40302, '复核人无效');
  if (requiredRole && reviewer.role !== requiredRole) throw error(40303, '复核人角色不符合要求');
  if (!verify(body.reviewerPassword, reviewer.passwordHash)) throw error(40304, '复核认证失败');
  return reviewer;
}
function idempotent(req, actorUser) { const key = req.headers['idempotency-key']; if (!key) throw error(42203, '写请求必须携带 Idempotency-Key'); const k = `${actorUser.id}:${key}`; if (state.idempotency.has(k)) return state.idempotency.get(k); return { key: k }; }
function finishIdempotent(record, value) { if (record?.key) state.idempotency.set(record.key, value); }

async function dispatch(req, res) {
  const requestId = req.headers['x-request-id'] || randomUUID(); const url = new URL(req.url, `http://${req.headers.host || 'localhost'}`); const path = url.pathname;
  if (req.method === 'GET' && path === '/healthz') return send(res, 200, ok({ status: 'ok', time: now() }, requestId));
  if (req.method === 'POST' && path === '/admin/auth/login') {
    const body = await json(req); const user = users.get(body.username);
    if (!user || user.status !== 'active' || !verify(body.password || '', user.passwordHash) || body.totp !== user.totp) throw error(40101, '账号、密码或动态口令错误');
    const token = tokenFor(user); audit({ ...user, ip: req.socket.remoteAddress }, '登录', user.id, '成功'); return send(res, 200, ok({ accessToken: token, expiresIn: ACCESS_TTL_MS / 1000, user: { id: user.id, role: user.role } }, requestId));
  }
  if (req.method === 'POST' && path === '/admin/auth/logout') { const user = actor(req); state.sessions.delete(user.token); audit(user, '退出登录', user.id, '成功'); return send(res, 200, ok(null, requestId)); }
  const user = actor(req); const body = ['POST', 'PUT', 'PATCH', 'DELETE'].includes(req.method) ? await json(req) : {};
  const q = Object.fromEntries(url.searchParams.entries());
  const get = (pattern, fn, roles = ['admin', 'risk']) => { const p = route('GET', pattern, path); if (!p || req.method !== 'GET') return null; requireRole(user, roles); return fn(p, q); };
  const write = (verb, pattern, fn, roles = ['admin', 'risk']) => { const p = route(verb, pattern, path); if (!p || req.method !== verb) return null; requireRole(user, roles); return fn(p, body, user); };
  let result;
  if ((result = get('/admin/monitor/overview', () => ok({ snapshotAt: now(), stale: false, metrics: state.metrics, abnormalAccounts: state.accounts.filter((a) => a.status !== 'ok'), alerts: state.alerts.slice(0, 5), recentAudits: state.audits.slice(0, 5) }, requestId)))) {}
  else if ((result = get('/admin/monitor/broker-connections', () => ok(state.accounts, requestId)))) {}
  else if ((result = get('/admin/monitor/engine', () => ok({ ...state.metrics.engines, childRate: state.metrics.childRate }, requestId)))) {}
  else if ((result = get('/admin/users', () => ok([...users.values()].map(({ passwordHash, totp, ...u }) => u), requestId), ['admin']))) {}
  else if ((result = get('/admin/products', () => ok(state.products, requestId), ['admin']))) {}
  else if ((result = get('/admin/accounts', () => ok(state.accounts, requestId), ['admin']))) {}
  else if ((result = get('/admin/broker-templates', () => ok(state.templates.map(({ front, ...t }) => t), requestId), ['admin']))) {}
  else if ((result = get('/admin/settings', () => ok(state.settings, requestId), ['admin']))) {}
  else if ((result = get('/admin/risk/thresholds', () => ok(state.riskVersions, requestId), ['risk']))) {}
  else if ((result = get('/admin/risk/blacklist', () => ok(state.blacklist, requestId), ['risk']))) {}
  else if ((result = get('/admin/approval/config', () => ok(state.approvals, requestId), ['risk']))) {}
  else if ((result = get('/admin/audit-logs', () => ok({ items: state.audits, total: state.audits.length }, requestId), ['risk']))) {}
  else if ((result = get('/admin/alerts', () => ok(state.alerts, requestId)))) {}
  else if ((result = get('/admin/emergency/state', () => ok({ global: state.emergency.global, accounts: Object.fromEntries(state.emergency.accounts) }, requestId), ['risk']))) {}
  else if ((result = write('POST', '/admin/users', (_, b, u) => { const idem = idempotent(req, u); if (idem.data) return idem.data; if (!b.login || users.has(b.login)) throw error(40901, '用户已存在'); const item = { id: b.login, role: b.role === 'risk' ? 'risk' : 'admin', passwordHash: hash(b.initialPassword || randomUUID()), totp: '000000', status: 'active' }; users.set(item.id, item); const data = { id: item.id, role: item.role }; audit(u, '新建用户', item.id, '已生效', null, data); const out = ok(data, requestId); finishIdempotent(idem, out); return out; }, ['admin']))) {}
  else if ((result = write('POST', '/admin/products', (_, b, u) => { const idem = idempotent(req, u); if (idem.data) return idem.data; if (!b.name) throw error(42201, '产品名称不能为空'); const item = { id: `P${String(state.products.length + 1).padStart(3, '0')}`, name: b.name, type: b.type || '股票多头', nav: '1.0000' }; state.products.push(item); audit(u, '新建产品', item.id, '已生效', null, item); const out = ok(item, requestId); finishIdempotent(idem, out); return out; }, ['admin']))) {}
  else if ((result = write('PATCH', '/admin/users/:id', (p, b, u) => { const item = users.get(p.id); if (!item) throw error(42204, '用户不存在'); const before = { role: item.role, status: item.status }; if (b.role) item.role = b.role; if (b.status) item.status = b.status; audit(u, '修改用户', p.id, '已生效', before, { role: item.role, status: item.status }); return ok({ id: item.id, role: item.role, status: item.status }, requestId); }, ['admin']))) {}
  else if ((result = write('POST', '/admin/users/:id/kick', (p, _, u) => { const item = users.get(p.id); if (!item) throw error(42204, '用户不存在'); for (const [token, session] of state.sessions) if (session.userId === p.id) state.sessions.delete(token); audit(u, '强制下线', p.id, '已生效'); return ok({ userId: p.id, kicked: true }, requestId); }, ['admin']))) {}
  else if ((result = write('POST', '/admin/accounts', (_, b, u) => { if (!b.id || state.accounts.some((x) => x.id === b.id)) throw error(40901, '资金账户已存在'); if (!b.productId || !state.products.some((x) => x.id === b.productId)) throw error(42204, '产品不存在'); const item = { id: b.id, productId: b.productId, broker: b.broker || 'LDP', status: 'ok', permissions: b.permissions || ['现货'], heartbeatMs: null, reconnects: 0 }; state.accounts.push(item); audit(u, '新建资金账户', item.id, '已生效', null, item); return ok(item, requestId); }, ['admin']))) {}
  else if ((result = write('PUT', '/admin/settings', (_, b, u) => { const before = structuredClone(state.settings); Object.assign(state.settings, { marketSource: b.marketSource ?? state.settings.marketSource, pushLagLineMs: Number(b.pushLagLineMs ?? state.settings.pushLagLineMs), tradeDay: b.tradeDay ?? state.settings.tradeDay }); audit(u, '保存系统参数', 'settings', '已生效', before, state.settings); return ok(state.settings, requestId); }, ['admin']))) {}
  else if ((result = write('POST', '/admin/risk/thresholds', (_, b, u) => { const id = `v${new Date().toISOString().slice(0, 10).replaceAll('-', '')}-${String(state.riskVersions.length + 1).padStart(2, '0')}`; const item = { id, scope: b.scope || '全部产品', state: '待复核', payload: b.payload || {}, proposerId: u.id }; state.riskVersions.unshift(item); audit(u, '提交风控阈值', id, '待复核', null, item); return ok(item, requestId); }, ['risk']))) {}
  else if ((result = write('POST', '/admin/risk/thresholds/:id/review', (p, b, u) => { const item = state.riskVersions.find((x) => x.id === p.id); if (!item) throw error(42204, '风控版本不存在'); const reviewer = requireReviewer(u, b, 'risk'); if (item.proposerId === reviewer.id) throw error(40302, '不能复核自己发起的版本'); const before = item.state; if (b.action === 'reject') item.state = '已驳回'; else { state.riskVersions.filter((x) => x.state === '生效中').forEach((x) => { x.state = '已归档'; }); item.state = '生效中'; item.reviewerId = reviewer.id; item.publishedAt = now(); state.dispatches.unshift({ id: randomUUID(), type: 'risk', version: item.id, target: 'trade_gateway', state: '已生效', time: now() }); } audit(u, '复核风控阈值', item.id, item.state, before, item); return ok(item, requestId); }, ['risk']))) {}
  else if ((result = get('/admin/codes', () => ok(state.codes, requestId), ['admin']))) {}
  else if ((result = write('POST', '/admin/codes', (_, b, u) => { if (!b.symbol || !b.state) throw error(42201, '标的和状态不能为空'); if (state.codes.some((x) => x.symbol === b.symbol)) throw error(40901, '标的已登记'); const item = { symbol: b.symbol, name: b.name || '', state: b.state }; state.codes.push(item); audit(u, '登记代码表矫正', item.symbol, '草稿', null, item); return ok(item, requestId); }, ['admin']))) {}
  else if ((result = write('POST', '/admin/codes/:version/publish', (p, _, u) => { if (!state.codes.length) throw error(42201, '没有待发布代码表'); const version = `${p.version}-${state.codes.length}`; state.dispatches.unshift({ id: randomUUID(), type: 'codes', version, target: 'trade_gateway', state: '已生效', time: now() }); audit(u, '发布代码表', version, '已生效', null, state.codes); return ok({ version, count: state.codes.length }, requestId); }, ['admin']))) {}
  else if ((result = write('POST', '/admin/risk/blacklist', (_, b, u) => { if (!b.symbol || !b.reason) throw error(42201, '标的和原因不能为空'); if (state.blacklist.some((x) => x.symbol === b.symbol)) throw error(40901, '标的已在禁买名单'); const item = { symbol: b.symbol, reason: b.reason, createdAt: now() }; state.blacklist.push(item); audit(u, '加入禁买名单', item.symbol, '已生效', null, item); return ok(item, requestId); }, ['risk']))) {}
  else if ((result = write('DELETE', '/admin/risk/blacklist/:symbol', (p, _, u) => { const i = state.blacklist.findIndex((x) => x.symbol === p.symbol); if (i < 0) throw error(42204, '禁买标的不存在'); const [item] = state.blacklist.splice(i, 1); audit(u, '移出禁买名单', item.symbol, '已生效', item, null); return ok(null, requestId); }, ['risk']))) {}
  else if ((result = write('POST', '/admin/risk/margin-pool/sync', (_, b, u) => { state.marginPool = Array.isArray(b.items) ? b.items : state.marginPool; const version = `pool-${Date.now()}`; state.dispatches.unshift({ id: randomUUID(), type: 'margin-pool', version, target: 'trade_gateway', state: '已生效', time: now() }); audit(u, '同步两融标的池', version, '已下发', null, { count: state.marginPool.length }); return ok({ version, count: state.marginPool.length }, requestId); }, ['risk']))) {}
  else if ((result = write('PUT', '/admin/approval/config', (_, b, u) => { const before = structuredClone(state.approvals); state.approvals = { parentOrder: Boolean(b.parentOrder), approverId: b.approverId || state.approvals.approverId }; audit(u, '保存审批流', 'approval', '已生效', before, state.approvals); return ok(state.approvals, requestId); }, ['risk']))) {}
  else if ((result = get('/admin/config/dispatches', () => ok(state.dispatches, requestId)))) {}
  else if ((result = write('POST', '/admin/config/dispatches/:id/retry', (p, _, u) => { const item = state.dispatches.find((x) => x.id === p.id); if (!item) throw error(42204, '下发记录不存在'); item.state = '已生效'; item.time = now(); audit(u, '重试配置下发', item.id, '已生效'); return ok(item, requestId); }, ['admin']))) {}
  else if ((result = write('POST', '/admin/alerts/:id/handle', (p, b, u) => { const a = state.alerts.find((x) => x.id === p.id); if (!a) throw error(42204, '告警不存在'); a.state = 'RESOLVED'; a.handlingNote = b.note || ''; a.handledBy = u.id; a.handledAt = now(); audit(u, '处理告警', a.id, '已关闭', null, a); return ok(a, requestId); }))) {}
  else if ((result = get('/admin/monitor/push', () => ok(state.metrics.push, requestId)))) {}
  else if ((result = get('/admin/monitor/flow/parents', () => ok([], requestId)))) {}
  else if ((result = get('/admin/monitor/services', () => ok([], requestId)))) {}
  else if ((result = get('/admin/monitor/hosts', () => ok([], requestId)))) {}
  else if ((result = get('/admin/monitor/quotes', () => ok([{ name: '主行情源', state: '在线', lagMs: 38 }, { name: '备用行情源', state: '待命', lagMs: 54 }], requestId)))) {}
  else if ((result = write('POST', '/admin/audit-logs/export', (_, b, u) => { const exportId = randomUUID(); const rows = state.audits.filter((x) => !b.actor || x.actor === b.actor); audit(u, '导出 CSV', 'audit-logs', '已留痕', null, { exportId, rows: rows.length, filter: b }); return ok({ exportId, state: 'READY', rows: rows.length, downloadUrl: `/admin/audit-logs/exports/${exportId}` }, requestId); }, ['risk']))) {}
  else if ((result = get('/admin/audit-logs/exports/:id', (p) => ok({ exportId: p.id, state: 'READY', contentType: 'text/csv', rows: state.audits }, requestId), ['risk']))) {}
  else if ((result = write('POST', '/admin/emergency/global-stop', (_, b, u) => { const reviewer = requireReviewer(u, b); const before = state.emergency.global; state.emergency.global = b.action === 'resume' ? 'RUNNING' : 'STOPPED'; const commandId = randomUUID(); audit(u, b.action === 'resume' ? '恢复运行' : '全局紧急停止', 'global', '已复核', before, state.emergency.global); return ok({ commandId, state: state.emergency.global, reviewerId: reviewer.id }, requestId); }, ['risk']))) {}
  else if ((result = write('POST', '/admin/emergency/accounts/:id/freeze', (p, b, u) => { const a = state.accounts.find((x) => x.id === p.id); if (!a) throw error(42204, '资金账户不存在'); const reviewer = requireReviewer(u, b); const before = a.status; a.status = 'frozen'; state.emergency.accounts.set(a.id, 'FROZEN'); audit(u, '冻结账户', a.id, '已复核', before, 'frozen'); return ok({ accountId: a.id, state: 'FROZEN', reviewerId: reviewer.id }, requestId); }, ['risk']))) {}
  else if ((result = write('POST', '/admin/alerts/:id/claim', (p, _, u) => { const a = state.alerts.find((x) => x.id === p.id); if (!a) throw error(42204, '告警不存在'); a.state = 'CLAIMED'; a.assignee = u.id; audit(u, '认领告警', a.id, '已生效'); return ok(a, requestId); }))) {}
  else if ((result = write('POST', '/admin/accounts/:id/actions', (p, b, u) => { const a = state.accounts.find((x) => x.id === p.id); if (!a) throw error(42204, '资金账户不存在'); if (b.action === 'disable') requireReviewer(u, b); const before = a.status; if (b.action === 'reconnect') { a.status = 'ok'; a.reconnects += 1; } else if (b.action === 'disable') a.status = 'disabled'; else if (b.action === 'enable') a.status = 'ok'; else throw error(42201, '不支持的账户操作'); audit(u, `账户${b.action}`, a.id, '已受理', before, a.status); return ok({ commandId: randomUUID(), account: a }, requestId); }, ['admin']))) {}
  else throw error(40401, '接口不存在', 404);
  return send(res, 200, result);
}

const server = createServer((req, res) => dispatch(req, res).catch((err) => send(res, err.status || 500, { code: err.code || 50000, message: err.message || '内部错误', data: null, requestId: req.headers['x-request-id'] || randomUUID() })));
if (process.argv[1] === new URL(import.meta.url).pathname) server.listen(PORT, HOST, () => console.log(`admin-BFF listening on http://${HOST}:${PORT}`));
export { server, state, users, hash };
