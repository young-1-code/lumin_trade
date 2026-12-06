import test from 'node:test';
import assert from 'node:assert/strict';
process.env.ADMIN_SERVE_FRONTEND = 'true';
process.env.ADMIN_FRONTEND_DIST_DIR = 'modules/portal/backend/admin-backend/test/fixtures/admin-dist';
const { server } = await import('../src/server.mjs');

let base; let httpAvailable = true;
test.before(async () => { try { await new Promise((resolve, reject) => { server.once('error', reject); server.listen(0, '127.0.0.1', resolve); }); const { port } = server.address(); base = `http://127.0.0.1:${port}`; } catch { httpAvailable = false; } });
test.after(() => server.close());
async function request(path, init = {}) { const r = await fetch(base + path, { ...init, headers: { 'content-type': 'application/json', ...(init.headers || {}) } }); return { status: r.status, body: await r.json() }; }
async function requestText(path, init = {}) { const r = await fetch(base + path, { ...init, headers: { ...(init.headers || {}) } }); return { status: r.status, headers: r.headers, text: await r.text() }; }
async function login(username = 'admin', password = 'admin123') { const r = await request('/admin/auth/login', { method: 'POST', body: JSON.stringify({ username, password, totp: '000000' }) }); assert.equal(r.body.code, 0); return r.body.data.accessToken; }

test('single-port mode serves admin-web and preserves API 404 responses', async (t) => {
  if (!httpAvailable) return t.skip('sandbox does not permit local TCP listeners');
  const root = await requestText('/');
  assert.equal(root.status, 200);
  assert.match(root.headers.get('content-type') || '', /text\/html/);
  assert.match(root.text, /<div id="root"><\/div>/);

  const routed = await requestText('/management');
  assert.equal(routed.status, 200);
  assert.match(routed.text, /<div id="root"><\/div>/);

  const assetPath = root.text.match(/href="([^"]+\.css)"/)?.[1];
  assert.ok(assetPath);
  const asset = await requestText(assetPath);
  assert.equal(asset.status, 200);
  assert.match(asset.headers.get('content-type') || '', /text\/css/);

  const missingAsset = await request('/assets/missing.css');
  assert.equal(missingAsset.status, 404);
  assert.equal(missingAsset.body.code, 40401);

  const token = await login();
  const missingApi = await request('/admin/does-not-exist', { headers: { authorization: `Bearer ${token}` } });
  assert.equal(missingApi.status, 404);
  assert.equal(missingApi.body.code, 40401);
});

test('metrics exposes storage and outbox readiness without authentication', async (t) => {
  if (!httpAvailable) return t.skip('sandbox does not permit local TCP listeners');
  const metrics = await requestText('/metrics');
  assert.equal(metrics.status, 200);
  assert.match(metrics.headers.get('content-type') || '', /text\/plain/);
  assert.match(metrics.text, /lumin_admin_ready\{role="all"\}/);
  assert.match(metrics.text, /lumin_admin_storage_ready/);
  assert.match(metrics.text, /lumin_admin_outbox_pending 0/);
});

test('login and role-protected overview', async (t) => { if (!httpAvailable) return t.skip('sandbox does not permit local TCP listeners'); const token = await login(); const r = await request('/admin/monitor/overview', { headers: { authorization: `Bearer ${token}` } }); assert.equal(r.status, 200); assert.equal(r.body.code, 0); assert.equal(r.body.data.metrics.engines.running, 8); });
test('risk endpoint rejects administrator', async (t) => { if (!httpAvailable) return t.skip('sandbox does not permit local TCP listeners'); const token = await login(); const r = await request('/admin/risk/thresholds', { headers: { authorization: `Bearer ${token}` } }); assert.equal(r.status, 403); assert.equal(r.body.code, 40301); });
test('mutation routes require scoped idempotency keys', async (t) => { if (!httpAvailable) return t.skip('sandbox does not permit local TCP listeners'); const token = await login(); const r = await request('/admin/products', { method: 'POST', headers: { authorization: `Bearer ${token}` }, body: JSON.stringify({ name: 'missing-key' }) }); assert.equal(r.status, 422); assert.equal(r.body.code, 42203); });
test('global stop requires another role reviewer', async (t) => { if (!httpAvailable) return t.skip('sandbox does not permit local TCP listeners'); const token = await login('risk', 'risk123'); const r = await request('/admin/emergency/global-stop', { method: 'POST', headers: { authorization: `Bearer ${token}`, 'idempotency-key': 'stop-1' }, body: JSON.stringify({ action: 'stop', reviewerId: 'admin', reviewerPassword: 'admin123' }) }); assert.equal(r.body.code, 0); assert.equal(r.body.data.state, 'STOPPED'); });

test('audit export keeps its filter and rejects unknown export ids', async (t) => {
  if (!httpAvailable) return t.skip('sandbox does not permit local TCP listeners');
  const token = await login('risk', 'risk123');
  const created = await request('/admin/audit-logs/export', {
    method: 'POST',
    headers: { authorization: `Bearer ${token}`, 'idempotency-key': 'audit-export-risk-1' },
    body: JSON.stringify({ actor: 'risk' }),
  });
  assert.equal(created.status, 200);
  assert.equal(created.body.code, 0);
  assert.equal(created.body.data.state, 'READY');
  const exported = await request(created.body.data.downloadUrl, { headers: { authorization: `Bearer ${token}` } });
  assert.equal(exported.status, 200);
  assert.equal(exported.body.code, 0);
  assert.equal(exported.body.data.exportId, created.body.data.exportId);
  assert.ok(exported.body.data.rows.length > 0);
  assert.equal(exported.body.data.rows.every((row) => row.actor === 'risk'), true);
  const missing = await request('/admin/audit-logs/exports/does-not-exist', { headers: { authorization: `Bearer ${token}` } });
  assert.equal(missing.status, 422);
  assert.equal(missing.body.code, 42204);
});

test('ops agent projection is visible through admin APIs and remains service-authenticated', async (t) => {
  if (!httpAvailable) return t.skip('sandbox does not permit local TCP listeners');
  const internal = { 'x-ops-agent-token': 'ops-agent-local-dev' };
  const incident = { incident_id: 'inc-test-1', version: 1, status: 'OPEN', severity: 'P2', service: 'query_gateway', summary: '副本延迟', occurred_at: new Date().toISOString() };
  const pushed = await request('/internal/ops/incidents:upsert', { method: 'POST', headers: internal, body: JSON.stringify({ incidents: [incident] }) });
  assert.equal(pushed.body.code, 0);
  const event = await request('/internal/ops/events:batch', { method: 'POST', headers: internal, body: JSON.stringify({ events: [{ event_id: 'evt-test-1', incident_id: incident.incident_id, check_id: 'query.lag', severity: 'P2', facts: { lag: 12 } }] }) });
  assert.equal(event.body.data.accepted, 1);
  const token = await login();
  const listed = await request('/admin/incidents', { headers: { authorization: `Bearer ${token}` } });
  assert.equal(listed.body.code, 0);
  assert.equal(listed.body.data.items.some((item) => item.incidentId === incident.incident_id), true);
  const denied = await request('/internal/ops/incidents', { headers: { 'x-ops-agent-token': 'wrong' } });
  assert.equal(denied.status, 401);
  const ack = await request(`/admin/incidents/${incident.incident_id}/ack`, { method: 'POST', headers: { authorization: `Bearer ${token}`, 'idempotency-key': 'incident-ack-test-1' }, body: '{}' });
  assert.equal(ack.body.code, 0);
  assert.equal(ack.body.data.state, 'ACKED');
});
