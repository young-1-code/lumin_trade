#!/usr/bin/env node
/**
 * Exercise the real trade-backend T0 REST + private WebSocket path.
 * run_process_smoke.sh starts the C++ processes; this helper drives only the
 * public BFF and fails unless the strategy emits a signal, exposure and fill.
 */
import { createRequire } from 'node:module';
import { resolve } from 'node:path';

const root = resolve(new URL('..', import.meta.url).pathname);
const bffDir = process.env.LUMIN_MVP_BFF_DIR ?? resolve(root, 'modules/portal/backend/trade-backend');
const require = createRequire(resolve(bffDir, 'package.json'));
const { WebSocket } = require('ws');
const port = Number(process.env.LUMIN_MVP_BFF_PORT ?? 19993);
const base = process.env.LUMIN_MVP_BFF_URL ?? `http://127.0.0.1:${port}`;
const credentials = { username: 'trader01', password: 'lumin-trade', totp: '123456' };

async function request(path, options = {}) {
  const response = await fetch(`${base}${path}`, {
    ...options,
    headers: {
      ...(options.body === undefined ? {} : { 'content-type': 'application/json' }),
      ...(options.headers ?? {}),
    },
  });
  const body = await response.json();
  if (!response.ok || body.code !== 0) {
    throw new Error(`${options.method ?? 'GET'} ${path} failed: ${response.status} ${JSON.stringify(body)}`);
  }
  return body.data;
}

function waitForSocket(socket, predicate, timeoutMs = 20_000) {
  return new Promise((resolvePromise, reject) => {
    const timer = setTimeout(() => reject(new Error('timed out waiting for T0 WS event')), timeoutMs);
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

const login = await request('/api/v1/auth/login', { method: 'POST', body: JSON.stringify(credentials) });
const headers = { authorization: `Bearer ${login.token}` };
const wsToken = (await request('/api/v1/auth/ws-token', { method: 'POST', headers })).wsToken;
const idempotency = `bff-t0-smoke-${Date.now()}`;
const instance = await request('/api/v1/t0-instances', {
  method: 'POST',
  headers: { ...headers, 'idempotency-key': idempotency },
  body: JSON.stringify({
    acctId: 'A1001',
    code: '600519',
    baseQty: 1000,
    buySignalPpm: 600000,
    sellSignalPpm: 600000,
    params: {
      qtyPerLevel: 100,
      maxDeviationQty: 1000,
      bandStepPpm: 10000,
      bandLevels: 3,
      confidenceLowPpm: 600000,
      confidenceHighPpm: 750000,
      signalStaleSeconds: 180,
      startTime: '09:30',
      endTime: '14:50',
      forcedCloseAt: '14:55',
      signalSource: 'builtin',
    },
  }),
});
if (!/^T0-\d+$/.test(instance.instanceId)) throw new Error(`unexpected T0 id: ${instance.instanceId}`);

const socket = new WebSocket(`${base.replace(/^http/, 'ws')}/ws?token=${encodeURIComponent(wsToken)}`);
await new Promise((resolvePromise, reject) => {
  socket.once('open', resolvePromise);
  socket.once('error', reject);
});
const topic = `t0:${instance.instanceId}`;
const subscribed = waitForSocket(socket, (message) => message.op === 'subscribed' && message.topic === topic);
socket.send(JSON.stringify({ op: 'subscribe', topic }));
await subscribed;

await request(`/api/v1/t0-instances/${instance.instanceId}/actions`, {
  method: 'POST',
  headers: { ...headers, 'idempotency-key': `${idempotency}-start` },
  body: JSON.stringify({ action: 'start' }),
});

let sawSignal = false;
let sawExposure = false;
let sawFill = false;
let running = false;
const deadline = Date.now() + 20_000;
while (Date.now() < deadline && !(sawSignal && sawExposure && sawFill && running)) {
  const message = await waitForSocket(socket, (item) => item.topic === topic && item.type === 't0.updated',
    Math.max(100, deadline - Date.now()));
  const data = message.data ?? {};
  running ||= data.status === 'RUNNING';
  sawSignal ||= Number(data.signalCount ?? 0) > 0;
  sawExposure ||= Number(data.netExposure ?? 0) !== 0;
  sawFill ||= Number(data.buyQty ?? 0) > 0 || Number(data.sellQty ?? 0) > 0;
}

const detail = await request(`/api/v1/t0-instances/${instance.instanceId}`, { headers });
socket.close();
const filledChildren = detail.children.filter((child) => Number(child.filledQty ?? 0) > 0);
if (!(running && sawSignal && sawExposure && sawFill && filledChildren.length > 0)) {
  throw new Error(`T0 chain incomplete: ${JSON.stringify({
    instanceId: instance.instanceId, running, sawSignal, sawExposure, sawFill, detail,
  })}`);
}
console.log(JSON.stringify({
  instanceId: instance.instanceId,
  status: detail.instance.status,
  signalCount: detail.instance.signalCount,
  netExposure: detail.instance.netExposure,
  buyQty: detail.instance.buyQty,
  sellQty: detail.instance.sellQty,
  childCount: detail.children.length,
  filledChildren: filledChildren.length,
  ws: { topic, sawSignal, sawExposure, sawFill },
}));
