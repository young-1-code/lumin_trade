#!/usr/bin/env node
/**
 * Exercise the real trade-backend REST + WS parent-order path.
 * The process smoke shell starts all C++ services; this helper only drives the
 * public BFF surface and exits non-zero when the parent never reaches a
 * terminal state or no progress event is observed.
 */
import { createRequire } from 'node:module';
import { setTimeout as sleep } from 'node:timers/promises';
import { resolve } from 'node:path';

const root = resolve(new URL('..', import.meta.url).pathname);
const bffDir = process.env.LUMIN_BFF_DIR ?? resolve(root, 'modules/portal/backend/trade-backend');
const require = createRequire(resolve(bffDir, 'package.json'));
const { WebSocket } = require('ws');

const port = Number(process.env.LUMIN_MVP_BFF_PORT ?? 19991);
const base = process.env.LUMIN_MVP_BFF_URL ?? `http://127.0.0.1:${port}`;
const credentials = { username: 'trader01', password: 'lumin-trade', totp: '123456' };

async function request(path, options = {}) {
  const headers = {
    ...(options.body === undefined ? {} : { 'content-type': 'application/json' }),
    ...(options.headers ?? {}),
  };
  const response = await fetch(`${base}${path}`, {
    ...options,
    headers,
  });
  const body = await response.json();
  if (!response.ok || body.code !== 0) {
    throw new Error(`${options.method ?? 'GET'} ${path} failed: ${response.status} ${JSON.stringify(body)}`);
  }
  return body.data;
}

function timeText(date) {
  return [date.getHours(), date.getMinutes(), date.getSeconds()]
    .map((value) => String(value).padStart(2, '0')).join(':');
}

function waitForSocket(socket, predicate, timeoutMs = 15_000) {
  return new Promise((resolvePromise, reject) => {
    const timer = setTimeout(() => reject(new Error('timed out waiting for parent WS event')), timeoutMs);
    const onMessage = (raw) => {
      let message;
      try { message = JSON.parse(raw.toString()); } catch { return; }
      if (predicate(message)) {
        clearTimeout(timer);
        socket.off('message', onMessage);
        resolvePromise(message);
      }
    };
    socket.on('message', onMessage);
  });
}

const login = await request('/api/v1/auth/login', {
  method: 'POST', body: JSON.stringify(credentials),
});
const headers = { authorization: `Bearer ${login.token}` };
const wsToken = (await request('/api/v1/auth/ws-token', { method: 'POST', headers })).wsToken;

const now = new Date(Date.now() - 5_000);
// Keep the replay smoke inside a single TWAP slice. The default strategy
// interval is 30s; a 5s window makes the one generated child cover the full
// target quantity so the real chain reaches FINISHED before the 15s WS bound.
const end = new Date(Date.now() + 5_000);
const idempotency = `bff-parent-smoke-${Date.now()}`;
const parent = await request('/api/v1/parent-orders', {
  method: 'POST',
  headers: { ...headers, 'idempotency-key': idempotency },
  body: JSON.stringify({
    name: 'BFF 进程冒烟母单', acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy',
    targetQty: 50, benchmark: 'TWAP', startTime: timeText(now), endTime: timeText(end), priceLimit: '1800.00',
  }),
});
if (!/^P-\d+$/.test(parent.parentId)) throw new Error(`unexpected parent id: ${parent.parentId}`);

const socket = new WebSocket(`${base.replace(/^http/, 'ws')}/ws?token=${encodeURIComponent(wsToken)}`);
await new Promise((resolvePromise, reject) => {
  socket.once('open', resolvePromise);
  socket.once('error', reject);
});
const subscribed = waitForSocket(socket, (message) => message.op === 'subscribed' && message.topic === `parent:${parent.parentId}`);
socket.send(JSON.stringify({ op: 'subscribe', topic: `parent:${parent.parentId}` }));
await subscribed;

await request(`/api/v1/parent-orders/${parent.parentId}/actions`, {
  method: 'POST',
  headers: { ...headers, 'idempotency-key': `${idempotency}-start` },
  body: JSON.stringify({ action: 'start' }),
});

let sawProgress = false;
let terminal;
const deadline = Date.now() + 15_000;
while (!terminal && Date.now() < deadline) {
  const remaining = Math.max(100, deadline - Date.now());
  const message = await waitForSocket(socket, (item) => item.topic === `parent:${parent.parentId}`, remaining);
  if (message.type !== 'parent.updated') continue;
  const data = message.data ?? {};
  if (Number(data.progressPpm ?? 0) > 0 || Number(data.filledQty ?? 0) > 0) sawProgress = true;
  if (['FINISHED', 'PAUSED'].includes(data.status)) terminal = data;
}
socket.close();
if (!sawProgress) throw new Error('parent WS stream produced no progress');
if (!terminal) throw new Error('parent WS stream did not reach FINISHED/PAUSED');

console.log(JSON.stringify({ parentId: parent.parentId, status: terminal.status, filledQty: terminal.filledQty }));
