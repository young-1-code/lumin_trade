import { createServer } from 'node:http';
import { randomBytes, randomUUID, scryptSync, timingSafeEqual } from 'node:crypto';
import { controlPlaneMetrics, controlPlaneReadiness, createControlPlaneWorker, roleHasWorker } from './control-plane.mjs';

const PORT = Number(process.env.PORT || 19991);
const HOST = process.env.HOST || '127.0.0.1';
const ACCESS_TTL_MS = 15 * 60 * 1000;
const OPS_AGENT_STALE_MS = Number(process.env.OPS_AGENT_STALE_MS || 60_000);
const IS_MAIN = process.argv[1] === new URL(import.meta.url).pathname;
const VALID_ROLES = new Set(['api', 'worker', 'all']);
const ADMIN_BACKEND_ROLE = VALID_ROLES.has(process.env.ADMIN_BACKEND_ROLE || '')
  ? process.env.ADMIN_BACKEND_ROLE
  : (IS_MAIN ? 'all' : 'api');
const CONTROL_PLANE_INTERVAL_MS = Number(process.env.CONTROL_PLANE_INTERVAL_MS || 5_000);
// Internal service authentication is deliberately separate from admin/risk user sessions.
// Production deployments must override this with a secret delivered by the service identity layer.
const OPS_AGENT_TOKEN = process.env.OPS_AGENT_SERVICE_TOKEN || 'ops-agent-local-dev';
const OPS_AGENT_URL = String(process.env.OPS_AGENT_URL || 'http://127.0.0.1:19992').replace(/\/$/, '');
const OPS_AGENT_TIMEOUT_MS = Number(process.env.OPS_AGENT_TIMEOUT_MS || 10_000);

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
  ['admin', { id: 'admin', role: 'admin', passwordHash: hash('admin123'), totp: '000000', status: 'active' }],
  ['risk', { id: 'risk', role: 'risk', passwordHash: hash('risk123'), totp: '000000', status: 'active' }],
  ['lina', { id: 'lina', role: 'risk', passwordHash: hash('risk123'), totp: '000000', status: 'active' }],
]);

const state = {
  sessions: new Map(), idempotency: new Map(), audits: [], alerts: [],
  products: [{ id: 'P001', name: '星辰1号', type: '股票多头', nav: '1.0000' }],
  accounts: [{ id: 'A1001', productId: 'P001', broker: 'LDP', status: 'ok', permissions: ['现货', '两融'], heartbeatMs: 40, reconnects: 0 }],
  tradingAccounts: [
    { id: 'TRD-001', name: '星河增强交易账号', status: 'active', fundAccountIds: ['A1001'], createdAt: now() },
  ],
  templates: [{ id: 'TPL-LDP', name: 'LDP-生产', brokerType: 'LDP', protocolVersion: 'LDP 1.0', front: '***' }, { id: 'TPL-CTP', name: 'CTP-生产', brokerType: 'CTP', protocolVersion: 'CTP 6.7', front: '***' }],
  settings: { marketSource: '主行情源', pushLagLineMs: 300, tradeDay: '2026-10-12', calendar: [{ date: '2026-10-12', kind: '交易日' }, { date: '2026-10-17', kind: '休市' }] },
  riskVersions: [{ id: 'v20261012-01', scope: '全部产品', state: '生效中', payload: { fundPct: 5, priceBandPct: 1, limitBlock: true } }],
  blacklist: [{ symbol: '600123', reason: '停牌期间禁止买入' }], codes: [], marginPool: [], approvals: { parentOrder: false, approverId: 'risk' },
  emergency: { global: 'RUNNING', accounts: new Map() }, dispatches: [],
  metrics: { childRate: 320, engines: { total: 8, running: 8 }, push: { connections: 24, p99Ms: 87 }, riskBlockedToday: 12 },
  // Agent-owned monitoring projection. In production this is backed by ops_monitor;
  // the development implementation keeps the same API semantics in memory.
  ops: {
    events: new Map(),
    incidents: new Map(),
    diagnoses: new Map(),
    checkRuns: [],
    messages: [{ id: 'msg-boot', actor: 'ops-agent', direction: 'from-agent', text: 'OPS Agent 已连接，等待管理端指令。', createdAt: now(), state: 'acknowledged' }],
    agent: { state: 'UNKNOWN', lastSeenAt: null, cursor: null, checks: null, stale: true },
  },
  // 管理端的只读交易投影。生产环境由 trade-backend / event stream 提供；开发环境保留同形状数据，
  // 让管理端的查询、详情和绩效链路可以独立联调。
  trades: {
    parentOrders: [
      { id: 'PO-20261114-001', name: '茅台拆单买入', type: 'split', accountId: 'TRD-001', fundAccountId: 'A1001', code: '600519', codeName: '贵州茅台', side: 'buy', targetQty: 50000, filledQty: 32000, status: 'running', benchmarkPrice: 1688, avgPrice: 1688.2, slippageBps: -1.2, createdAt: now(), updatedAt: now(), durationMs: 24 * 60 * 1000 },
      { id: 'PO-20261114-002', name: '平安 T0 做差', type: 't0', accountId: 'TRD-001', fundAccountId: 'A1001', code: '000001', codeName: '平安银行', side: 'sell', targetQty: 20000, filledQty: 20000, status: 'finished', benchmarkPrice: 11.4, avgPrice: 11.42, slippageBps: 1.8, createdAt: new Date(Date.now() - 86400000).toISOString(), updatedAt: new Date(Date.now() - 3600000).toISOString(), durationMs: 2 * 60 * 60 * 1000 },
    ],
    orders: [
      { id: 'ORD-1001', parentId: 'PO-20261114-001', fundAccountId: 'A1001', code: '600519', codeName: '贵州茅台', side: 'buy', type: 'limit', quantity: 10000, filledQty: 10000, price: 1688, avgPrice: 1688, status: 'filled', createdAt: now() },
      { id: 'ORD-1002', parentId: 'PO-20261114-001', fundAccountId: 'A1001', code: '600519', codeName: '贵州茅台', side: 'buy', type: 'limit', quantity: 12000, filledQty: 8000, price: 1688.5, avgPrice: 1688.25, status: 'partial', createdAt: now() },
      { id: 'ORD-DIRECT-01', parentId: null, fundAccountId: 'A1001', code: '300750', codeName: '宁德时代', side: 'sell', type: 'direct', quantity: 200, filledQty: 0, price: 256, avgPrice: null, status: 'submitted', createdAt: now() },
    ],
    fills: [
      { id: 'FILL-1001', orderId: 'ORD-1001', parentId: 'PO-20261114-001', fundAccountId: 'A1001', code: '600519', codeName: '贵州茅台', side: 'buy', price: 1688, quantity: 10000, amount: 16880000, tradedAt: now() },
      { id: 'FILL-1002', orderId: 'ORD-1002', parentId: 'PO-20261114-001', fundAccountId: 'A1001', code: '600519', codeName: '贵州茅台', side: 'buy', price: 1688.25, quantity: 8000, amount: 13506000, tradedAt: now() },
    ],
    t0Instances: [
      { id: 'T0-3001', parentId: 'PO-20261114-002', accountId: 'TRD-001', fundAccountId: 'A1001', code: '000001', codeName: '平安银行', status: 'running', baseQty: 2000, buyQty: 2000, sellQty: 2000, netExposure: 0, returnBps: 19.2, pnl: 38400, signalCount: 32, updatedAt: now() },
    ],
  },
  controlPlane: {
    role: ADMIN_BACKEND_ROLE,
    worker: { state: 'STOPPED', runCount: 0, lastRunAt: null, lastError: null, observed: null },
  },
};

const controlPlaneWorker = createControlPlaneWorker({ state, intervalMs: CONTROL_PLANE_INTERVAL_MS });

const json = async (req) => {
  let body = ''; for await (const chunk of req) body += chunk;
  if (!body) return {};
  try { return JSON.parse(body); } catch { throw error(42201, '请求体不是有效 JSON'); }
};
const error = (code, message, status = code === 40101 ? 401 : code === 40301 ? 403 : code >= 40900 && code < 41000 ? 409 : 422) => Object.assign(new Error(message), { code, status });
const send = (res, status, body) => { res.writeHead(status, { 'content-type': 'application/json; charset=utf-8', 'cache-control': 'no-store' }); res.end(JSON.stringify(body)); };
const sendText = (res, status, body, contentType = 'text/plain; version=0.0.4; charset=utf-8') => { res.writeHead(status, { 'content-type': contentType, 'cache-control': 'no-store' }); res.end(body); };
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
function agentAuthorized(req) {
  const token = String(req.headers['x-ops-agent-token'] || '').trim();
  if (!token || token !== OPS_AGENT_TOKEN) throw error(40102, 'ops-monitor-agent 服务认证失败', 401);
  return true;
}

async function askOpsAgent({ text, actorId, requestId, idempotencyKey }) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), Math.max(250, OPS_AGENT_TIMEOUT_MS));
  try {
    const response = await fetch(`${OPS_AGENT_URL}/internal/ops/debug/chat`, {
      method: 'POST',
      signal: controller.signal,
      headers: {
        'content-type': 'application/json',
        'x-ops-agent-token': OPS_AGENT_TOKEN,
        'x-request-id': requestId,
        'idempotency-key': idempotencyKey || requestId,
      },
      body: JSON.stringify({ text, actor: actorId || 'admin-backend', requestId }),
    });
    const payload = await response.json().catch(() => ({}));
    if (!response.ok || payload.code !== 0) throw new Error(payload.message || `Agent 返回 ${response.status}`);
    const data = payload.data || {};
    return {
      state: data.state || 'acknowledged',
      text: data.text || data.reply || data.summary || 'Agent 已收到消息。',
      model: data.model || data.modelName || data.model_name || null,
      actionTaken: Boolean(data.actionTaken ?? data.action_taken),
      source: 'ops-monitor-agent',
    };
  } catch (error) {
    return {
      state: 'unavailable',
      text: 'Agent 当前不可用，消息已记录；请确认 ops-monitor-agent 已启动并检查服务连接。',
      model: null,
      actionTaken: false,
      source: 'admin-backend',
      detail: error?.name === 'AbortError' ? 'timeout' : 'connection_failed',
    };
  } finally {
    clearTimeout(timer);
  }
}

async function relayOpsAgentStream({ text, actorId, requestId, idempotencyKey, onEvent, signal: callerSignal }) {
  const controller = new AbortController();
  const signal = controller.signal;
  const abortFromCaller = () => controller.abort();
  if (callerSignal) {
    if (callerSignal.aborted) controller.abort();
    else callerSignal.addEventListener('abort', abortFromCaller, { once: true });
  }
  const timer = setTimeout(() => controller.abort(), Math.max(1_000, OPS_AGENT_TIMEOUT_MS));
  try {
    const response = await fetch(`${OPS_AGENT_URL}/internal/ops/debug/chat/stream`, {
      method: 'POST', signal,
      headers: {
        'content-type': 'application/json', 'accept': 'text/event-stream',
        'x-ops-agent-token': OPS_AGENT_TOKEN, 'x-request-id': requestId,
        'idempotency-key': idempotencyKey || requestId,
      },
      body: JSON.stringify({ text, actor: actorId || 'admin-backend', requestId }),
    });
    if (!response.ok || !response.body) throw new Error(`Agent 返回 ${response.status}`);
    const reader = response.body.getReader(); const decoder = new TextDecoder(); let buffer = '';
    const consume = (chunk) => {
      buffer += chunk;
      let boundary;
      while ((boundary = buffer.indexOf('\n\n')) >= 0) {
        const frame = buffer.slice(0, boundary); buffer = buffer.slice(boundary + 2);
        const line = frame.split('\n').find((item) => item.startsWith('data:'));
        if (!line) continue;
        try { onEvent(JSON.parse(line.slice(5).trim())); } catch { /* ignore malformed provider frame */ }
      }
    };
    while (true) {
      const { value, done } = await reader.read();
      if (done) break;
      consume(decoder.decode(value, { stream: true }));
    }
    consume(decoder.decode());
  } finally {
    clearTimeout(timer);
    callerSignal?.removeEventListener('abort', abortFromCaller);
  }
}

function beginSse(res) {
  res.writeHead(200, { 'content-type': 'text/event-stream; charset=utf-8', 'cache-control': 'no-cache, no-store', connection: 'keep-alive', 'x-accel-buffering': 'no' });
}
function sendSse(res, event) {
  if (res.writableEnded || res.destroyed) return false;
  try {
    res.write(`data: ${JSON.stringify(event)}\n\n`);
    return true;
  } catch {
    return false;
  }
}
function itemsFrom(body, key) {
  const items = Array.isArray(body) ? body : body?.[key] ?? body?.items;
  if (!Array.isArray(items)) throw error(42201, `${key} 必须是数组`);
  return items;
}
function listPage(values, query = {}) {
  const page = Math.max(1, Number.parseInt(query.page || '1', 10) || 1);
  const size = Math.min(200, Math.max(1, Number.parseInt(query.size || '50', 10) || 50));
  const total = values.length;
  const start = (page - 1) * size;
  return { items: values.slice(start, start + size), total, page, size, nextCursor: start + size < total ? String(start + size) : null };
}
function agentSnapshot() {
  const lastSeen = state.ops.agent.lastSeenAt ? Date.parse(state.ops.agent.lastSeenAt) : NaN;
  const stale = state.ops.agent.stale === true || !Number.isFinite(lastSeen) || Date.now() - lastSeen > OPS_AGENT_STALE_MS;
  return { ...state.ops.agent, stale };
}
function syncLegacyAlert(incident) {
  const stateName = String(incident.status || incident.state || '').toUpperCase();
  const existing = state.alerts.find((item) => item.incidentId === incident.incident_id);
  if (stateName === 'RESOLVED' || stateName === 'RECOVERED' || stateName === 'CLOSED') {
    if (existing) Object.assign(existing, { state: 'RESOLVED', handlingNote: incident.resolution_note || '', handledBy: incident.resolved_by, handledAt: incident.resolved_at || now() });
    return;
  }
  if (existing) {
    Object.assign(existing, { title: incident.title || incident.summary || existing.title, detail: incident.summary || incident.description || existing.detail, state: stateName === 'ACKED' ? 'CLAIMED' : 'OPEN', level: incident.severity || existing.level, time: incident.occurred_at || incident.updated_at || existing.time });
  } else {
    state.alerts.unshift({ id: incident.incident_id, title: incident.title || incident.summary || `${incident.service || '系统'}运行异常`, detail: incident.summary || incident.description || 'ops-monitor-agent 检测到运行异常', state: stateName === 'ACKED' ? 'CLAIMED' : 'OPEN', level: incident.severity || 'P2', time: incident.occurred_at || incident.updated_at || now(), incidentId: incident.incident_id });
  }
}
function upsertAgentIncident(input) {
  if (!input || !input.incident_id) throw error(42201, 'incident_id 不能为空');
  const previous = state.ops.incidents.get(input.incident_id) || {};
  const incomingVersion = Number(input.version || 1);
  const currentVersion = Number(previous.version || 0);
  if (incomingVersion < currentVersion) return previous;
  const relatedEventIds = [...state.ops.events.values()]
    .filter((event) => event.incident_id === input.incident_id)
    .map((event) => event.event_id);
  const incident = {
    ...previous,
    ...input,
    version: incomingVersion,
    updated_at: input.updated_at || now(),
    events: [...new Set([...(Array.isArray(input.events) ? input.events : (previous.events || [])), ...relatedEventIds])],
  };
  state.ops.incidents.set(input.incident_id, incident);
  syncLegacyAlert(incident);
  return incident;
}
function upsertAgentDiagnosis(input) {
  if (!input || !input.diagnosis_id || !input.incident_id) throw error(42201, 'diagnosis_id 和 incident_id 不能为空');
  const previous = state.ops.diagnoses.get(input.diagnosis_id) || {};
  const incomingVersion = Number(input.version || 1);
  const currentVersion = Number(previous.version || 0);
  if (incomingVersion < currentVersion) return previous;
  const diagnosis = { ...previous, ...input, version: incomingVersion, updated_at: input.updated_at || now() };
  state.ops.diagnoses.set(input.diagnosis_id, diagnosis);
  const incident = state.ops.incidents.get(input.incident_id);
  if (incident && (!incident.diagnosis_id || Number(diagnosis.version || 1) >= Number(incident.diagnosis_version || 0))) {
    state.ops.incidents.set(input.incident_id, { ...incident, diagnosis_id: input.diagnosis_id, diagnosis_version: Number(diagnosis.version || 1), updated_at: now() });
  }
  return diagnosis;
}
function attachAgentEvent(input) {
  if (!input || !input.event_id) throw error(42201, 'event_id 不能为空');
  const previous = state.ops.events.get(input.event_id) || {};
  const incomingVersion = Number(input.version || 1);
  const currentVersion = Number(previous.version || 0);
  if (incomingVersion < currentVersion) return previous;
  const event = { ...previous, ...input, version: incomingVersion, received_at: previous.received_at || now() };
  state.ops.events.set(input.event_id, event);
  if (input.incident_id) {
    const incident = state.ops.incidents.get(input.incident_id);
    if (incident) state.ops.incidents.set(input.incident_id, { ...incident, events: [...new Set([...(incident.events || []), input.event_id])], updated_at: now() });
  }
  return event;
}
function opsPublicIncident(incident) {
  if (!incident) return null;
  const diagnoses = [...state.ops.diagnoses.values()]
    .filter((item) => item.incident_id === incident.incident_id)
    .sort((a, b) => String(b.updated_at || '').localeCompare(String(a.updated_at || '')));
  return {
    id: incident.incident_id || incident.id,
    incidentId: incident.incident_id || incident.id,
    title: incident.title || incident.summary || `${incident.service || '系统'}运行异常`,
    summary: incident.summary,
    detail: incident.detail || incident.description,
    state: incident.status || incident.state || 'OPEN',
    severity: incident.severity,
    service: incident.service,
    affectedServices: incident.affected_services || incident.affectedServices || [],
    firstSeenAt: incident.first_seen_at || incident.firstSeenAt || incident.occurred_at,
    lastSeenAt: incident.last_seen_at || incident.lastSeenAt || incident.updated_at || incident.occurred_at,
    occurredAt: incident.occurred_at || incident.occurredAt,
    acknowledgedBy: incident.assignee || incident.acknowledged_by,
    handlingNote: incident.resolution_note || incident.handling_note,
    stale: Boolean(incident.stale || agentSnapshot().stale),
    evidenceCount: Array.isArray(incident.events) ? incident.events.length : 0,
    currentDiagnosis: diagnoses[0] ? opsPublicDiagnosis(diagnoses[0]) : null,
  };
}
function opsInternalIncident(incident) {
  if (!incident) return null;
  return { ...incident, events: Array.isArray(incident.events) ? incident.events.length : 0 };
}
function opsPublicDiagnosis(diagnosis) {
  return {
    diagnosisId: diagnosis.diagnosis_id || diagnosis.diagnosisId,
    incidentId: diagnosis.incident_id || diagnosis.incidentId,
    summary: diagnosis.summary,
    impact: diagnosis.impact || [],
    hypotheses: (diagnosis.hypotheses || []).map((item) => ({ ...item, evidenceRefs: item.evidence_refs || item.evidenceRefs || [] })),
    recommendedChecks: diagnosis.recommended_checks || diagnosis.recommendedChecks || [],
    actionTaken: Boolean(diagnosis.action_taken ?? diagnosis.actionTaken),
    modelName: diagnosis.model_name || diagnosis.modelName,
    modelVersion: diagnosis.model_version || diagnosis.modelVersion,
    createdAt: diagnosis.created_at || diagnosis.createdAt || diagnosis.updated_at,
    evidenceRefs: diagnosis.evidence_refs || diagnosis.evidenceRefs || [],
  };
}
function opsPublicTimelineItem(item) {
  return {
    id: item.event_id || item.diagnosis_id || item.id,
    time: item.occurred_at || item.updated_at || item.received_at || item.created_at,
    type: item.check_id ? '检查事件' : 'AI 诊断',
    title: item.title || item.check_id || item.summary || '运行事件',
    detail: item.detail || item.summary || item.message || (item.facts ? JSON.stringify(item.facts) : ''),
    severity: item.severity,
    evidenceRefs: item.evidence_refs || item.evidenceRefs || [],
  };
}
function opsDetail(incident) {
  if (!incident) return null;
  const eventIds = Array.isArray(incident.events) ? incident.events : [];
  const events = eventIds.map((id) => state.ops.events.get(id)).filter(Boolean);
  const diagnoses = [...state.ops.diagnoses.values()].filter((item) => item.incident_id === incident.incident_id).sort((a, b) => String(b.updated_at).localeCompare(String(a.updated_at)));
  return { ...incident, events, diagnoses, timeline: [...events, ...diagnoses].sort((a, b) => String(a.occurred_at || a.updated_at || a.received_at).localeCompare(String(b.occurred_at || b.updated_at || b.received_at))) };
}

function publicManagementAccount(item) {
  return { id: item.id, status: item.status, createdAt: item.createdAt || null, lastLoginAt: item.lastLoginAt || null };
}

function publicFundAccount(item) {
  return {
    id: item.id,
    productId: item.productId,
    broker: item.broker,
    status: item.status,
    permissions: item.permissions || [],
    heartbeatMs: item.heartbeatMs ?? null,
    reconnects: item.reconnects || 0,
  };
}

function publicTradingAccount(item) {
  const funds = (item.fundAccountIds || []).map((id) => state.accounts.find((account) => account.id === id)).filter(Boolean).map(publicFundAccount);
  return { ...item, fundAccountIds: funds.map((fund) => fund.id), fundAccounts: funds };
}

function tradePerformance(parent) {
  const fills = state.trades.fills.filter((fill) => fill.parentId === parent.id);
  const childOrders = state.trades.orders.filter((order) => order.parentId === parent.id);
  const fillQty = fills.reduce((sum, fill) => sum + Number(fill.quantity || 0), 0);
  const notional = fills.reduce((sum, fill) => sum + Number(fill.amount || 0), 0);
  const avg = fillQty ? notional / fillQty : Number(parent.avgPrice || 0);
  return {
    targetQty: parent.targetQty,
    filledQty: parent.filledQty,
    completionRate: parent.targetQty ? parent.filledQty / parent.targetQty : 0,
    childOrderCount: childOrders.length,
    fillCount: fills.length,
    filledNotional: notional,
    avgPrice: avg,
    benchmarkPrice: parent.benchmarkPrice,
    slippageBps: parent.slippageBps,
    durationMs: parent.durationMs,
    pnl: parent.type === 't0' ? 38400 : null,
  };
}

function publicParent(parent) {
  return {
    ...parent,
    parentId: parent.id,
    acctId: parent.fundAccountId,
    progressPpm: parent.targetQty ? Math.round(parent.filledQty / parent.targetQty * 1_000_000) : 0,
    performance: tradePerformance(parent),
  };
}

function publicTradeOrder(order) {
  return { ...order, orderId: order.id, acctId: order.fundAccountId, clientOrderId: order.id, parentId: order.parentId || null };
}

async function dispatch(req, res) {
  const requestId = req.headers['x-request-id'] || randomUUID(); const url = new URL(req.url, `http://${req.headers.host || 'localhost'}`); const path = url.pathname;
  if (req.method === 'GET' && path === '/healthz') return send(res, 200, ok({ status: 'ok', time: now() }, requestId));
  if (req.method === 'GET' && path === '/readyz') {
    const readiness = controlPlaneReadiness({ role: ADMIN_BACKEND_ROLE, state });
    return send(res, readiness.ready ? 200 : 503, ok({ status: readiness.ready ? 'ready' : 'not_ready', ...readiness }, requestId));
  }
  if (req.method === 'GET' && path === '/metrics') return sendText(res, 200, controlPlaneMetrics({ role: ADMIN_BACKEND_ROLE, state }));
  if (req.method === 'POST' && path === '/admin/auth/login') {
    const body = await json(req); const user = users.get(body.username);
    if (!user || user.status !== 'active' || !verify(body.password || '', user.passwordHash) || body.totp !== user.totp) throw error(40101, '账号、密码或动态口令错误');
    user.lastLoginAt = now(); const token = tokenFor(user); audit({ ...user, ip: req.socket.remoteAddress }, '登录', user.id, '成功'); return send(res, 200, ok({ accessToken: token, expiresIn: ACCESS_TTL_MS / 1000, user: { id: user.id, role: user.role } }, requestId));
  }
  if (req.method === 'POST' && path === '/admin/auth/logout') { const user = actor(req); state.sessions.delete(user.token); audit(user, '退出登录', user.id, '成功'); return send(res, 200, ok(null, requestId)); }

  // Service-to-service surface for ops-monitor-agent. It is intentionally separate
  // from browser/admin sessions and never exposes trading-control operations.
  if (path.startsWith('/internal/ops/')) {
    agentAuthorized(req);
    const internalBody = ['POST', 'PUT', 'PATCH', 'DELETE'].includes(req.method) ? await json(req) : {};
    const internalQuery = Object.fromEntries(url.searchParams.entries());
    if (req.method === 'POST' && path === '/internal/ops/events:batch') {
      const events = itemsFrom(internalBody, 'events').map(attachAgentEvent);
      return send(res, 200, ok({ accepted: events.length, eventIds: events.map((item) => item.event_id), cursor: internalBody.cursor || null }, requestId));
    }
    if (req.method === 'POST' && path === '/internal/ops/incidents:upsert') {
      const incidents = itemsFrom(internalBody, 'incidents').map(upsertAgentIncident);
      return send(res, 200, ok({ accepted: incidents.length, incidentIds: incidents.map((item) => item.incident_id) }, requestId));
    }
    if (req.method === 'POST' && path === '/internal/ops/diagnoses:upsert') {
      const diagnoses = itemsFrom(internalBody, 'diagnoses').map(upsertAgentDiagnosis);
      return send(res, 200, ok({ accepted: diagnoses.length, diagnosisIds: diagnoses.map((item) => item.diagnosis_id) }, requestId));
    }
    if (req.method === 'POST' && path === '/internal/ops/sync-heartbeat') {
      state.ops.agent = { ...state.ops.agent, ...internalBody, state: internalBody.state || 'READY', lastSeenAt: now(), stale: false };
      return send(res, 200, ok({ accepted: true, lastSeenAt: state.ops.agent.lastSeenAt }, requestId));
    }
    if (req.method === 'POST' && path === '/internal/ops/check-runs:batch') {
      const runs = itemsFrom(internalBody, 'check_runs');
      for (const run of runs) {
        if (!run.check_run_id) throw error(42201, 'check_run_id 不能为空');
        const existing = state.ops.checkRuns.findIndex((item) => item.check_run_id === run.check_run_id);
        if (existing >= 0) {
          const current = state.ops.checkRuns[existing];
          if (Number(run.version || 1) >= Number(current.version || 0)) state.ops.checkRuns[existing] = { ...current, ...run, version: Number(run.version || 1) };
        }
        else state.ops.checkRuns.push({ ...run, version: Number(run.version || 1), received_at: now() });
      }
      if (state.ops.checkRuns.length > 10_000) state.ops.checkRuns.splice(0, state.ops.checkRuns.length - 10_000);
      return send(res, 200, ok({ accepted: runs.length }, requestId));
    }
    if (req.method === 'GET' && path === '/internal/ops/incidents') {
      const values = [...state.ops.incidents.values()].sort((a, b) => String(b.updated_at || '').localeCompare(String(a.updated_at || '')));
      return send(res, 200, ok(listPage(values.map(opsInternalIncident), internalQuery), requestId));
    }
    const incidentParams = route('GET', '/internal/ops/incidents/:id', path);
    if (req.method === 'GET' && incidentParams) {
      const detail = opsDetail(state.ops.incidents.get(incidentParams.id));
      if (!detail) throw error(42204, 'Incident 不存在');
      return send(res, 200, ok(detail, requestId));
    }
    const timelineParams = route('GET', '/internal/ops/incidents/:id/timeline', path);
    if (req.method === 'GET' && timelineParams) {
      const detail = opsDetail(state.ops.incidents.get(timelineParams.id));
      if (!detail) throw error(42204, 'Incident 不存在');
      return send(res, 200, ok({ incidentId: timelineParams.id, items: detail.timeline }, requestId));
    }
    const diagnosisParams = route('GET', '/internal/ops/incidents/:id/diagnoses', path);
    if (req.method === 'GET' && diagnosisParams) {
      if (!state.ops.incidents.has(diagnosisParams.id)) throw error(42204, 'Incident 不存在');
      const diagnoses = [...state.ops.diagnoses.values()].filter((item) => item.incident_id === diagnosisParams.id).sort((a, b) => String(b.updated_at).localeCompare(String(a.updated_at)));
      return send(res, 200, ok({ items: diagnoses, total: diagnoses.length }, requestId));
    }
    if (req.method === 'GET' && path === '/internal/ops/check-runs') {
      return send(res, 200, ok(listPage([...state.ops.checkRuns].sort((a, b) => String(b.finished_at || b.started_at || '').localeCompare(String(a.finished_at || a.started_at || ''))), internalQuery), requestId));
    }
    const ackParams = route('POST', '/internal/ops/incidents/:id/ack', path);
    if (req.method === 'POST' && ackParams) {
      const incident = state.ops.incidents.get(ackParams.id);
      if (!incident) throw error(42204, 'Incident 不存在');
      const updated = { ...incident, status: 'ACKED', assignee: internalBody.assignee || internalBody.actor || 'admin-backend', updated_at: now(), version: Number(incident.version || 0) + 1 };
      state.ops.incidents.set(ackParams.id, updated);
      state.alerts = state.alerts.map((item) => item.incidentId === ackParams.id ? { ...item, state: 'CLAIMED', assignee: updated.assignee } : item);
      return send(res, 200, ok(opsInternalIncident(updated), requestId));
    }
    const resolveParams = route('POST', '/internal/ops/incidents/:id/resolve', path);
    if (req.method === 'POST' && resolveParams) {
      const incident = state.ops.incidents.get(resolveParams.id);
      if (!incident) throw error(42204, 'Incident 不存在');
      const updated = { ...incident, status: 'RESOLVED', resolution_note: internalBody.note || '', resolved_by: internalBody.actor || 'admin-backend', resolved_at: now(), updated_at: now(), version: Number(incident.version || 0) + 1 };
      state.ops.incidents.set(resolveParams.id, updated);
      state.alerts = state.alerts.map((item) => item.incidentId === resolveParams.id ? { ...item, state: 'RESOLVED', handlingNote: updated.resolution_note, handledBy: updated.resolved_by, handledAt: updated.resolved_at } : item);
      return send(res, 200, ok(opsInternalIncident(updated), requestId));
    }
    throw error(40401, 'ops 内部接口不存在', 404);
  }

  const user = actor(req); const body = ['POST', 'PUT', 'PATCH', 'DELETE'].includes(req.method) ? await json(req) : {};
  const q = Object.fromEntries(url.searchParams.entries());
  if (req.method === 'POST' && path === '/admin/ops/agent/messages/stream') {
    const text = String(body.text || '').trim();
    if (!text) throw error(42201, '消息不能为空');
    if (text.length > 4000) throw error(42201, '消息长度不能超过 4000 个字符');
    const idem = idempotent(req, user);
    if (idem.data) {
      beginSse(res);
      const replay = idem.data.data || {};
      sendSse(res, { type: 'start', message: replay.message, reply: replay.reply });
      sendSse(res, { type: 'done', reply: replay.reply, readOnly: true, actionTaken: false });
      sendSse(res, { type: 'end', reply: replay.reply });
      if (!res.destroyed && !res.writableEnded) res.end();
      return;
    }
    const message = { id: randomUUID(), actor: user.id, direction: 'to-agent', text, createdAt: now(), state: 'sent' };
    const reply = { id: randomUUID(), actor: 'ops-agent', direction: 'from-agent', text: '', createdAt: now(), state: 'streaming', modelName: null, source: 'ops-monitor-agent', actionTaken: false };
    state.ops.messages.unshift(reply); state.ops.messages.unshift(message);
    const clientAbort = new AbortController();
    const onClientClose = () => clientAbort.abort();
    res.once('close', onClientClose);
    beginSse(res); sendSse(res, { type: 'start', message, reply });
    let accumulated = '';
    try {
      await relayOpsAgentStream({ text, actorId: user.id, requestId, idempotencyKey: req.headers['idempotency-key'], signal: clientAbort.signal, onEvent: (event) => {
        if (event.type === 'delta') {
          const chunk = String(event.text || ''); accumulated += chunk; reply.text = accumulated; reply.state = 'streaming';
          sendSse(res, { type: 'delta', text: chunk, replyId: reply.id, readOnly: true, actionTaken: false });
        } else if (event.type === 'done') {
          reply.text = String(event.text || accumulated || 'Agent 未返回诊断内容'); reply.state = 'acknowledged'; reply.modelName = event.modelName || null; reply.diagnosis = event.diagnosis; reply.actionTaken = false;
          sendSse(res, { type: 'done', reply, readOnly: true, actionTaken: false });
        } else if (event.type === 'error') {
          reply.state = 'degraded'; reply.text = String(event.text || 'Agent 当前诊断模型不可用，未执行任何动作。'); reply.actionTaken = false;
          sendSse(res, { type: 'error', reply, readOnly: true, actionTaken: false });
        }
      } });
    } catch (streamError) {
      reply.state = 'unavailable'; reply.text = 'Agent 当前不可用，消息已记录；请确认 ops-monitor-agent 已启动并检查服务连接。'; reply.actionTaken = false;
      sendSse(res, { type: 'error', reply, detail: streamError?.name === 'AbortError' ? 'timeout' : 'connection_failed', readOnly: true, actionTaken: false });
    }
    audit(user, '发送 OPS Agent 流式消息', message.id, reply.state === 'unavailable' ? 'Agent 不可用，已记录' : '已发送', null, message);
    finishIdempotent(idem, ok({ message, reply }, requestId));
    sendSse(res, { type: 'end', reply });
    res.removeListener('close', onClientClose);
    if (!res.destroyed && !res.writableEnded) res.end();
    return;
  }
  const get = (pattern, fn, roles = ['admin', 'risk']) => { const p = route('GET', pattern, path); if (!p || req.method !== 'GET') return null; requireRole(user, roles); return fn(p, q); };
  const write = (verb, pattern, fn, roles = ['admin', 'risk']) => { const p = route(verb, pattern, path); if (!p || req.method !== verb) return null; requireRole(user, roles); return fn(p, body, user); };
  let result;
  if ((result = get('/admin/monitor/overview', () => { const agent = agentSnapshot(); return ok({ snapshotAt: now(), stale: agent.stale, metrics: state.metrics, controlPlane: controlPlaneReadiness({ role: ADMIN_BACKEND_ROLE, state }), abnormalAccounts: state.accounts.filter((a) => a.status !== 'ok'), alerts: state.alerts.slice(0, 5), recentAudits: state.audits.slice(0, 5), agent }, requestId); }))) {}
  else if ((result = get('/admin/monitor/broker-connections', () => ok(state.accounts, requestId)))) {}
  else if ((result = get('/admin/monitor/engine', () => ok({ ...state.metrics.engines, childRate: state.metrics.childRate }, requestId)))) {}
  // 新版管理端的四个业务域。这里不按“管理员/风控岗”过滤，登录身份只代表一个管理账号。
  else if ((result = get('/admin/management-accounts', () => ok([...users.values()].map(publicManagementAccount), requestId)))) {}
  else if ((result = get('/admin/fund-accounts', () => ok(state.accounts.map(publicFundAccount), requestId)))) {}
  else if ((result = get('/admin/trading-accounts', () => ok(state.tradingAccounts.map(publicTradingAccount), requestId)))) {}
  else if ((result = get('/admin/trades/parent-orders', (_, query) => {
    let values = state.trades.parentOrders;
    if (query.type) values = values.filter((item) => item.type === query.type);
    if (query.status) values = values.filter((item) => item.status === query.status);
    if (query.accountId) values = values.filter((item) => item.accountId === query.accountId || item.fundAccountId === query.accountId);
    return ok({ items: values.map(publicParent), total: values.length }, requestId);
  }))) {}
  else if ((result = get('/admin/trades/parent-orders/:id', (p) => {
    const parent = state.trades.parentOrders.find((item) => item.id === p.id);
    if (!parent) throw error(42204, '母单不存在');
    return ok({ parent: publicParent(parent), children: state.trades.orders.filter((item) => item.parentId === parent.id).map(publicTradeOrder), fills: state.trades.fills.filter((item) => item.parentId === parent.id), performance: tradePerformance(parent) }, requestId);
  }))) {}
  else if ((result = get('/admin/trades/parent-orders/:id/performance', (p) => {
    const parent = state.trades.parentOrders.find((item) => item.id === p.id);
    if (!parent) throw error(42204, '母单不存在');
    return ok(tradePerformance(parent), requestId);
  }))) {}
  else if ((result = get('/admin/trades/t0', (_, query) => {
    let values = state.trades.t0Instances;
    if (query.status) values = values.filter((item) => item.status === query.status);
    return ok({ items: values.map((item) => ({ ...item, instanceId: item.id, acctId: item.fundAccountId, tReturnPpm: Math.round(item.returnBps * 100), updatedAt: Date.parse(item.updatedAt) || Date.now() })), total: values.length }, requestId);
  }))) {}
  else if ((result = get('/admin/trades/orders', (_, query) => {
    let values = state.trades.orders;
    if (query.parentId === 'direct') values = values.filter((item) => !item.parentId);
    else if (query.parentId) values = values.filter((item) => item.parentId === query.parentId);
    if (query.status) values = values.filter((item) => item.status === query.status);
    return ok({ items: values.map(publicTradeOrder), total: values.length }, requestId);
  }))) {}
  else if ((result = get('/admin/trades/fills', (_, query) => {
    let values = state.trades.fills;
    if (query.parentId) values = values.filter((item) => item.parentId === query.parentId);
    return ok({ items: values.map((item) => ({ ...item, fillId: item.id, acctId: item.fundAccountId })), total: values.length }, requestId);
  }))) {}
  else if ((result = get('/admin/ops/agent/messages', () => ok({ items: state.ops.messages.slice(0, 100), total: state.ops.messages.length }, requestId)))) {}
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
  else if ((result = get('/admin/incidents', (_, query) => {
    let values = [...state.ops.incidents.values()];
    if (query.status) values = values.filter((item) => item.status === query.status);
    if (query.service) values = values.filter((item) => item.service === query.service);
    if (query.severity) values = values.filter((item) => item.severity === query.severity);
    const page = listPage(values.sort((a, b) => String(b.updated_at || '').localeCompare(String(a.updated_at || ''))).map(opsPublicIncident), query);
    const agent = agentSnapshot();
    return ok({ ...page, stale: agent.stale, agent }, requestId);
  }))) {}
  else if ((result = get('/admin/incidents/:id/timeline', (p) => { const detail = opsDetail(state.ops.incidents.get(p.id)); if (!detail) throw error(42204, 'Incident 不存在'); return ok(detail.timeline.map(opsPublicTimelineItem), requestId); }))) {}
  else if ((result = get('/admin/incidents/:id/diagnosis', (p) => { if (!state.ops.incidents.has(p.id)) throw error(42204, 'Incident 不存在'); const items = [...state.ops.diagnoses.values()].filter((item) => item.incident_id === p.id).sort((a, b) => String(b.updated_at).localeCompare(String(a.updated_at))); return ok(items.map(opsPublicDiagnosis), requestId); }))) {}
  else if ((result = get('/admin/incidents/:id', (p) => { const detail = state.ops.incidents.get(p.id); if (!detail) throw error(42204, 'Incident 不存在'); return ok(opsPublicIncident(detail), requestId); }))) {}
  else if ((result = get('/admin/monitor/check-runs', (_, query) => ok(listPage([...state.ops.checkRuns].sort((a, b) => String(b.finished_at || b.started_at || '').localeCompare(String(a.finished_at || a.started_at || ''))).map((item) => ({ id: item.check_run_id, checkId: item.check_id, target: item.target, state: item.state, result: item.result, startedAt: item.started_at, completedAt: item.finished_at || item.completed_at, durationMs: item.duration_ms, stale: Boolean(item.stale || agentSnapshot().stale), error: item.error, dataSources: item.data_sources })), query).items, requestId)))) {}
  else if ((result = get('/admin/monitor/agent', () => ok(agentSnapshot(), requestId)))) {}
  else if ((result = write('POST', '/admin/management-accounts', (_, b, u) => {
    const login = String(b.login || b.username || '').trim();
    if (!login || login.length < 2) throw error(42201, '管理账号不能为空');
    if (users.has(login)) throw error(40901, '管理账号已存在');
    const password = String(b.initialPassword || b.password || '');
    if (password.length < 6) throw error(42201, '初始密码至少 6 位');
    const item = { id: login, role: 'admin', passwordHash: hash(password), totp: String(b.totp || '000000'), status: 'active', createdAt: now(), lastLoginAt: null };
    users.set(item.id, item);
    audit(u, '创建管理账号', item.id, '已生效', null, publicManagementAccount(item));
    return ok(publicManagementAccount(item), requestId);
  }))) {}
  else if ((result = write('PATCH', '/admin/management-accounts/:id', (p, b, u) => {
    const item = users.get(p.id); if (!item) throw error(42204, '管理账号不存在');
    if (b.status && !['active', 'locked'].includes(b.status)) throw error(42201, '账号状态无效');
    const before = publicManagementAccount(item); if (b.status) item.status = b.status;
    audit(u, '更新管理账号', item.id, '已生效', before, publicManagementAccount(item));
    return ok(publicManagementAccount(item), requestId);
  }))) {}
  else if ((result = write('DELETE', '/admin/management-accounts/:id', (p, _, u) => {
    const item = users.get(p.id); if (!item) throw error(42204, '管理账号不存在');
    users.delete(p.id); for (const [token, session] of state.sessions) if (session.userId === p.id) state.sessions.delete(token);
    audit(u, '删除管理账号', p.id, '已生效'); return ok({ id: p.id, deleted: true }, requestId);
  }))) {}
  else if ((result = write('POST', '/admin/management-accounts/:id/kick', (p, _, u) => {
    const item = users.get(p.id); if (!item) throw error(42204, '管理账号不存在');
    for (const [token, session] of state.sessions) if (session.userId === p.id) state.sessions.delete(token);
    audit(u, '强制下线管理账号', p.id, '已生效'); return ok({ id: p.id, kicked: true }, requestId);
  }))) {}
  else if ((result = write('POST', '/admin/trading-accounts', (_, b, u) => {
    const name = String(b.name || '').trim(); if (!name) throw error(42201, '交易账号名称不能为空');
    const id = String(b.id || `TRD-${String(state.tradingAccounts.length + 1).padStart(3, '0')}`);
    if (state.tradingAccounts.some((item) => item.id === id)) throw error(40901, '交易账号已存在');
    const fundAccountIds = Array.isArray(b.fundAccountIds) ? b.fundAccountIds : [];
    if (fundAccountIds.some((fundId) => !state.accounts.some((item) => item.id === fundId))) throw error(42204, '绑定的资金账户不存在');
    const item = { id, name, status: 'active', fundAccountIds, createdAt: now() }; state.tradingAccounts.push(item);
    audit(u, '创建交易账号', id, '已生效', null, item); return ok(publicTradingAccount(item), requestId);
  }))) {}
  else if ((result = write('PATCH', '/admin/trading-accounts/:id', (p, b, u) => {
    const item = state.tradingAccounts.find((entry) => entry.id === p.id); if (!item) throw error(42204, '交易账号不存在');
    if (b.name) item.name = String(b.name).trim(); if (b.status) item.status = b.status;
    audit(u, '更新交易账号', item.id, '已生效', null, item); return ok(publicTradingAccount(item), requestId);
  }))) {}
  else if ((result = write('DELETE', '/admin/trading-accounts/:id', (p, _, u) => {
    const index = state.tradingAccounts.findIndex((item) => item.id === p.id); if (index < 0) throw error(42204, '交易账号不存在');
    const [item] = state.tradingAccounts.splice(index, 1); audit(u, '删除交易账号', item.id, '已生效'); return ok({ id: item.id, deleted: true }, requestId);
  }))) {}
  else if ((result = write('POST', '/admin/trading-accounts/:id/fund-accounts', (p, b, u) => {
    const item = state.tradingAccounts.find((entry) => entry.id === p.id); if (!item) throw error(42204, '交易账号不存在');
    const ids = Array.isArray(b.fundAccountIds) ? b.fundAccountIds : [b.fundAccountId];
    if (!ids.length || ids.some((fundId) => !fundId || !state.accounts.some((account) => account.id === fundId))) throw error(42204, '资金账户不存在');
    item.fundAccountIds = [...new Set([...item.fundAccountIds, ...ids])]; audit(u, '绑定交易资金账户', item.id, '已生效', null, item); return ok(publicTradingAccount(item), requestId);
  }))) {}
  else if ((result = write('DELETE', '/admin/trading-accounts/:id/fund-accounts/:fundAccountId', (p, _, u) => {
    const item = state.tradingAccounts.find((entry) => entry.id === p.id); if (!item) throw error(42204, '交易账号不存在');
    item.fundAccountIds = item.fundAccountIds.filter((fundId) => fundId !== p.fundAccountId); audit(u, '解绑交易资金账户', `${item.id}/${p.fundAccountId}`, '已生效'); return ok(publicTradingAccount(item), requestId);
  }))) {}
  else if ((result = write('POST', '/admin/fund-accounts', (_, b, u) => {
    const id = String(b.id || '').trim(); if (!id || state.accounts.some((item) => item.id === id)) throw error(40901, '资金账户已存在');
    const item = { id, productId: String(b.productId || 'P001'), broker: String(b.broker || 'LDP'), status: 'ok', permissions: Array.isArray(b.permissions) ? b.permissions : ['现货'], heartbeatMs: null, reconnects: 0 };
    state.accounts.push(item); audit(u, '创建交易资金账户', id, '已生效', null, item); return ok(publicFundAccount(item), requestId);
  }))) {}
  else if ((result = write('DELETE', '/admin/fund-accounts/:id', (p, _, u) => {
    const index = state.accounts.findIndex((item) => item.id === p.id); if (index < 0) throw error(42204, '资金账户不存在');
    state.tradingAccounts.forEach((account) => { account.fundAccountIds = account.fundAccountIds.filter((fundId) => fundId !== p.id); });
    const [item] = state.accounts.splice(index, 1); audit(u, '删除交易资金账户', p.id, '已生效'); return ok({ id: item.id, deleted: true }, requestId);
  }))) {}
  else if ((result = write('POST', '/admin/ops/agent/messages', (_, b, u) => {
    const text = String(b.text || '').trim(); if (!text) throw error(42201, '消息不能为空'); if (text.length > 4000) throw error(42201, '消息长度不能超过 4000 个字符');
    const idem = idempotent(req, u); if (idem.data) return idem.data;
    const message = { id: randomUUID(), actor: u.id, direction: 'to-agent', text, createdAt: now(), state: 'sent' };
    state.ops.messages.unshift(message);
    const replyResult = askOpsAgent({ text, actorId: u.id, requestId, idempotencyKey: req.headers['idempotency-key'] });
    return replyResult.then((resultFromAgent) => {
      const reply = { id: randomUUID(), actor: 'ops-agent', direction: 'from-agent', text: resultFromAgent.text, createdAt: now(), state: resultFromAgent.state, modelName: resultFromAgent.model, source: resultFromAgent.source, actionTaken: resultFromAgent.actionTaken };
      state.ops.messages.unshift(reply); audit(u, '发送 OPS Agent 消息', message.id, resultFromAgent.state === 'unavailable' ? 'Agent 不可用，已记录' : '已发送', null, message);
      const out = ok({ message, reply, agent: resultFromAgent }, requestId); finishIdempotent(idem, out); return out;
    });
  }))) {}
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
  else if ((result = write('POST', '/admin/incidents/:id/ack', (p, b, u) => {
    const idem = idempotent(req, u); if (idem.data) return idem.data;
    const incident = state.ops.incidents.get(p.id); if (!incident) throw error(42204, 'Incident 不存在');
    const updated = { ...incident, status: 'ACKED', assignee: u.id, updated_at: now(), version: Number(incident.version || 0) + 1 };
    state.ops.incidents.set(p.id, updated); state.alerts = state.alerts.map((item) => item.incidentId === p.id ? { ...item, state: 'CLAIMED', assignee: u.id } : item);
    audit(u, '认领 Incident', p.id, '已生效', incident.status, updated.status);
    const out = ok(opsPublicIncident(updated), requestId); finishIdempotent(idem, out); return out;
  }))) {}
  else if ((result = write('POST', '/admin/incidents/:id/resolve', (p, b, u) => {
    const idem = idempotent(req, u); if (idem.data) return idem.data;
    const incident = state.ops.incidents.get(p.id); if (!incident) throw error(42204, 'Incident 不存在');
    const updated = { ...incident, status: 'RESOLVED', resolution_note: b.note || '', resolved_by: u.id, resolved_at: now(), updated_at: now(), version: Number(incident.version || 0) + 1 };
    state.ops.incidents.set(p.id, updated); state.alerts = state.alerts.map((item) => item.incidentId === p.id ? { ...item, state: 'RESOLVED', handlingNote: b.note || '', handledBy: u.id, handledAt: updated.resolved_at } : item);
    audit(u, '关闭 Incident', p.id, '已关闭', incident.status, updated.status);
    const out = ok(opsPublicIncident(updated), requestId); finishIdempotent(idem, out); return out;
  }))) {}
  else if ((result = get('/admin/monitor/push', () => ok(state.metrics.push, requestId)))) {}
  else if ((result = get('/admin/monitor/flow/parents', () => ok([], requestId)))) {}
  else if ((result = get('/admin/monitor/services', () => ok([{ name: 'admin-backend', role: ADMIN_BACKEND_ROLE, state: controlPlaneReadiness({ role: ADMIN_BACKEND_ROLE, state }).ready ? '运行' : '未就绪', worker: state.controlPlane.worker }], requestId)))) {}
  else if ((result = get('/admin/monitor/hosts', () => ok([], requestId)))) {}
  else if ((result = get('/admin/monitor/quotes', () => ok([{ name: '主行情源', state: '在线', lagMs: 38 }, { name: '备用行情源', state: '待命', lagMs: 54 }], requestId)))) {}
  else if ((result = write('POST', '/admin/audit-logs/export', (_, b, u) => { const exportId = randomUUID(); const rows = state.audits.filter((x) => !b.actor || x.actor === b.actor); audit(u, '导出 CSV', 'audit-logs', '已留痕', null, { exportId, rows: rows.length, filter: b }); return ok({ exportId, state: 'READY', rows: rows.length, downloadUrl: `/admin/audit-logs/exports/${exportId}` }, requestId); }, ['risk']))) {}
  else if ((result = get('/admin/audit-logs/exports/:id', (p) => ok({ exportId: p.id, state: 'READY', contentType: 'text/csv', rows: state.audits }, requestId), ['risk']))) {}
  else if ((result = write('POST', '/admin/emergency/global-stop', (_, b, u) => { const reviewer = requireReviewer(u, b); const before = state.emergency.global; state.emergency.global = b.action === 'resume' ? 'RUNNING' : 'STOPPED'; const commandId = randomUUID(); audit(u, b.action === 'resume' ? '恢复运行' : '全局紧急停止', 'global', '已复核', before, state.emergency.global); return ok({ commandId, state: state.emergency.global, reviewerId: reviewer.id }, requestId); }, ['risk']))) {}
  else if ((result = write('POST', '/admin/emergency/accounts/:id/freeze', (p, b, u) => { const a = state.accounts.find((x) => x.id === p.id); if (!a) throw error(42204, '资金账户不存在'); const reviewer = requireReviewer(u, b); const before = a.status; a.status = 'frozen'; state.emergency.accounts.set(a.id, 'FROZEN'); audit(u, '冻结账户', a.id, '已复核', before, 'frozen'); return ok({ accountId: a.id, state: 'FROZEN', reviewerId: reviewer.id }, requestId); }, ['risk']))) {}
  else if ((result = write('POST', '/admin/alerts/:id/claim', (p, _, u) => { const a = state.alerts.find((x) => x.id === p.id); if (!a) throw error(42204, '告警不存在'); a.state = 'CLAIMED'; a.assignee = u.id; audit(u, '认领告警', a.id, '已生效'); return ok(a, requestId); }))) {}
  else if ((result = write('POST', '/admin/accounts/:id/actions', (p, b, u) => { const a = state.accounts.find((x) => x.id === p.id); if (!a) throw error(42204, '资金账户不存在'); if (b.action === 'disable') requireReviewer(u, b); const before = a.status; if (b.action === 'reconnect') { a.status = 'ok'; a.reconnects += 1; } else if (b.action === 'disable') a.status = 'disabled'; else if (b.action === 'enable') a.status = 'ok'; else throw error(42201, '不支持的账户操作'); audit(u, `账户${b.action}`, a.id, '已受理', before, a.status); return ok({ commandId: randomUUID(), account: a }, requestId); }, ['admin']))) {}
  else throw error(40401, '接口不存在', 404);
  if (result && typeof result.then === 'function') result = await result;
  return send(res, 200, result);
}

const server = createServer((req, res) => dispatch(req, res).catch((err) => send(res, err.status || 500, { code: err.code || 50000, message: err.message || '内部错误', data: null, requestId: req.headers['x-request-id'] || randomUUID() })));
if (IS_MAIN) {
  if (roleHasWorker(ADMIN_BACKEND_ROLE)) controlPlaneWorker.start();
  if (ADMIN_BACKEND_ROLE !== 'worker') server.listen(PORT, HOST, () => console.log(`admin-backend (${ADMIN_BACKEND_ROLE}) listening on http://${HOST}:${PORT}`));
}
export { server, state, users, hash, controlPlaneWorker, ADMIN_BACKEND_ROLE, askOpsAgent, relayOpsAgentStream };
