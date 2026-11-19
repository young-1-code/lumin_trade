import test from 'node:test';
import assert from 'node:assert/strict';
import { dispatch, state, users } from '../src/server.mjs';

const adminToken = `management-test-admin-${Date.now()}`;
const riskToken = `management-test-risk-${Date.now()}`;
state.sessions.set(adminToken, { userId: 'admin', role: 'admin', createdAt: Date.now(), lastSeen: Date.now() });
state.sessions.set(riskToken, { userId: 'risk', role: 'risk', createdAt: Date.now(), lastSeen: Date.now() });

async function call(method, path, body = {}, token = adminToken, idempotencyKey = `${method}-${path}-${Date.now()}-${Math.random()}`) {
  const request = {
    method,
    url: path,
    headers: { authorization: `Bearer ${token}`, ...(method === 'POST' || method === 'PUT' || method === 'PATCH' || method === 'DELETE' ? { 'idempotency-key': idempotencyKey } : {}) },
    socket: { remoteAddress: '127.0.0.1' },
    async *[Symbol.asyncIterator]() { if (method !== 'GET') yield JSON.stringify(body); },
  };
  const response = { status: 0, body: '', writeHead(status) { this.status = status; }, end(value) { this.body = value; } };
  try {
    await dispatch(request, response);
  } catch (error) {
    response.status = error.status || 500;
    response.body = JSON.stringify({ code: error.code || 50000, message: error.message, data: null });
  }
  return { status: response.status, body: JSON.parse(response.body) };
}

test('account opening, binding and approval state are persisted in management state', async () => {
  const suffix = Date.now();
  const openingId = `OPEN-TEST-${suffix}`;
  const strategyId = `STRAT-TEST-${suffix}`;
  const opening = await call('POST', '/admin/account-opening-requests', { id: openingId, accountType: 'fund', name: '测试开户', productId: 'P001', accountNo: '123456789' });
  assert.equal(opening.body.code, 0);
  assert.equal(opening.body.data.state, 'PENDING_REVIEW');
  assert.equal('accountNo' in opening.body.data, false);

  const reviewed = await call('POST', `/admin/account-opening-requests/${openingId}/review`, { action: 'approve', reviewerId: 'risk', reviewerPassword: 'risk123' });
  assert.equal(reviewed.body.data.state, 'APPROVED');
  const provisioned = await call('POST', `/admin/account-opening-requests/${openingId}/provision`, { connected: true });
  assert.equal(provisioned.body.data.state, 'CONNECTED');
  assert.equal(provisioned.body.data.accountId, `FUND-${openingId}`);
  assert.equal(state.accounts.some((item) => item.id === `FUND-${openingId}`), true);

  const strategy = await call('POST', '/admin/strategies', { id: strategyId, name: '测试策略', productIds: ['P001'] });
  assert.equal(strategy.body.data.id, strategyId);
  const binding = await call('POST', '/admin/account-bindings', { accountType: 'fund', accountId: 'A1001', productId: 'P001', strategyId });
  assert.equal(binding.body.data.status, 'active');
  const approvals = await call('GET', `/admin/approval-records?targetId=${encodeURIComponent(openingId)}`);
  assert.equal(approvals.body.data.items.some((item) => item.action === 'APPROVE'), true);
  assert.equal(state.outbox.some((event) => event.aggregateId === openingId), true);
});

test('configuration versions require review before publish', async () => {
  const id = `CFG-TEST-${Date.now()}`;
  const created = await call('POST', '/admin/config/versions', { id, configType: 'account', payload: { connectionConfigId: 'CONN-LDP-001' }, state: 'PENDING_REVIEW' });
  assert.equal(created.body.data.state, 'PENDING_REVIEW');
  const denied = await call('POST', `/admin/config/versions/${id}/publish`);
  assert.equal(denied.status, 409);
  assert.equal(denied.body.code, 40902);
  const reviewed = await call('POST', `/admin/config/versions/${id}/review`, { action: 'approve', reviewerId: 'risk', reviewerPassword: 'risk123' });
  assert.equal(reviewed.body.data.state, 'APPROVED');
  const published = await call('POST', `/admin/config/versions/${id}/publish`);
  assert.equal(published.body.data.configVersion.state, 'PUBLISHED');
  assert.equal(published.body.data.dispatch.state, 'PENDING');
});

test('account freeze and thaw retain approval records', async () => {
  const frozen = await call('POST', '/admin/emergency/accounts/A1001/freeze', { reviewerId: 'admin', reviewerPassword: 'admin123' }, riskToken);
  assert.equal(frozen.body.data.state, 'FROZEN');
  const thawed = await call('POST', '/admin/emergency/accounts/A1001/thaw', { reviewerId: 'admin', reviewerPassword: 'admin123' }, riskToken);
  assert.equal(thawed.body.data.state, 'RUNNING');
  const records = await call('GET', '/admin/approval-records?targetId=A1001');
  assert.equal(records.body.data.items.filter((item) => ['FREEZE', 'THAW'].includes(item.action)).length >= 2, true);
});

test('connection configuration is referenced and published only after review', async () => {
  const id = `CONN-TEST-${Date.now()}`;
  const created = await call('POST', '/admin/connection-configs', { id, name: '测试连接', templateId: 'TPL-LDP', secretRef: 'secret://test', publicConfig: { front: 'tcp://127.0.0.1' } });
  assert.equal(created.body.data.state, 'DRAFT');
  assert.equal(created.body.data.secretRef, '***');
  const denied = await call('POST', `/admin/connection-configs/${id}/publish`);
  assert.equal(denied.body.code, 40902);
  const reviewed = await call('POST', `/admin/connection-configs/${id}/review`, { action: 'approve', reviewerId: 'risk', reviewerPassword: 'risk123' });
  assert.equal(reviewed.body.data.state, 'APPROVED');
  const published = await call('POST', `/admin/connection-configs/${id}/publish`);
  assert.equal(published.body.data.config.state, 'PUBLISHED');
});

test('root must change the initial password before using management APIs', async () => {
  const login = await call('POST', '/admin/auth/login', { username: 'root', password: '123456', totp: '000000' }, 'anonymous');
  assert.equal(login.body.code, 0);
  assert.equal(login.body.data.mustChangePassword, true);
  const token = login.body.data.accessToken;
  const blocked = await call('GET', '/admin/management-accounts', {}, token);
  assert.equal(blocked.status, 428);
  assert.equal(blocked.body.code, 42801);
  const changed = await call('POST', '/admin/auth/change-password', { oldPassword: '123456', newPassword: 'root-password-123' }, token);
  assert.equal(changed.body.code, 0);
  assert.equal(changed.body.data.mustChangePassword, false);
  const listed = await call('GET', '/admin/management-accounts', {}, token);
  assert.equal(listed.body.code, 0);
  assert.equal(listed.body.data.items?.some((item) => item.id === 'root') || listed.body.data.some((item) => item.id === 'root'), true);
});

test('mutation idempotency replays async results and is scoped by route', async () => {
  const suffix = Date.now();
  const productId = `IDEMP-PRODUCT-${suffix}`;
  const strategyId = `IDEMP-STRATEGY-${suffix}`;
  const accountLogin = `idem-user-${suffix}`;
  const key = `shared-idempotency-${suffix}`;

  const firstProduct = await call('POST', '/admin/products', { id: productId, name: '幂等产品' }, adminToken, key);
  const replayedProduct = await call('POST', '/admin/products', { id: `${productId}-ignored`, name: '重复产品' }, adminToken, key);
  assert.equal(firstProduct.body.code, 0);
  assert.deepEqual(replayedProduct.body, firstProduct.body);
  assert.equal(state.products.filter((item) => item.id === productId).length, 1);
  assert.equal(state.products.some((item) => item.id === `${productId}-ignored`), false);

  // The same key is independent on another route.
  const strategy = await call('POST', '/admin/strategies', { id: strategyId, name: '同键策略', productIds: [productId] }, adminToken, key);
  assert.equal(strategy.body.code, 0);
  assert.equal(strategy.body.data.id, strategyId);

  // management-account creation is async when a durable repository is present;
  // the in-memory path still exercises the global Promise-aware wrapper.
  const firstAccount = await call('POST', '/admin/management-accounts', { login: accountLogin, initialPassword: 'secret123' }, adminToken, `async-${suffix}`);
  const replayedAccount = await call('POST', '/admin/management-accounts', { login: `${accountLogin}-ignored`, initialPassword: 'secret123' }, adminToken, `async-${suffix}`);
  assert.equal(firstAccount.body.code, 0);
  assert.deepEqual(replayedAccount.body, firstAccount.body);
  assert.equal(users.has(accountLogin), true);
});
