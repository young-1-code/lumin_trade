import { createServer } from 'node:http';
import { randomBytes, randomUUID, scryptSync, timingSafeEqual } from 'node:crypto';
import fs from 'node:fs';
import { promises as fsPromises } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { controlPlaneMetrics, controlPlaneReadiness, createControlPlaneWorker, roleHasWorker } from './control-plane.mjs';
import { loadDatabaseConfig, redactDatabaseConfig } from './database-config.mjs';
import { createMysqlRepository } from './mysql-repository.mjs';
import { loadAdminBackendConfig } from './config.mjs';
import { createOutboxWorker } from './outbox-worker.mjs';

const RUNTIME_CONFIG = loadAdminBackendConfig();
const PORT = RUNTIME_CONFIG.port;
const HOST = RUNTIME_CONFIG.host;
const REPOSITORY_ROOT = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../../../..');
const FRONTEND_DIST = path.resolve(REPOSITORY_ROOT, RUNTIME_CONFIG.frontendDistDir);
const FRONTEND_INDEX = path.join(FRONTEND_DIST, 'index.html');
const ACCESS_TTL_MS = 15 * 60 * 1000;
const OPS_AGENT_STALE_MS = RUNTIME_CONFIG.opsAgentStaleMs;
const IS_MAIN = process.argv[1] === new URL(import.meta.url).pathname;
const IS_TEST = process.argv.includes('--test') || process.env.NODE_ENV === 'test';
const VALID_ROLES = new Set(['api', 'worker', 'all']);
const ADMIN_BACKEND_ROLE = VALID_ROLES.has(RUNTIME_CONFIG.role) ? RUNTIME_CONFIG.role : 'all';
const CONTROL_PLANE_INTERVAL_MS = RUNTIME_CONFIG.controlPlaneIntervalMs;
const STORAGE_MODE = String(process.env.ADMIN_BACKEND_STORAGE || (IS_TEST ? 'memory' : RUNTIME_CONFIG.storageMode)).toLowerCase();
// Internal service authentication is deliberately separate from admin/risk user sessions.
// Production deployments must override this with a secret delivered by the service identity layer.
const OPS_AGENT_TOKEN = RUNTIME_CONFIG.opsAgentServiceToken;
if (!IS_TEST && STORAGE_MODE !== 'memory' && (!OPS_AGENT_TOKEN || OPS_AGENT_TOKEN === 'ops-agent-local-dev')) {
  throw new Error('OPS_AGENT_SERVICE_TOKEN must be configured for durable admin-backend deployments');
}
const OPS_AGENT_URL = RUNTIME_CONFIG.opsAgentUrl.replace(/\/$/, '');
const OPS_AGENT_TIMEOUT_MS = RUNTIME_CONFIG.opsAgentTimeoutMs;
const MYSQL_AUTO_MIGRATE = process.env.ADMIN_BACKEND_AUTO_MIGRATE === undefined ? RUNTIME_CONFIG.autoMigrate : process.env.ADMIN_BACKEND_AUTO_MIGRATE !== '0';
if (RUNTIME_CONFIG.envFile) process.env.LUMIN_ENV_FILE = RUNTIME_CONFIG.envFile;

const FRONTEND_CONTENT_TYPES = {
  '.css': 'text/css; charset=utf-8',
  '.gif': 'image/gif',
  '.html': 'text/html; charset=utf-8',
  '.ico': 'image/x-icon',
  '.jpeg': 'image/jpeg',
  '.jpg': 'image/jpeg',
  '.js': 'text/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.map': 'application/json; charset=utf-8',
  '.png': 'image/png',
  '.svg': 'image/svg+xml',
  '.webp': 'image/webp',
  '.woff': 'font/woff',
  '.woff2': 'font/woff2',
};

function pathInside(root, candidate) {
  const relative = path.relative(root, candidate);
  return relative === '' || (relative !== '..' && !relative.startsWith(`..${path.sep}`) && !path.isAbsolute(relative));
}

/**
 * Serve the built admin SPA from this same HTTP server. API/internal paths are
 * deliberately excluded so a typo in an API URL returns JSON 404 instead of
 * silently returning index.html.
 */
async function serveFrontend(req, res, url) {
  if (!RUNTIME_CONFIG.serveFrontend || (req.method !== 'GET' && req.method !== 'HEAD')) return false;
  const requestPath = url.pathname;
  if (requestPath.startsWith('/admin/') || requestPath === '/admin' || requestPath.startsWith('/internal/') || ['/healthz', '/readyz', '/metrics'].includes(requestPath)) return false;

  try {
    await fsPromises.access(FRONTEND_INDEX, fs.constants.R_OK);
  } catch {
    return false;
  }

  let decodedPath;
  try {
    decodedPath = decodeURIComponent(requestPath);
  } catch {
    res.writeHead(400, { 'content-type': 'application/json; charset=utf-8', 'cache-control': 'no-store' });
    res.end(JSON.stringify({ code: 40001, message: '资源路径无效', data: null }));
    return true;
  }
  const requestedFile = path.resolve(FRONTEND_DIST, decodedPath.replace(/^\/+/, ''));
  if (!pathInside(FRONTEND_DIST, requestedFile)) {
    res.writeHead(400, { 'content-type': 'application/json; charset=utf-8', 'cache-control': 'no-store' });
    res.end(JSON.stringify({ code: 40001, message: '资源路径无效', data: null }));
    return true;
  }

  let filePath = null;
  try {
    if ((await fsPromises.stat(requestedFile)).isFile()) filePath = requestedFile;
  } catch {
    // BrowserRouter paths fall back to index.html below.
  }
  if (!filePath && (decodedPath.startsWith('/assets/') || path.extname(decodedPath))) {
    res.writeHead(404, { 'content-type': 'application/json; charset=utf-8', 'cache-control': 'no-store' });
    res.end(JSON.stringify({ code: 40401, message: '静态资源不存在', data: null }));
    return true;
  }
  filePath ||= FRONTEND_INDEX;
  const contentType = FRONTEND_CONTENT_TYPES[path.extname(filePath).toLowerCase()] || 'application/octet-stream';
  res.writeHead(200, {
    'content-type': contentType,
    'cache-control': filePath === FRONTEND_INDEX ? 'no-cache' : 'public, max-age=31536000, immutable',
  });
  if (req.method === 'HEAD') res.end();
  else fs.createReadStream(filePath).pipe(res);
  return true;
}

const hash = (value, salt = randomBytes(16).toString('hex')) => `${salt}:${scryptSync(value, salt, 32).toString('hex')}`;
const verify = (value, encoded) => {
  const [salt, digest] = String(encoded).split(':');
  if (!salt || !digest) return false;
  const actual = scryptSync(value, salt, 32);
  const expected = Buffer.from(digest, 'hex');
  return expected.length === actual.length && timingSafeEqual(actual, expected);
};

const now = () => new Date().toISOString();
const CONFIG_STATES = new Set(['DRAFT', 'PENDING_REVIEW', 'APPROVED', 'PUBLISHED', 'REJECTED', 'FAILED']);
const users = new Map([
  ['root', { id: 'root', role: 'admin', passwordHash: hash('123456'), totp: '000000', status: 'active', passwordChangeRequired: true }],
  ['admin', { id: 'admin', role: 'admin', passwordHash: hash('admin123'), totp: '000000', status: 'active' }],
  ['risk', { id: 'risk', role: 'risk', passwordHash: hash('risk123'), totp: '000000', status: 'active' }],
  ['lina', { id: 'lina', role: 'risk', passwordHash: hash('risk123'), totp: '000000', status: 'active' }],
]);

const state = {
  sessions: new Map(), idempotency: new Map(), auditExports: new Map(), audits: [], approvalRecords: [], outbox: [], alerts: [],
  storage: { mode: STORAGE_MODE, state: STORAGE_MODE === 'memory' ? 'MEMORY' : 'STARTING', config: redactDatabaseConfig(loadDatabaseConfig(RUNTIME_CONFIG.envFile)), lastError: null, hydratedAt: null, persistedAt: null },
  products: [{ id: 'P001', name: '星辰1号', type: '股票多头', nav: '1.0000', status: 'active', strategyIds: ['STRAT-001'], createdAt: now(), updatedAt: now() }],
  strategies: [{ id: 'STRAT-001', name: '星辰增强', productIds: ['P001'], status: 'active', createdAt: now(), updatedAt: now() }],
  accountBindings: [{ id: 'BIND-001', accountType: 'fund', accountId: 'A1001', productId: 'P001', strategyId: 'STRAT-001', status: 'active', createdAt: now(), updatedAt: now() }],
  openingApplications: [],
  accounts: [{ id: 'A1001', name: '星河资金账户', productId: 'P001', broker: 'LDP', brokerType: 'LDP', templateId: 'TPL-LDP', connectionConfigId: 'CONN-LDP-001', accountNoMasked: '****1001', status: 'ok', lifecycleStatus: 'active', permissions: ['现货', '两融'], heartbeatMs: 40, reconnects: 0, connectionState: 'CONNECTED', createdAt: now(), updatedAt: now() }],
  tradingAccounts: [
    { id: 'TRD-001', name: '星河增强交易账号', productId: 'P001', strategyIds: ['STRAT-001'], permissions: ['现货', '两融'], status: 'active', lifecycleStatus: 'active', fundAccountIds: ['A1001'], createdAt: now(), updatedAt: now() },
  ],
  templates: [{ id: 'TPL-LDP', name: 'LDP-生产', brokerType: 'LDP', protocolVersion: 'LDP 1.0', front: '***', status: 'active', createdAt: now(), updatedAt: now() }, { id: 'TPL-CTP', name: 'CTP-生产', brokerType: 'CTP', protocolVersion: 'CTP 6.7', front: '***', status: 'active', createdAt: now(), updatedAt: now() }],
  connectionConfigs: [{ id: 'CONN-LDP-001', name: 'LDP 生产连接', templateId: 'TPL-LDP', brokerType: 'LDP', secretRef: 'secret://broker/ldp/prod', publicConfig: { front: '***' }, state: 'PUBLISHED', version: 1, createdAt: now(), updatedAt: now() }],
  configVersions: [{ id: 'CFG-ACCOUNT-001', configType: 'account', version: 1, state: 'PUBLISHED', payload: { accountId: 'A1001', connectionConfigId: 'CONN-LDP-001' }, proposerId: 'admin', reviewerId: 'admin', publishedAt: now(), createdAt: now(), updatedAt: now() }],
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

let mysqlRepository = null;
let storageInitialization = null;
async function ensureStorage() {
  if (STORAGE_MODE !== 'mysql') {
    state.storage.state = 'MEMORY';
    return null;
  }
  if (mysqlRepository) return mysqlRepository;
  if (!storageInitialization) {
    storageInitialization = (async () => {
      state.storage.state = 'CONNECTING';
      try {
        const repository = await createMysqlRepository({ config: loadDatabaseConfig(RUNTIME_CONFIG.envFile), autoMigrate: MYSQL_AUTO_MIGRATE });
        if (!repository) throw new Error('没有找到有效的 MySQL 配置，请检查 config/env.toml 的 data_base');
        await repository.hydrateState(state, users);
        await repository.persistState(state, users);
        mysqlRepository = repository;
        state.storage.state = 'READY';
        state.storage.config = repository.config;
        state.storage.lastError = null;
        state.storage.hydratedAt = now();
        state.storage.persistedAt = now();
        return repository;
      } catch (cause) {
        state.storage.state = 'ERROR';
        state.storage.lastError = String(cause?.message || cause);
        storageInitialization = null;
        throw Object.assign(new Error(`MySQL 管理库连接失败: ${state.storage.lastError}`), { code: 50301, status: 503, cause });
      }
    })();
  }
  return storageInitialization;
}
async function persistStorage() {
  if (!mysqlRepository) return;
  try {
    await mysqlRepository.persistState(state, users);
    state.storage.persistedAt = now();
  } catch (cause) {
    state.storage.state = 'ERROR'; state.storage.lastError = String(cause?.message || cause);
    throw Object.assign(new Error(`MySQL 管理库写入失败: ${state.storage.lastError}`), { code: 50301, status: 503, cause });
  }
}

const outboxWorker = createOutboxWorker({
  state,
  targetUrl: RUNTIME_CONFIG.outboxDispatchUrl,
  token: RUNTIME_CONFIG.outboxDispatchToken,
  intervalMs: RUNTIME_CONFIG.outboxIntervalMs,
  onStateChange: persistStorage,
});
async function refreshStorageState() {
  if (!mysqlRepository) return;
  try { await mysqlRepository.hydrateState(state, users); }
  catch (cause) {
    state.storage.state = 'ERROR'; state.storage.lastError = String(cause?.message || cause);
    throw Object.assign(new Error(`MySQL 管理库读取失败: ${state.storage.lastError}`), { code: 50301, status: 503, cause });
  }
}

const json = async (req) => {
  const maxBytes = 1024 * 1024;
  const declared = Number(req.headers['content-length'] || 0);
  if (Number.isFinite(declared) && declared > maxBytes) throw error(41301, '请求体过大', 413);
  let body = ''; let size = 0;
  for await (const chunk of req) {
    size += Buffer.byteLength(chunk);
    if (size > maxBytes) throw error(41301, '请求体过大', 413);
    body += chunk;
  }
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
function enqueueOutbox(type, aggregateType, aggregateId, payload, actorId = null) {
  const event = { id: randomUUID(), type, aggregateType, aggregateId, payload, actorId, state: 'PENDING', createdAt: now(), publishedAt: null };
  state.outbox.unshift(event);
  return event;
}
function addApprovalRecord({ targetType, targetId, action, state: approvalState, actor, reviewer = null, reason = null }) {
  const record = { id: randomUUID(), targetType, targetId, action, state: approvalState, actorId: actor?.id || null, reviewerId: reviewer?.id || null, reason, createdAt: now() };
  state.approvalRecords.unshift(record);
  return record;
}
function normalizeAccountStatus(value, fallback = 'active') {
  const candidate = String(value || '').toLowerCase();
  if (candidate === 'enabled') return 'active';
  if (candidate === 'ok') return 'ok';
  if (candidate === 'disabled' || candidate === 'frozen' || candidate === 'pending' || candidate === 'provisioning' || candidate === 'active') return candidate;
  return fallback;
}
function publicBrokerTemplate(item) {
  const { front, secretRef, front_ref: _frontRef, secret_ref: _secretRef, public_config_json: _publicConfigJson, ...safe } = item;
  return { ...safe, publicConfig: sanitizePublicConfig(item.publicConfig), front: front ? '***' : undefined, secretRef: secretRef ? '***' : undefined };
}
function publicConnectionConfig(item) {
  const { secretRef, secret_ref: _secretRef, public_config_json: _publicConfigJson, ...safe } = item;
  return { ...safe, publicConfig: sanitizePublicConfig(item.publicConfig), secretRef: secretRef ? '***' : undefined };
}
function sanitizePublicConfig(value) {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return value || {};
  return Object.fromEntries(Object.entries(value).filter(([key]) => !/(password|passwd|secret|token|credential|private|key)/i.test(key)).map(([key, item]) => [key, item && typeof item === 'object' && !Array.isArray(item) ? sanitizePublicConfig(item) : item]));
}
function publicOpeningApplication(item) {
  const { accountNo, account_no: _accountNo, credentials, credentialsRef, credentials_ref: _credentialsRef, ...safe } = item;
  return { ...safe, accountNoMasked: item.accountNoMasked || item.account_no_masked || (accountNo ? `****${String(accountNo).slice(-4)}` : null), hasCredentials: Boolean(credentialsRef || _credentialsRef || credentials) };
}
function publicStrategy(item) { return { ...item, productIds: [...(item.productIds || [])], accountIds: state.accountBindings.filter((binding) => binding.strategyId === item.id).map((binding) => binding.accountId) }; }
function publicBinding(item) { return { ...item }; }
function tokenFor(user) { const token = randomBytes(32).toString('base64url'); state.sessions.set(token, { userId: user.id, role: user.role, createdAt: Date.now(), lastSeen: Date.now() }); return token; }
async function actor(req, { allowPasswordChange = false } = {}) {
  const token = String(req.headers.authorization || '').replace(/^Bearer\s+/i, ''); const session = state.sessions.get(token);
  if (!session || Date.now() - session.lastSeen > 15 * 60 * 1000) throw error(40101, '登录已失效');
  const current = mysqlRepository ? await mysqlRepository.getAdminUser(session.userId) : users.get(session.userId);
  if (!current || current.status !== 'active') throw error(40101, '登录已失效');
  users.set(current.id, current);
  session.lastSeen = Date.now();
  if (!allowPasswordChange && current.passwordChangeRequired) throw error(42801, '首次登录必须修改密码', 428);
  return { ...current, ip: req.socket.remoteAddress || 'unknown', token };
}
function requireRole(user, roles) { if (!roles.includes(user.role)) throw error(40301, '无权执行此操作'); }
function requireReviewer(user, body, requiredRole = null) {
  const reviewerPassword = body.reviewerPassword || body.reviewerProof;
  if (!body.reviewerId || !reviewerPassword) throw error(42202, '敏感操作必须提供复核人和复核密码');
  const reviewer = users.get(body.reviewerId); if (!reviewer || reviewer.id === user.id || reviewer.status !== 'active') throw error(40302, '复核人无效');
  if (requiredRole && reviewer.role !== requiredRole) throw error(40303, '复核人角色不符合要求');
  if (!verify(reviewerPassword, reviewer.passwordHash)) throw error(40304, '复核认证失败');
  return reviewer;
}
function idempotent(req, actorUser) { const key = String(req.headers['idempotency-key'] || '').trim(); if (!key) throw error(42203, '写请求必须携带 Idempotency-Key'); const path = String(req.url || '').split('?', 1)[0]; const k = `${actorUser.id}:${req.method}:${path}:${key}`; return state.idempotency.has(k) ? { key: k, data: state.idempotency.get(k) } : { key: k }; }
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
  return { id: item.id, role: item.role, status: item.status, passwordChangeRequired: Boolean(item.passwordChangeRequired), createdAt: item.createdAt || null, lastLoginAt: item.lastLoginAt || null };
}

function publicFundAccount(item) {
  return {
    id: item.id,
    name: item.name || item.id,
    productId: item.productId,
    broker: item.broker,
    brokerType: item.brokerType || item.broker,
    templateId: item.templateId || null,
    connectionConfigId: item.connectionConfigId || null,
    accountNoMasked: item.accountNoMasked || null,
    status: item.status,
    lifecycleStatus: item.lifecycleStatus || normalizeAccountStatus(item.status),
    connectionState: item.connectionState || null,
    permissions: item.permissions || [],
    heartbeatMs: item.heartbeatMs ?? null,
    reconnects: item.reconnects || 0,
    createdAt: item.createdAt || null,
    updatedAt: item.updatedAt || null,
  };
}

function publicTradingAccount(item) {
  const funds = (item.fundAccountIds || []).map((id) => state.accounts.find((account) => account.id === id)).filter(Boolean).map(publicFundAccount);
  return { ...item, strategyIds: [...(item.strategyIds || [])], permissions: [...(item.permissions || [])], lifecycleStatus: item.lifecycleStatus || item.status, fundAccountIds: funds.map((fund) => fund.id), fundAccounts: funds };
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
    try { await ensureStorage(); } catch { /* readiness response below exposes the storage failure */ }
    const readiness = controlPlaneReadiness({ role: ADMIN_BACKEND_ROLE, state });
    const storageReady = state.storage.state === 'READY' || state.storage.state === 'MEMORY';
    const ready = readiness.ready && storageReady;
    return send(res, ready ? 200 : 503, ok({ status: ready ? 'ready' : 'not_ready', ...readiness, storage: state.storage }, requestId));
  }
  if (req.method === 'GET' && path === '/metrics') return sendText(res, 200, controlPlaneMetrics({ role: ADMIN_BACKEND_ROLE, state }));
  if (await serveFrontend(req, res, url)) return;
  await ensureStorage();
  if (req.method === 'POST' && path === '/admin/auth/login') {
    const body = await json(req); const user = mysqlRepository ? await mysqlRepository.getAdminUser(String(body.username || '')) : users.get(body.username);
    if (!user || user.status !== 'active' || !verify(body.password || '', user.passwordHash) || body.totp !== user.totp) throw error(40101, '账号、密码或动态口令错误');
    users.set(user.id, user); user.lastLoginAt = now(); const token = tokenFor(user); audit({ ...user, ip: req.socket.remoteAddress }, '登录', user.id, '成功'); await persistStorage(); return send(res, 200, ok({ accessToken: token, expiresIn: ACCESS_TTL_MS / 1000, mustChangePassword: Boolean(user.passwordChangeRequired), user: { id: user.id, role: user.role, mustChangePassword: Boolean(user.passwordChangeRequired) } }, requestId));
  }
  if (req.method === 'POST' && path === '/admin/auth/logout') { const user = await actor(req, { allowPasswordChange: true }); state.sessions.delete(user.token); audit(user, '退出登录', user.id, '成功'); await persistStorage(); return send(res, 200, ok(null, requestId)); }
  if (req.method === 'POST' && (path === '/admin/auth/change-password' || path === '/admin/auth/password')) {
    const body = await json(req); const user = await actor(req, { allowPasswordChange: true });
    const idem = idempotent(req, user);
    if (idem?.data) return send(res, 200, idem.data);
    const oldPassword = String(body.oldPassword || body.currentPassword || ''); const newPassword = String(body.newPassword || body.password || '');
    if (!verify(oldPassword, user.passwordHash)) throw error(40304, '当前密码错误');
    if (newPassword.length < 8) throw error(42201, '新密码至少 8 位');
    if (verify(newPassword, user.passwordHash)) throw error(42201, '新密码不能与当前密码相同');
    user.passwordHash = hash(newPassword); user.passwordChangeRequired = false; user.updatedAt = now(); users.set(user.id, user);
    // A password change invalidates every other bearer session for this user.
    // Keep the session used for the change alive so the caller can continue
    // after first-login enforcement; all previously issued tokens are revoked.
    for (const [token, session] of state.sessions) {
      if (session.userId === user.id && token !== user.token) state.sessions.delete(token);
    }
    audit(user, '修改登录密码', user.id, '已生效'); await persistStorage();
    const response = ok({ id: user.id, mustChangePassword: false }, requestId);
    finishIdempotent(idem, response);
    return send(res, 200, response);
  }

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

  const user = await actor(req);
  await refreshStorageState();
  const body = ['POST', 'PUT', 'PATCH', 'DELETE'].includes(req.method) ? await json(req) : {};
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
  let mutated = false;
  const get = (pattern, fn, roles = ['admin', 'risk']) => { const p = route('GET', pattern, path); if (!p || req.method !== 'GET') return null; requireRole(user, roles); return fn(p, q, user); };
  const write = (verb, pattern, fn, roles = ['admin', 'risk']) => {
    const p = route(verb, pattern, path);
    if (!p || req.method !== verb) return null;
    requireRole(user, roles);
    mutated = true;
    const idem = idempotent(req, user);
    if (idem.data) return idem.data;
    const result = fn(p, body, user);
    if (result && typeof result.then === 'function') return result.then((value) => { finishIdempotent(idem, value); return value; });
    finishIdempotent(idem, result);
    return result;
  };
  let result;
  if ((result = get('/admin/monitor/overview', () => { const agent = agentSnapshot(); return ok({ snapshotAt: now(), stale: agent.stale, metrics: state.metrics, controlPlane: controlPlaneReadiness({ role: ADMIN_BACKEND_ROLE, state }), abnormalAccounts: state.accounts.filter((a) => a.status !== 'ok'), alerts: state.alerts.slice(0, 5), recentAudits: state.audits.slice(0, 5), agent }, requestId); }))) {}
  else if ((result = get('/admin/monitor/broker-connections', () => ok(state.accounts.map(publicFundAccount), requestId)))) {}
  else if ((result = get('/admin/monitor/engine', () => ok({ ...state.metrics.engines, childRate: state.metrics.childRate }, requestId)))) {}
  // 新版管理端的四个业务域。这里不按“管理员/风控岗”过滤，登录身份只代表一个管理账号。
  else if ((result = get('/admin/management-accounts', async () => ok((mysqlRepository ? await mysqlRepository.listAdminUsers() : [...users.values()]).map(publicManagementAccount), requestId)))) {}
  else if ((result = get('/admin/fund-accounts', () => ok(state.accounts.map(publicFundAccount), requestId)))) {}
  else if ((result = get('/admin/trading-accounts', () => ok(state.tradingAccounts.map(publicTradingAccount), requestId)))) {}
  else if ((result = get('/admin/account-opening-requests', (_, query) => {
    let values = state.openingApplications;
    if (query.state) values = values.filter((item) => item.state === query.state);
    if (query.accountType) values = values.filter((item) => item.accountType === query.accountType);
    return ok(listPage(values.map(publicOpeningApplication), query), requestId);
  }))) {}
  else if ((result = get('/admin/account-opening-requests/:id', (p) => {
    const item = state.openingApplications.find((entry) => entry.id === p.id);
    if (!item) throw error(42204, '开户申请不存在');
    return ok(publicOpeningApplication(item), requestId);
  }))) {}
  else if ((result = get('/admin/strategies', () => ok(state.strategies.map(publicStrategy), requestId), ['admin']))) {}
  else if ((result = get('/admin/account-bindings', (_, query) => {
    let values = state.accountBindings;
    if (query.accountId) values = values.filter((item) => item.accountId === query.accountId);
    if (query.productId) values = values.filter((item) => item.productId === query.productId);
    if (query.strategyId) values = values.filter((item) => item.strategyId === query.strategyId);
    return ok(values.map(publicBinding), requestId);
  }))) {}
  else if ((result = get('/admin/approval-records', (_, query) => {
    let values = state.approvalRecords;
    if (query.targetType) values = values.filter((item) => item.targetType === query.targetType);
    if (query.targetId) values = values.filter((item) => item.targetId === query.targetId);
    if (query.state) values = values.filter((item) => item.state === query.state);
    return ok({ items: values, total: values.length }, requestId);
  }))) {}
  else if ((result = get('/admin/connection-configs', () => ok(state.connectionConfigs.map(publicConnectionConfig), requestId), ['admin']))) {}
  else if ((result = get('/admin/config/versions', (_, query) => {
    let values = state.configVersions;
    if (query.configType) values = values.filter((item) => item.configType === query.configType);
    if (query.state) values = values.filter((item) => item.state === query.state);
    return ok({ items: values, total: values.length }, requestId);
  }))) {}
  else if ((result = get('/admin/config/versions/:id', (p) => {
    const item = state.configVersions.find((entry) => entry.id === p.id);
    if (!item) throw error(42204, '配置版本不存在');
    return ok(item, requestId);
  }))) {}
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
  else if ((result = get('/admin/users', async () => ok((mysqlRepository ? await mysqlRepository.listAdminUsers() : [...users.values()]).map(publicManagementAccount), requestId), ['admin']))) {}
  else if ((result = get('/admin/products', () => ok(state.products, requestId), ['admin']))) {}
  else if ((result = get('/admin/accounts', () => ok(state.accounts.map(publicFundAccount), requestId), ['admin']))) {}
  else if ((result = get('/admin/broker-templates', () => ok(state.templates.map(publicBrokerTemplate), requestId), ['admin']))) {}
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
  else if ((result = write('POST', '/admin/management-accounts', async (_, b, u) => {
    const login = String(b.login || b.username || '').trim();
    if (!login || login.length < 2) throw error(42201, '管理账号不能为空');
    if (mysqlRepository ? await mysqlRepository.getAdminUser(login) : users.has(login)) throw error(40901, '管理账号已存在');
    const password = String(b.initialPassword || b.password || '');
    if (password.length < 6) throw error(42201, '初始密码至少 6 位');
    const item = { id: login, role: b.role === 'risk' ? 'risk' : 'admin', passwordHash: hash(password), totp: String(b.totp || '000000'), status: 'active', passwordChangeRequired: true, createdAt: now(), lastLoginAt: null };
    if (mysqlRepository) await mysqlRepository.createAdminUser(item);
    users.set(item.id, item);
    audit(u, '创建管理账号', item.id, '已生效', null, publicManagementAccount(item));
    return ok(publicManagementAccount(item), requestId);
  }))) {}
  else if ((result = write('PATCH', '/admin/management-accounts/:id', async (p, b, u) => {
    const item = mysqlRepository ? await mysqlRepository.getAdminUser(p.id) : users.get(p.id); if (!item) throw error(42204, '管理账号不存在');
    if (b.status && !['active', 'locked'].includes(b.status)) throw error(42201, '账号状态无效');
    const before = publicManagementAccount(item); if (b.status) item.status = b.status;
    if (mysqlRepository) await mysqlRepository.updateAdminUser(item);
    users.set(item.id, item);
    audit(u, '更新管理账号', item.id, '已生效', before, publicManagementAccount(item));
    return ok(publicManagementAccount(item), requestId);
  }))) {}
  else if ((result = write('DELETE', '/admin/management-accounts/:id', async (p, _, u) => {
    if (p.id === 'root') throw error(40301, 'root 账号不能删除');
    const item = mysqlRepository ? await mysqlRepository.getAdminUser(p.id) : users.get(p.id); if (!item) throw error(42204, '管理账号不存在');
    if (mysqlRepository) await mysqlRepository.deleteAdminUser(p.id);
    users.delete(p.id); for (const [token, session] of state.sessions) if (session.userId === p.id) state.sessions.delete(token);
    audit(u, '删除管理账号', p.id, '已生效'); return ok({ id: p.id, deleted: true }, requestId);
  }))) {}
  else if ((result = write('POST', '/admin/management-accounts/:id/kick', (p, _, u) => {
    const item = users.get(p.id); if (!item) throw error(42204, '管理账号不存在');
    for (const [token, session] of state.sessions) if (session.userId === p.id) state.sessions.delete(token);
    audit(u, '强制下线管理账号', p.id, '已生效'); return ok({ id: p.id, kicked: true }, requestId);
  }))) {}
  else if ((result = write('POST', '/admin/account-opening-requests', (_, b, u) => {
    const accountType = ['fund', 'trading'].includes(String(b.accountType || 'fund')) ? String(b.accountType || 'fund') : null;
    if (!accountType) throw error(42201, '开户类型必须是 fund 或 trading');
    const productId = b.productId ? String(b.productId) : null;
    if (productId && !state.products.some((item) => item.id === productId)) throw error(42204, '产品不存在');
    const strategyId = b.strategyId ? String(b.strategyId) : null;
    if (strategyId && (!state.strategies.some((strategy) => strategy.id === strategyId) || (productId && !state.strategies.find((strategy) => strategy.id === strategyId).productIds.includes(productId)))) throw error(42201, '策略不存在或未绑定该产品');
    const templateId = b.templateId ? String(b.templateId) : null;
    if (templateId && !state.templates.some((template) => template.id === templateId)) throw error(42204, '柜台模板不存在');
    const connectionConfigId = b.connectionConfigId ? String(b.connectionConfigId) : null;
    if (connectionConfigId && !state.connectionConfigs.some((config) => config.id === connectionConfigId && (!templateId || config.templateId === templateId))) throw error(42204, '连接配置不存在或与柜台模板不匹配');
    const applicantName = String(b.applicantName || b.name || '').trim(); if (!applicantName) throw error(42201, '开户申请名称不能为空');
    const item = {
      id: String(b.id || `OPEN-${new Date().toISOString().replace(/[-:.TZ]/g, '').slice(0, 14)}-${state.openingApplications.length + 1}`),
      accountType, applicantName, name: String(b.name || b.applicantName || '').trim(),
      productId, strategyId, brokerType: String(b.brokerType || b.broker || 'LDP'), templateId, connectionConfigId,
      accountNoMasked: b.accountNo ? `****${String(b.accountNo).slice(-4)}` : (b.accountNoMasked || null),
      permissions: Array.isArray(b.permissions) ? [...new Set(b.permissions.map(String))] : ['现货'], credentialsRef: b.credentialsRef || b.secretRef || null,
      state: 'PENDING_REVIEW', requestedBy: u.id, requestedAt: now(), reason: b.reason || null, createdAt: now(), updatedAt: now(), reviewReason: null,
    };
    if (state.openingApplications.some((entry) => entry.id === item.id)) throw error(40901, '开户申请已存在');
    state.openingApplications.unshift(item);
    addApprovalRecord({ targetType: 'account_opening', targetId: item.id, action: 'SUBMIT', state: 'PENDING_REVIEW', actor: u });
    enqueueOutbox('ACCOUNT_OPENING_SUBMITTED', 'account_opening_request', item.id, { state: item.state }, u.id);
    audit(u, '提交开户申请', item.id, '待复核', null, publicOpeningApplication(item));
    return ok(publicOpeningApplication(item), requestId);
  }))) {}
  else if ((result = write('POST', '/admin/account-opening-requests/:id/review', (p, b, u) => {
    const item = state.openingApplications.find((entry) => entry.id === p.id); if (!item) throw error(42204, '开户申请不存在');
    if (!['approve', 'reject'].includes(b.action)) throw error(42201, '审核动作必须是 approve 或 reject');
    if (item.state !== 'PENDING_REVIEW') throw error(40902, '开户申请当前状态不可审核');
    const reviewer = requireReviewer(u, b); const before = item.state;
    item.state = b.action === 'approve' ? 'APPROVED' : 'REJECTED'; item.reviewerId = reviewer.id; item.reviewedAt = now(); item.reviewReason = b.reason || null; item.updatedAt = now();
    const approval = addApprovalRecord({ targetType: 'account_opening', targetId: item.id, action: b.action.toUpperCase(), state: item.state, actor: u, reviewer, reason: b.reason || null });
    enqueueOutbox('ACCOUNT_OPENING_REVIEWED', 'account_opening_request', item.id, { state: item.state, reviewerId: reviewer.id }, u.id);
    audit(u, '审核开户申请', item.id, item.state, before, publicOpeningApplication(item));
    return ok({ ...publicOpeningApplication(item), approvalRecordId: approval.id }, requestId);
  }))) {}
  else if ((result = write('POST', '/admin/account-opening-requests/:id/provision', (p, b, u) => {
    const item = state.openingApplications.find((entry) => entry.id === p.id); if (!item) throw error(42204, '开户申请不存在');
    if (item.state !== 'APPROVED' && item.state !== 'PROVISIONING') throw error(40902, '开户申请未通过审核');
    item.state = b.connected === true ? 'CONNECTED' : (b.connected === false ? 'FAILED' : 'PROVISIONING'); item.connectionState = item.state; item.updatedAt = now();
    if (item.state === 'CONNECTED') {
      if (item.accountType === 'fund') {
        const accountId = String(b.accountId || item.accountId || `FUND-${item.id}`); let account = state.accounts.find((entry) => entry.id === accountId);
        if (!account) { account = { id: accountId, name: item.name || item.applicantName, productId: item.productId, accountNoMasked: item.accountNoMasked, broker: item.brokerType, brokerType: item.brokerType, templateId: item.templateId, connectionConfigId: item.connectionConfigId, status: 'ok', lifecycleStatus: 'active', connectionState: 'CONNECTED', permissions: item.permissions || ['现货'], heartbeatMs: null, reconnects: 0, createdAt: now(), updatedAt: now() }; state.accounts.push(account); enqueueOutbox('FUND_ACCOUNT_CREATED', 'fund_account', account.id, publicFundAccount(account), u.id); }
        else { account.status = 'ok'; account.lifecycleStatus = 'active'; account.connectionState = 'CONNECTED'; account.updatedAt = now(); }
        item.accountId = account.id;
        if (item.strategyId && !state.accountBindings.some((binding) => binding.accountId === account.id && binding.strategyId === item.strategyId && binding.status === 'active')) state.accountBindings.unshift({ id: `BIND-${randomUUID().slice(0, 8)}`, accountType: 'fund', accountId: account.id, productId: item.productId, strategyId: item.strategyId, status: 'active', createdAt: now(), updatedAt: now() });
      } else {
        const accountId = String(b.accountId || item.accountId || `TRD-${item.id}`); let account = state.tradingAccounts.find((entry) => entry.id === accountId);
        if (!account) { account = { id: accountId, name: item.name || item.applicantName, productId: item.productId, strategyIds: [], permissions: item.permissions || ['现货'], status: 'active', lifecycleStatus: 'active', fundAccountIds: [], createdAt: now(), updatedAt: now() }; state.tradingAccounts.push(account); enqueueOutbox('TRADING_ACCOUNT_CREATED', 'trading_account', account.id, publicTradingAccount(account), u.id); }
        else { account.status = 'active'; account.lifecycleStatus = 'active'; account.updatedAt = now(); }
        item.accountId = account.id;
        if (item.strategyId && !state.accountBindings.some((binding) => binding.accountId === account.id && binding.strategyId === item.strategyId && binding.status === 'active')) state.accountBindings.unshift({ id: `BIND-${randomUUID().slice(0, 8)}`, accountType: 'trading', accountId: account.id, productId: item.productId, strategyId: item.strategyId, status: 'active', createdAt: now(), updatedAt: now() });
      }
    }
    enqueueOutbox('ACCOUNT_OPENING_PROVISIONED', 'account_opening_request', item.id, { state: item.state }, u.id);
    audit(u, '更新开户申请连接状态', item.id, item.state, null, publicOpeningApplication(item));
    return ok(publicOpeningApplication(item), requestId);
  }))) {}
  else if ((result = write('POST', '/admin/strategies', (_, b, u) => {
    const name = String(b.name || '').trim(); if (!name) throw error(42201, '策略名称不能为空');
    const productIds = Array.isArray(b.productIds) ? [...new Set(b.productIds.map(String))] : (b.productId ? [String(b.productId)] : []);
    if (!productIds.length) throw error(42201, '策略至少要绑定一个产品');
    if (productIds.some((id) => !state.products.some((product) => product.id === id))) throw error(42204, '产品不存在');
    const id = String(b.id || `STRAT-${String(state.strategies.length + 1).padStart(3, '0')}`);
    if (state.strategies.some((item) => item.id === id)) throw error(40901, '策略已存在');
    const item = { id, name, productIds, status: 'active', createdAt: now(), updatedAt: now() }; state.strategies.push(item);
    productIds.forEach((productId) => { const product = state.products.find((entry) => entry.id === productId); product.strategyIds = [...new Set([...(product.strategyIds || []), id])]; });
    enqueueOutbox('STRATEGY_CREATED', 'strategy', id, item, u.id); audit(u, '创建策略', id, '已生效', null, publicStrategy(item)); return ok(publicStrategy(item), requestId);
  }))) {}
  else if ((result = write('PATCH', '/admin/strategies/:id', (p, b, u) => {
    const item = state.strategies.find((entry) => entry.id === p.id); if (!item) throw error(42204, '策略不存在');
    const before = publicStrategy(item); if (b.name) item.name = String(b.name).trim(); if (b.status) item.status = String(b.status);
    if (Array.isArray(b.productIds)) {
      if (!b.productIds.length) throw error(42201, '策略至少要绑定一个产品');
      if (b.productIds.some((id) => !state.products.some((product) => product.id === id))) throw error(42204, '产品不存在');
      const previousProductIds = item.productIds || [];
      item.productIds = [...new Set(b.productIds.map(String))];
      previousProductIds.forEach((productId) => { if (!item.productIds.includes(productId)) { const product = state.products.find((entry) => entry.id === productId); if (product) product.strategyIds = (product.strategyIds || []).filter((strategyId) => strategyId !== item.id); } });
      item.productIds.forEach((productId) => { const product = state.products.find((entry) => entry.id === productId); if (product) product.strategyIds = [...new Set([...(product.strategyIds || []), item.id])]; });
    }
    item.updatedAt = now(); enqueueOutbox('STRATEGY_UPDATED', 'strategy', item.id, item, u.id); audit(u, '更新策略', item.id, '已生效', before, publicStrategy(item)); return ok(publicStrategy(item), requestId);
  }))) {}
  else if ((result = write('POST', '/admin/account-bindings', (_, b, u) => {
    const accountType = ['fund', 'trading'].includes(String(b.accountType || 'fund')) ? String(b.accountType || 'fund') : null;
    const accountId = String(b.accountId || ''); if (!accountType || !accountId) throw error(42201, '账户类型和账户 ID 不能为空');
    const target = accountType === 'fund' ? state.accounts.find((item) => item.id === accountId) : state.tradingAccounts.find((item) => item.id === accountId);
    if (!target) throw error(42204, '账户不存在');
    const productId = String(b.productId || target.productId || ''); if (productId && !state.products.some((item) => item.id === productId)) throw error(42204, '产品不存在');
    const strategyId = b.strategyId ? String(b.strategyId) : null; if (strategyId && !state.strategies.some((item) => item.id === strategyId)) throw error(42204, '策略不存在');
    if (strategyId && productId && !state.strategies.find((item) => item.id === strategyId).productIds.includes(productId)) throw error(42201, '策略未绑定该产品');
    if (state.accountBindings.some((item) => item.accountType === accountType && item.accountId === accountId && item.productId === (productId || null) && item.strategyId === strategyId && item.status === 'active')) throw error(40901, '账户绑定已存在');
    const item = { id: String(b.id || `BIND-${randomUUID().slice(0, 8)}`), accountType, accountId, productId: productId || null, strategyId, status: 'active', createdAt: now(), updatedAt: now() };
    state.accountBindings.unshift(item); target.strategyIds = [...new Set([...(target.strategyIds || []), ...(strategyId ? [strategyId] : [])])];
    if (accountType === 'fund' && productId) target.productId = productId;
    enqueueOutbox('ACCOUNT_BINDING_CHANGED', 'account_binding', item.id, item, u.id); audit(u, '绑定产品策略账户', item.id, '已生效', null, item); return ok(publicBinding(item), requestId);
  }))) {}
  else if ((result = write('DELETE', '/admin/account-bindings/:id', (p, _, u) => {
    const item = state.accountBindings.find((entry) => entry.id === p.id); if (!item) throw error(42204, '账户绑定不存在');
    item.status = 'removed'; item.updatedAt = now(); enqueueOutbox('ACCOUNT_BINDING_REMOVED', 'account_binding', item.id, item, u.id); audit(u, '解除产品策略账户绑定', item.id, '已生效', 'active', item.status); return ok(publicBinding(item), requestId);
  }))) {}
  else if ((result = write('POST', '/admin/trading-accounts', (_, b, u) => {
    const name = String(b.name || '').trim(); if (!name) throw error(42201, '交易账号名称不能为空');
    const id = String(b.id || `TRD-${String(state.tradingAccounts.length + 1).padStart(3, '0')}`);
    if (state.tradingAccounts.some((item) => item.id === id)) throw error(40901, '交易账号已存在');
    const fundAccountIds = Array.isArray(b.fundAccountIds) ? b.fundAccountIds : [];
    if (fundAccountIds.some((fundId) => !state.accounts.some((item) => item.id === fundId))) throw error(42204, '绑定的资金账户不存在');
    const productId = b.productId ? String(b.productId) : null; if (productId && !state.products.some((product) => product.id === productId)) throw error(42204, '产品不存在');
    const strategyIds = Array.isArray(b.strategyIds) ? [...new Set(b.strategyIds.map(String))] : [];
    if (strategyIds.some((strategyId) => !state.strategies.some((strategy) => strategy.id === strategyId))) throw error(42204, '策略不存在');
    const item = { id, name, productId, strategyIds, permissions: Array.isArray(b.permissions) ? [...new Set(b.permissions.map(String))] : ['现货'], status: normalizeAccountStatus(b.status, 'active'), lifecycleStatus: normalizeAccountStatus(b.status, 'active'), fundAccountIds, createdAt: now(), updatedAt: now() }; state.tradingAccounts.push(item);
    enqueueOutbox('TRADING_ACCOUNT_CREATED', 'trading_account', id, item, u.id); audit(u, '创建交易账号', id, '已生效', null, item); return ok(publicTradingAccount(item), requestId);
  }))) {}
  else if ((result = write('PATCH', '/admin/trading-accounts/:id', (p, b, u) => {
    const item = state.tradingAccounts.find((entry) => entry.id === p.id); if (!item) throw error(42204, '交易账号不存在');
    const before = publicTradingAccount(item); if (b.name) item.name = String(b.name).trim(); if (b.status) { item.status = normalizeAccountStatus(b.status, item.status); item.lifecycleStatus = item.status; }
    if (b.productId) { if (!state.products.some((product) => product.id === b.productId)) throw error(42204, '产品不存在'); item.productId = String(b.productId); }
    if (Array.isArray(b.strategyIds)) { if (b.strategyIds.some((strategyId) => !state.strategies.some((strategy) => strategy.id === strategyId))) throw error(42204, '策略不存在'); item.strategyIds = [...new Set(b.strategyIds.map(String))]; }
    if (Array.isArray(b.permissions)) item.permissions = [...new Set(b.permissions.map(String))];
    item.updatedAt = now(); enqueueOutbox('TRADING_ACCOUNT_UPDATED', 'trading_account', item.id, item, u.id); audit(u, '更新交易账号', item.id, '已生效', before, publicTradingAccount(item)); return ok(publicTradingAccount(item), requestId);
  }))) {}
  else if ((result = write('PUT', '/admin/trading-accounts/:id/permissions', (p, b, u) => { const item = state.tradingAccounts.find((entry) => entry.id === p.id); if (!item) throw error(42204, '交易账号不存在'); if (!Array.isArray(b.permissions) || !b.permissions.length) throw error(42201, '权限必须是非空数组'); const before = [...(item.permissions || [])]; item.permissions = [...new Set(b.permissions.map(String))]; item.updatedAt = now(); enqueueOutbox('ACCOUNT_PERMISSIONS_CHANGED', 'trading_account', item.id, { permissions: item.permissions }, u.id); audit(u, '更新交易账号权限', item.id, '已生效', before, item.permissions); return ok(publicTradingAccount(item), requestId); }, ['admin']))) {}
  else if ((result = write('POST', '/admin/trading-accounts/:id/actions', (p, b, u) => {
    const item = state.tradingAccounts.find((entry) => entry.id === p.id); if (!item) throw error(42204, '交易账号不存在');
    if (!['enable', 'disable'].includes(b.action)) throw error(42201, '不支持的交易账号操作'); const reviewer = b.action === 'disable' ? requireReviewer(u, b) : null;
    const before = item.status; item.status = b.action === 'enable' ? 'active' : 'disabled'; item.lifecycleStatus = item.status; item.updatedAt = now(); const commandId = randomUUID();
    if (reviewer) addApprovalRecord({ targetType: 'trading_account', targetId: item.id, action: 'DISABLE', state: 'APPROVED', actor: u, reviewer, reason: b.reason || null });
    enqueueOutbox('TRADING_ACCOUNT_ACTION', 'trading_account', item.id, { commandId, action: b.action, state: item.status }, u.id); audit(u, `交易账号${b.action}`, item.id, '已受理', before, item.status); return ok({ commandId, account: publicTradingAccount(item) }, requestId);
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
    const productId = String(b.productId || 'P001'); if (!state.products.some((product) => product.id === productId)) throw error(42204, '产品不存在');
    const templateId = b.templateId ? String(b.templateId) : null; if (templateId && !state.templates.some((template) => template.id === templateId)) throw error(42204, '柜台模板不存在');
    const connectionConfigId = b.connectionConfigId ? String(b.connectionConfigId) : null; if (connectionConfigId && !state.connectionConfigs.some((config) => config.id === connectionConfigId)) throw error(42204, '连接配置不存在');
    const item = { id, name: String(b.name || id), accountNoMasked: b.accountNo ? `****${String(b.accountNo).slice(-4)}` : (b.accountNoMasked || null), productId, broker: String(b.broker || b.brokerType || 'LDP'), brokerType: String(b.brokerType || b.broker || 'LDP'), templateId, connectionConfigId, status: normalizeAccountStatus(b.status, 'ok'), lifecycleStatus: normalizeAccountStatus(b.status, 'active'), connectionState: b.connectionState || 'DISCONNECTED', permissions: Array.isArray(b.permissions) ? [...new Set(b.permissions.map(String))] : ['现货'], heartbeatMs: null, reconnects: 0, createdAt: now(), updatedAt: now() };
    state.accounts.push(item); enqueueOutbox('FUND_ACCOUNT_CREATED', 'fund_account', id, publicFundAccount(item), u.id); audit(u, '创建交易资金账户', id, '已生效', null, publicFundAccount(item)); return ok(publicFundAccount(item), requestId);
  }))) {}
  else if ((result = write('PATCH', '/admin/fund-accounts/:id', (p, b, u) => {
    const item = state.accounts.find((entry) => entry.id === p.id); if (!item) throw error(42204, '资金账户不存在');
    const before = publicFundAccount(item);
    if (b.name) item.name = String(b.name).trim();
    if (b.productId) { if (!state.products.some((product) => product.id === b.productId)) throw error(42204, '产品不存在'); item.productId = String(b.productId); }
    if (b.broker || b.brokerType) { item.broker = String(b.broker || b.brokerType); item.brokerType = String(b.brokerType || b.broker); }
    if (b.templateId !== undefined) { if (b.templateId && !state.templates.some((template) => template.id === b.templateId)) throw error(42204, '柜台模板不存在'); item.templateId = b.templateId || null; }
    if (b.connectionConfigId !== undefined) { if (b.connectionConfigId && !state.connectionConfigs.some((config) => config.id === b.connectionConfigId)) throw error(42204, '连接配置不存在'); item.connectionConfigId = b.connectionConfigId || null; }
    if (Array.isArray(b.permissions)) item.permissions = [...new Set(b.permissions.map(String))];
    if (b.status) { item.status = normalizeAccountStatus(b.status, item.status); item.lifecycleStatus = item.status; }
    if (b.connectionState) item.connectionState = String(b.connectionState);
    item.updatedAt = now(); enqueueOutbox('FUND_ACCOUNT_UPDATED', 'fund_account', item.id, publicFundAccount(item), u.id); audit(u, '更新交易资金账户', item.id, '已生效', before, publicFundAccount(item)); return ok(publicFundAccount(item), requestId);
  }))) {}
  else if ((result = write('DELETE', '/admin/fund-accounts/:id', (p, _, u) => {
    const index = state.accounts.findIndex((item) => item.id === p.id); if (index < 0) throw error(42204, '资金账户不存在');
    state.tradingAccounts.forEach((account) => { account.fundAccountIds = account.fundAccountIds.filter((fundId) => fundId !== p.id); });
    const [item] = state.accounts.splice(index, 1); audit(u, '删除交易资金账户', p.id, '已生效'); return ok({ id: item.id, deleted: true }, requestId);
  }))) {}
  else if ((result = write('POST', '/admin/broker-templates', (_, b, u) => {
    const name = String(b.name || '').trim(); const brokerType = String(b.brokerType || b.broker || '').trim();
    if (!name || !brokerType) throw error(42201, '柜台模板名称和类型不能为空');
    const id = String(b.id || `TPL-${brokerType}-${state.templates.length + 1}`); if (state.templates.some((item) => item.id === id)) throw error(40901, '柜台模板已存在');
    const item = { id, name, brokerType, protocolVersion: String(b.protocolVersion || '1.0'), front: b.front || '***', secretRef: b.secretRef || null, publicConfig: b.publicConfig || {}, status: 'active', createdAt: now(), updatedAt: now() };
    state.templates.push(item); enqueueOutbox('BROKER_TEMPLATE_CREATED', 'broker_template', id, publicBrokerTemplate(item), u.id); audit(u, '创建柜台模板', id, '已生效', null, publicBrokerTemplate(item)); return ok(publicBrokerTemplate(item), requestId);
  }))) {}
  else if ((result = write('PATCH', '/admin/broker-templates/:id', (p, b, u) => {
    const item = state.templates.find((entry) => entry.id === p.id); if (!item) throw error(42204, '柜台模板不存在');
    const before = publicBrokerTemplate(item); if (b.name) item.name = String(b.name).trim(); if (b.brokerType) item.brokerType = String(b.brokerType); if (b.protocolVersion) item.protocolVersion = String(b.protocolVersion); if (b.front) item.front = String(b.front); if (b.secretRef !== undefined) item.secretRef = b.secretRef || null; if (b.publicConfig) item.publicConfig = b.publicConfig; if (b.status) item.status = String(b.status); item.updatedAt = now();
    enqueueOutbox('BROKER_TEMPLATE_UPDATED', 'broker_template', item.id, publicBrokerTemplate(item), u.id); audit(u, '更新柜台模板', item.id, '已生效', before, publicBrokerTemplate(item)); return ok(publicBrokerTemplate(item), requestId);
  }))) {}
  else if ((result = write('DELETE', '/admin/broker-templates/:id', (p, _, u) => {
    const item = state.templates.find((entry) => entry.id === p.id); if (!item) throw error(42204, '柜台模板不存在');
    if (state.accounts.some((account) => account.templateId === item.id)) throw error(40902, '柜台模板仍被账户引用');
    item.status = 'disabled'; item.updatedAt = now(); enqueueOutbox('BROKER_TEMPLATE_DISABLED', 'broker_template', item.id, { state: item.status }, u.id); audit(u, '停用柜台模板', item.id, '已生效'); return ok(publicBrokerTemplate(item), requestId);
  }))) {}
  else if ((result = write('POST', '/admin/connection-configs', (_, b, u) => {
    const templateId = String(b.templateId || ''); if (!templateId || !state.templates.some((template) => template.id === templateId)) throw error(42204, '柜台模板不存在');
    const id = String(b.id || `CONN-${state.connectionConfigs.length + 1}`); if (state.connectionConfigs.some((item) => item.id === id)) throw error(40901, '连接配置已存在');
    const template = state.templates.find((item) => item.id === templateId); const item = { id, name: String(b.name || id), templateId, brokerType: template.brokerType, secretRef: b.secretRef || null, publicConfig: b.publicConfig || {}, state: 'DRAFT', version: 1, proposerId: u.id, reviewerId: null, createdAt: now(), updatedAt: now() };
    state.connectionConfigs.push(item); enqueueOutbox('CONNECTION_CONFIG_CREATED', 'connection_config', id, publicConnectionConfig(item), u.id); audit(u, '创建柜台连接配置', id, '草稿', null, publicConnectionConfig(item)); return ok(publicConnectionConfig(item), requestId);
  }))) {}
  else if ((result = write('PATCH', '/admin/connection-configs/:id', (p, b, u) => {
    const item = state.connectionConfigs.find((entry) => entry.id === p.id); if (!item) throw error(42204, '连接配置不存在'); if (item.state === 'PUBLISHED') throw error(40902, '已发布配置不能直接修改，请创建新版本');
    const before = publicConnectionConfig(item); if (b.name) item.name = String(b.name); if (b.secretRef !== undefined) item.secretRef = b.secretRef || null; if (b.publicConfig) item.publicConfig = b.publicConfig; item.version += 1; item.state = 'DRAFT'; item.reviewerId = null; item.updatedAt = now(); enqueueOutbox('CONNECTION_CONFIG_UPDATED', 'connection_config', item.id, publicConnectionConfig(item), u.id); audit(u, '更新柜台连接配置', item.id, '草稿', before, publicConnectionConfig(item)); return ok(publicConnectionConfig(item), requestId);
  }))) {}
  else if ((result = write('POST', '/admin/connection-configs/:id/review', (p, b, u) => {
    const item = state.connectionConfigs.find((entry) => entry.id === p.id); if (!item) throw error(42204, '连接配置不存在'); if (!['approve', 'reject'].includes(b.action)) throw error(42201, '审核动作必须是 approve 或 reject'); if (item.state !== 'DRAFT') throw error(40902, '连接配置当前状态不可审核');
    const reviewer = requireReviewer(u, b); const before = item.state; item.state = b.action === 'approve' ? 'APPROVED' : 'REJECTED'; item.reviewerId = reviewer.id; item.reviewedAt = now(); item.updatedAt = now(); addApprovalRecord({ targetType: 'connection_config', targetId: item.id, action: b.action.toUpperCase(), state: item.state, actor: u, reviewer, reason: b.reason || null }); audit(u, '审核柜台连接配置', item.id, item.state, before, publicConnectionConfig(item)); return ok(publicConnectionConfig(item), requestId);
  }))) {}
  else if ((result = write('POST', '/admin/connection-configs/:id/publish', (p, _, u) => {
    const item = state.connectionConfigs.find((entry) => entry.id === p.id); if (!item) throw error(42204, '连接配置不存在'); if (!['APPROVED', 'PUBLISHED'].includes(item.state)) throw error(40902, '连接配置未通过审核'); const before = item.state; item.state = 'PUBLISHED'; item.updatedAt = now();
    const configVersion = { id: `CFG-CONN-${item.id}-${item.version}`, configType: 'connection', version: item.version, state: 'PUBLISHED', payload: { connectionConfigId: item.id }, proposerId: u.id, reviewerId: u.id, publishedAt: now(), createdAt: now(), updatedAt: now() }; state.configVersions.unshift(configVersion);
    const dispatch = { id: randomUUID(), type: 'connection', version: `${item.id}:${item.version}`, target: 'trade_gateway', state: 'PENDING', time: now() }; state.dispatches.unshift(dispatch); enqueueOutbox('CONNECTION_CONFIG_PUBLISHED', 'connection_config', item.id, { version: item.version, dispatchId: dispatch.id }, u.id); audit(u, '发布柜台连接配置', item.id, '已发布', before, publicConnectionConfig(item)); return ok({ config: publicConnectionConfig(item), dispatch, configVersion }, requestId);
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
  else if ((result = write('POST', '/admin/users', async (_, b, u) => { const idem = idempotent(req, u); if (idem.data) return idem.data; const login = String(b.login || '').trim(); if (!login || (mysqlRepository ? await mysqlRepository.getAdminUser(login) : users.has(login))) throw error(40901, '用户已存在'); const item = { id: login, role: b.role === 'risk' ? 'risk' : 'admin', passwordHash: hash(b.initialPassword || randomUUID()), totp: '000000', status: 'active', passwordChangeRequired: true, createdAt: now(), lastLoginAt: null }; if (mysqlRepository) await mysqlRepository.createAdminUser(item); users.set(item.id, item); const data = { id: item.id, role: item.role }; audit(u, '新建用户', item.id, '已生效', null, data); const out = ok(data, requestId); finishIdempotent(idem, out); return out; }, ['admin']))) {}
  else if ((result = write('POST', '/admin/products', (_, b, u) => { const idem = idempotent(req, u); if (idem.data) return idem.data; if (!b.name) throw error(42201, '产品名称不能为空'); const item = { id: String(b.id || `P${String(state.products.length + 1).padStart(3, '0')}`), name: b.name, type: b.type || '股票多头', nav: String(b.nav || '1.0000'), status: 'active', strategyIds: [], createdAt: now(), updatedAt: now() }; if (state.products.some((product) => product.id === item.id)) throw error(40901, '产品已存在'); state.products.push(item); enqueueOutbox('PRODUCT_CREATED', 'product', item.id, item, u.id); audit(u, '新建产品', item.id, '已生效', null, item); const out = ok(item, requestId); finishIdempotent(idem, out); return out; }, ['admin']))) {}
  else if ((result = write('PATCH', '/admin/products/:id', (p, b, u) => { const item = state.products.find((entry) => entry.id === p.id); if (!item) throw error(42204, '产品不存在'); const before = structuredClone(item); if (b.name) item.name = String(b.name); if (b.type) item.type = String(b.type); if (b.nav !== undefined) item.nav = String(b.nav); if (b.status) item.status = String(b.status); item.updatedAt = now(); enqueueOutbox('PRODUCT_UPDATED', 'product', item.id, item, u.id); audit(u, '更新产品', item.id, '已生效', before, item); return ok(item, requestId); }, ['admin']))) {}
  else if ((result = write('PATCH', '/admin/users/:id', async (p, b, u) => { const item = mysqlRepository ? await mysqlRepository.getAdminUser(p.id) : users.get(p.id); if (!item) throw error(42204, '用户不存在'); const before = { role: item.role, status: item.status }; if (b.role) item.role = b.role; if (b.status) item.status = b.status; if (mysqlRepository) await mysqlRepository.updateAdminUser(item); users.set(item.id, item); audit(u, '修改用户', p.id, '已生效', before, { role: item.role, status: item.status }); return ok({ id: item.id, role: item.role, status: item.status }, requestId); }, ['admin']))) {}
  else if ((result = write('POST', '/admin/users/:id/kick', (p, _, u) => { const item = users.get(p.id); if (!item) throw error(42204, '用户不存在'); for (const [token, session] of state.sessions) if (session.userId === p.id) state.sessions.delete(token); audit(u, '强制下线', p.id, '已生效'); return ok({ userId: p.id, kicked: true }, requestId); }, ['admin']))) {}
  else if ((result = write('POST', '/admin/accounts', (_, b, u) => { if (!b.id || state.accounts.some((x) => x.id === b.id)) throw error(40901, '资金账户已存在'); if (!b.productId || !state.products.some((x) => x.id === b.productId)) throw error(42204, '产品不存在'); const templateId = b.templateId ? String(b.templateId) : null; if (templateId && !state.templates.some((template) => template.id === templateId)) throw error(42204, '柜台模板不存在'); const connectionConfigId = b.connectionConfigId ? String(b.connectionConfigId) : null; if (connectionConfigId && !state.connectionConfigs.some((config) => config.id === connectionConfigId && (!templateId || config.templateId === templateId))) throw error(42204, '连接配置不存在或与柜台模板不匹配'); const item = { id: b.id, name: String(b.name || b.id), productId: b.productId, accountNoMasked: b.accountNo ? `****${String(b.accountNo).slice(-4)}` : (b.accountNoMasked || null), broker: b.broker || b.brokerType || 'LDP', brokerType: b.brokerType || b.broker || 'LDP', templateId, connectionConfigId, status: normalizeAccountStatus(b.status, 'ok'), lifecycleStatus: normalizeAccountStatus(b.status, 'active'), connectionState: b.connectionState || 'DISCONNECTED', permissions: Array.isArray(b.permissions) ? [...new Set(b.permissions)] : ['现货'], heartbeatMs: null, reconnects: 0, createdAt: now(), updatedAt: now() }; state.accounts.push(item); enqueueOutbox('FUND_ACCOUNT_CREATED', 'fund_account', item.id, publicFundAccount(item), u.id); audit(u, '新建资金账户', item.id, '已生效', null, publicFundAccount(item)); return ok(publicFundAccount(item), requestId); }, ['admin']))) {}
  else if ((result = write('PATCH', '/admin/accounts/:id', (p, b, u) => { const item = state.accounts.find((entry) => entry.id === p.id); if (!item) throw error(42204, '资金账户不存在'); const before = publicFundAccount(item); if (b.name) item.name = String(b.name); if (b.permissions) item.permissions = [...new Set(b.permissions.map(String))]; if (b.status) { item.status = normalizeAccountStatus(b.status, item.status); item.lifecycleStatus = item.status; } if (b.templateId !== undefined) { if (b.templateId && !state.templates.some((template) => template.id === b.templateId)) throw error(42204, '柜台模板不存在'); item.templateId = b.templateId || null; } if (b.connectionConfigId !== undefined) { if (b.connectionConfigId && !state.connectionConfigs.every((config) => config.id !== b.connectionConfigId || config.templateId === item.templateId)) throw error(42204, '连接配置与柜台模板不匹配'); item.connectionConfigId = b.connectionConfigId || null; } item.updatedAt = now(); enqueueOutbox('FUND_ACCOUNT_UPDATED', 'fund_account', item.id, publicFundAccount(item), u.id); audit(u, '更新资金账户', item.id, '已生效', before, publicFundAccount(item)); return ok(publicFundAccount(item), requestId); }, ['admin']))) {}
  else if ((result = write('PUT', '/admin/accounts/:id/permissions', (p, b, u) => { const item = state.accounts.find((entry) => entry.id === p.id); if (!item) throw error(42204, '资金账户不存在'); if (!Array.isArray(b.permissions) || !b.permissions.length) throw error(42201, '权限必须是非空数组'); const before = [...(item.permissions || [])]; item.permissions = [...new Set(b.permissions.map(String))]; item.updatedAt = now(); enqueueOutbox('ACCOUNT_PERMISSIONS_CHANGED', 'fund_account', item.id, { permissions: item.permissions }, u.id); audit(u, '更新资金账户权限', item.id, '已生效', before, item.permissions); return ok(publicFundAccount(item), requestId); }, ['admin']))) {}
  else if ((result = write('POST', '/admin/accounts/:id/connectivity-test', (p, _, u) => { const item = state.accounts.find((entry) => entry.id === p.id); if (!item) throw error(42204, '资金账户不存在'); const commandId = randomUUID(); const hasConfig = Boolean(item.templateId && item.connectionConfigId); const resultState = hasConfig ? 'CONNECTED' : 'NOT_CONFIGURED'; audit(u, '测试账户柜台连接', item.id, resultState); return ok({ commandId, accountId: item.id, state: resultState, changedProductionState: false }, requestId); }, ['admin']))) {}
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
  else if ((result = write('POST', '/admin/config/versions', (_, b, u) => {
    const configType = String(b.configType || b.type || '').trim(); if (!configType) throw error(42201, '配置类型不能为空');
    const id = String(b.id || `CFG-${configType.toUpperCase()}-${Date.now()}`); if (state.configVersions.some((item) => item.id === id)) throw error(40901, '配置版本已存在');
    const requestedState = b.state && CONFIG_STATES.has(String(b.state)) ? String(b.state) : 'DRAFT'; if (requestedState === 'PUBLISHED') throw error(42201, '配置版本必须经过审核后发布');
    const item = { id, configType, version: Number(b.version || (state.configVersions.filter((entry) => entry.configType === configType).length + 1)), state: requestedState, payload: b.payload || {}, proposerId: u.id, reviewerId: null, publishedAt: null, createdAt: now(), updatedAt: now() };
    state.configVersions.unshift(item); addApprovalRecord({ targetType: 'config_version', targetId: item.id, action: 'CREATE', state: item.state, actor: u }); audit(u, '创建配置版本', item.id, item.state, null, item); return ok(item, requestId);
  }))) {}
  else if ((result = write('POST', '/admin/config/versions/:id/review', (p, b, u) => {
    const item = state.configVersions.find((entry) => entry.id === p.id); if (!item) throw error(42204, '配置版本不存在'); if (!['approve', 'reject'].includes(b.action)) throw error(42201, '审核动作必须是 approve 或 reject'); if (!['DRAFT', 'PENDING_REVIEW'].includes(item.state)) throw error(40902, '配置版本当前状态不可审核');
    const reviewer = requireReviewer(u, b); const before = item.state; item.state = b.action === 'approve' ? 'APPROVED' : 'REJECTED'; item.reviewerId = reviewer.id; item.reviewedAt = now(); item.updatedAt = now(); addApprovalRecord({ targetType: 'config_version', targetId: item.id, action: b.action.toUpperCase(), state: item.state, actor: u, reviewer, reason: b.reason || null }); audit(u, '审核配置版本', item.id, item.state, before, item); return ok(item, requestId);
  }))) {}
  else if ((result = write('POST', '/admin/config/versions/:id/publish', (p, _, u) => {
    const item = state.configVersions.find((entry) => entry.id === p.id); if (!item) throw error(42204, '配置版本不存在'); if (!['APPROVED', 'PUBLISHED'].includes(item.state)) throw error(40902, '配置版本未通过审核');
    const before = item.state; state.configVersions.filter((entry) => entry.configType === item.configType && entry.state === 'PUBLISHED').forEach((entry) => { entry.state = 'ARCHIVED'; }); item.state = 'PUBLISHED'; item.publishedAt = now(); item.updatedAt = now();
    const dispatch = { id: randomUUID(), type: item.configType, version: `${item.id}:${item.version}`, target: 'trade_gateway', state: 'PENDING', time: now() }; state.dispatches.unshift(dispatch); enqueueOutbox('CONFIG_VERSION_PUBLISHED', 'config_version', item.id, { version: item.version, dispatchId: dispatch.id }, u.id); audit(u, '发布配置版本', item.id, '已发布', before, item); return ok({ configVersion: item, dispatch }, requestId);
  }))) {}
  else if ((result = get('/admin/config/dispatches', () => ok(state.dispatches, requestId)))) {}
  else if ((result = get('/admin/control/outbox', () => ok({ configured: Boolean(RUNTIME_CONFIG.outboxDispatchUrl), running: outboxWorker.isRunning(), items: state.outbox.slice(0, 100) }, requestId), ['admin', 'risk']))) {}
  else if ((result = write('POST', '/admin/control/outbox/:id/retry', (p, _, u) => {
    const event = state.outbox.find((item) => item.id === p.id);
    if (!event) throw error(42204, 'outbox 事件不存在');
    if (event.state === 'PUBLISHED') throw error(40902, '已发布事件不能重试');
    event.state = 'PENDING'; event.nextAttemptAt = null; event.lastError = null;
    audit(u, '重试控制面下发', event.id, '已重新排队');
    return ok({ id: event.id, state: event.state, dispatchConfigured: Boolean(RUNTIME_CONFIG.outboxDispatchUrl) }, requestId);
  }, ['admin', 'risk']))) {}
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
  else if ((result = write('POST', '/admin/audit-logs/export', (_, b, u) => { const exportId = randomUUID(); const rows = state.audits.filter((x) => !b.actor || x.actor === b.actor).map((row) => ({ ...row })); state.auditExports.set(exportId, { actorId: u.id, createdAt: now(), rows }); audit(u, '导出 CSV', 'audit-logs', '已留痕', null, { exportId, rows: rows.length, filter: b }); return ok({ exportId, state: 'READY', rows: rows.length, downloadUrl: `/admin/audit-logs/exports/${exportId}` }, requestId); }, ['risk']))) {}
  else if ((result = get('/admin/audit-logs/exports/:id', (p, _, requester) => { const exportRecord = state.auditExports.get(p.id); if (!exportRecord) throw error(42204, '导出记录不存在'); if (exportRecord.actorId !== requester.id) throw error(40301, '无权访问该导出'); state.auditExports.delete(p.id); return ok({ exportId: p.id, state: 'READY', contentType: 'text/csv', rows: exportRecord.rows }, requestId); }, ['risk']))) {}
  else if ((result = write('POST', '/admin/emergency/global-stop', (_, b, u) => { const reviewer = requireReviewer(u, b); const before = state.emergency.global; state.emergency.global = b.action === 'resume' ? 'RUNNING' : 'STOPPED'; const commandId = randomUUID(); const dispatch = enqueueOutbox('GLOBAL_EMERGENCY_CONTROL', 'global', 'global', { commandId, action: b.action === 'resume' ? 'resume' : 'stop', state: state.emergency.global }, u.id); audit(u, b.action === 'resume' ? '恢复运行' : '全局紧急停止', 'global', '已复核待下发', before, state.emergency.global); return ok({ commandId, state: state.emergency.global, dispatchState: dispatch.state, reviewerId: reviewer.id }, requestId); }, ['risk']))) {}
  else if ((result = write('POST', '/admin/emergency/accounts/:id/freeze', (p, b, u) => { const a = state.accounts.find((x) => x.id === p.id); if (!a) throw error(42204, '资金账户不存在'); const reviewer = requireReviewer(u, b); const before = a.status; a.status = 'frozen'; a.lifecycleStatus = 'frozen'; a.updatedAt = now(); state.emergency.accounts.set(a.id, 'FROZEN'); addApprovalRecord({ targetType: 'fund_account', targetId: a.id, action: 'FREEZE', state: 'APPROVED', actor: u, reviewer, reason: b.reason || null }); enqueueOutbox('ACCOUNT_FROZEN', 'fund_account', a.id, { state: 'frozen' }, u.id); audit(u, '冻结账户', a.id, '已复核', before, 'frozen'); return ok({ accountId: a.id, state: 'FROZEN', reviewerId: reviewer.id }, requestId); }, ['risk']))) {}
  else if ((result = write('POST', '/admin/emergency/accounts/:id/thaw', (p, b, u) => { const a = state.accounts.find((x) => x.id === p.id); if (!a) throw error(42204, '资金账户不存在'); const reviewer = requireReviewer(u, b); const before = a.status; a.status = 'ok'; a.lifecycleStatus = 'active'; a.updatedAt = now(); state.emergency.accounts.delete(a.id); addApprovalRecord({ targetType: 'fund_account', targetId: a.id, action: 'THAW', state: 'APPROVED', actor: u, reviewer, reason: b.reason || null }); enqueueOutbox('ACCOUNT_THAWED', 'fund_account', a.id, { state: 'active' }, u.id); audit(u, '解冻账户', a.id, '已复核', before, 'ok'); return ok({ accountId: a.id, state: 'RUNNING', reviewerId: reviewer.id }, requestId); }, ['risk']))) {}
  else if ((result = write('POST', '/admin/alerts/:id/claim', (p, _, u) => { const a = state.alerts.find((x) => x.id === p.id); if (!a) throw error(42204, '告警不存在'); a.state = 'CLAIMED'; a.assignee = u.id; audit(u, '认领告警', a.id, '已生效'); return ok(a, requestId); }))) {}
  else if ((result = write('POST', '/admin/accounts/:id/actions', (p, b, u) => { const a = state.accounts.find((x) => x.id === p.id); if (!a) throw error(42204, '资金账户不存在'); const reviewer = b.action === 'disable' ? requireReviewer(u, b) : null; const before = a.status; if (b.action === 'reconnect') { a.status = 'ok'; a.lifecycleStatus = 'active'; a.connectionState = 'CONNECTED'; a.reconnects += 1; } else if (b.action === 'disable') { a.status = 'disabled'; a.lifecycleStatus = 'disabled'; a.connectionState = 'DISABLED'; } else if (b.action === 'enable') { a.status = 'ok'; a.lifecycleStatus = 'active'; } else throw error(42201, '不支持的账户操作'); a.updatedAt = now(); const commandId = randomUUID(); if (reviewer) addApprovalRecord({ targetType: 'fund_account', targetId: a.id, action: 'DISABLE', state: 'APPROVED', actor: u, reviewer, reason: b.reason || null }); enqueueOutbox('ACCOUNT_ACTION', 'fund_account', a.id, { commandId, action: b.action, state: a.status }, u.id); audit(u, `账户${b.action}`, a.id, '已受理', before, a.status); return ok({ commandId, account: publicFundAccount(a) }, requestId); }, ['admin']))) {}
  else throw error(40401, '接口不存在', 404);
  if (result && typeof result.then === 'function') result = await result;
  if (mutated) await persistStorage();
  return send(res, 200, result);
}

const server = createServer((req, res) => dispatch(req, res).catch((err) => send(res, err.status || 500, { code: err.code || 50000, message: err.message || '内部错误', data: null, requestId: req.headers['x-request-id'] || randomUUID() })));
if (IS_MAIN) {
  if (RUNTIME_CONFIG.serveFrontend && !fs.existsSync(FRONTEND_INDEX)) {
    throw new Error(`admin-web dist 目录不存在或不可读: ${FRONTEND_DIST}`);
  }
  if (roleHasWorker(ADMIN_BACKEND_ROLE)) controlPlaneWorker.start();
  if (roleHasWorker(ADMIN_BACKEND_ROLE)) outboxWorker.start();
  if (ADMIN_BACKEND_ROLE !== 'worker') server.listen(PORT, HOST, () => console.log(`admin-backend (${ADMIN_BACKEND_ROLE}) listening on http://${HOST}:${PORT}`));
}
export { server, state, users, hash, controlPlaneWorker, outboxWorker, ADMIN_BACKEND_ROLE, askOpsAgent, relayOpsAgentStream, dispatch };
