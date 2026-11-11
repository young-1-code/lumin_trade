import test from 'node:test';
import assert from 'node:assert/strict';
import { server } from '../src/server.mjs';

let base; let httpAvailable = true;
test.before(async () => { try { await new Promise((resolve, reject) => { server.once('error', reject); server.listen(0, '127.0.0.1', resolve); }); const { port } = server.address(); base = `http://127.0.0.1:${port}`; } catch { httpAvailable = false; } });
test.after(() => server.close());
async function request(path, init = {}) { const r = await fetch(base + path, { ...init, headers: { 'content-type': 'application/json', ...(init.headers || {}) } }); return { status: r.status, body: await r.json() }; }
async function login(username = 'wangmin', password = 'admin-password-2026') { const r = await request('/admin/auth/login', { method: 'POST', body: JSON.stringify({ username, password, totp: '000000' }) }); assert.equal(r.body.code, 0); return r.body.data.accessToken; }

test('login and role-protected overview', async (t) => { if (!httpAvailable) return t.skip('sandbox does not permit local TCP listeners'); const token = await login(); const r = await request('/admin/monitor/overview', { headers: { authorization: `Bearer ${token}` } }); assert.equal(r.status, 200); assert.equal(r.body.code, 0); assert.equal(r.body.data.metrics.engines.running, 8); });
test('risk endpoint rejects administrator', async (t) => { if (!httpAvailable) return t.skip('sandbox does not permit local TCP listeners'); const token = await login(); const r = await request('/admin/risk/thresholds', { headers: { authorization: `Bearer ${token}` } }); assert.equal(r.status, 403); assert.equal(r.body.code, 40301); });
test('global stop requires another role reviewer', async (t) => { if (!httpAvailable) return t.skip('sandbox does not permit local TCP listeners'); const token = await login('zhangwei', 'risk-password-2026'); const r = await request('/admin/emergency/global-stop', { method: 'POST', headers: { authorization: `Bearer ${token}`, 'idempotency-key': 'stop-1' }, body: JSON.stringify({ action: 'stop', reviewerId: 'wangmin', reviewerPassword: 'admin-password-2026' }) }); assert.equal(r.body.code, 0); assert.equal(r.body.data.state, 'STOPPED'); });
