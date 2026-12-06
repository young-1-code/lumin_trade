import { afterEach, beforeEach, describe, expect, test } from 'vitest';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import type { FastifyInstance } from 'fastify';
import { WebSocket } from 'ws';
import { buildApp } from '../src/main.js';
import { AuthService } from '../src/auth/authService.js';
import type { TradeManagerClient } from '../src/gateway/tradeManagerGrpc.js';

const LOGIN = { username: 'trader01', password: 'lumin-trade', totp: '123456' };

interface Envelope<T = unknown> {
  code: number;
  message: string;
  data: T;
}

async function login(app: FastifyInstance): Promise<string> {
  const response = await app.inject({
    method: 'POST',
    url: '/api/v1/auth/login',
    payload: LOGIN,
  });
  const body = response.json() as Envelope<{ token: string }>;
  return body.data.token;
}

function auth(token: string): { authorization: string } {
  return { authorization: `Bearer ${token}` };
}

describe('trade-backend REST', () => {
  let app: FastifyInstance;

  beforeEach(async () => {
    app = await buildApp({ liveQuotes: false });
    await app.ready();
  });

  afterEach(async () => {
    await app.close();
  });

  test('rejects login without a six-digit totp and accepts the demo user', async () => {
    const bad = await app.inject({
      method: 'POST',
      url: '/api/v1/auth/login',
      payload: { ...LOGIN, totp: 'abc' },
    });
    expect(bad.statusCode).toBe(400);
    expect((bad.json() as Envelope).code).toBe(10001);

    const wrong = await app.inject({
      method: 'POST',
      url: '/api/v1/auth/login',
      payload: { ...LOGIN, password: 'nope' },
    });
    expect(wrong.statusCode).toBe(401);

    const ok = await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN });
    expect(ok.statusCode).toBe(200);
    const body = ok.json() as Envelope<{ token: string; wsToken: string; accounts: unknown[] }>;
    expect(body.code).toBe(0);
    expect(body.data.token).toMatch(/^[0-9a-f]+$/);
    expect(body.data.accounts.length).toBeGreaterThan(0);
  });

  test('boot requires a session and returns accounts, codes and today orders', async () => {
    const anonymous = await app.inject({ method: 'GET', url: '/api/v1/boot' });
    expect(anonymous.statusCode).toBe(401);

    const token = await login(app);
    const response = await app.inject({ method: 'GET', url: '/api/v1/boot', headers: auth(token) });
    const body = response.json() as Envelope<{ accounts: unknown[]; codes: unknown[]; orders: unknown[] }>;
    expect(body.code).toBe(0);
    expect(body.data.accounts.length).toBe(3);
    expect(body.data.codes.length).toBeGreaterThan(0);
    expect(body.data.orders.length).toBeGreaterThan(0);
  });

  test('rejects T0 writes when trade-manager is configured without a T0 command RPC', async () => {
    const manager = {} as TradeManagerClient;
    const managerApp = await buildApp({ liveQuotes: false, tradeManager: manager });
    await managerApp.ready();
    const token = await login(managerApp);
    const response = await managerApp.inject({
      method: 'POST',
      url: '/api/v1/t0-instances',
      headers: { ...auth(token), 'idempotency-key': 't0-manager-not-supported' },
      payload: {
        acctId: 'A1001', code: '600519', bizType: 'spot',
        gridType: 'flat', totalQty: 100, priceLower: '16000000', priceUpper: '17000000',
      },
    });
    expect(response.statusCode).toBe(503);
    expect((response.json() as Envelope).code).toBe(50303);
    await managerApp.close();
  });

  test('routes T0 creation and actions through trade-manager and keeps lifecycle pending', async () => {
    const calls: Array<{ kind: string; action?: string; instanceId?: string; input?: { params?: Record<string, unknown> } }> = [];
    const manager = {
      createT0: async (input: { params?: Record<string, unknown> }) => {
        calls.push({ kind: 'create', input });
        return { instanceId: 'T0-9001' };
      },
      t0Action: async (instanceId: string, action: string) => {
        calls.push({ kind: 'action', action, instanceId });
      },
    } as unknown as TradeManagerClient;
    const managerApp = await buildApp({ liveQuotes: false, tradeManager: manager });
    await managerApp.ready();
    const token = await login(managerApp);
    const created = await managerApp.inject({
      method: 'POST',
      url: '/api/v1/t0-instances',
      headers: { ...auth(token), 'idempotency-key': 't0-rpc-create' },
      payload: { acctId: 'A1001', code: '600519', baseQty: 500, buySignalPpm: 1000, sellSignalPpm: 1000 },
    });
    expect(created.statusCode).toBe(200);
    const createdData = (created.json() as Envelope<{ instanceId: string; status: string; controlPending?: boolean }>).data;
    expect(createdData.instanceId).toBe('T0-9001');
    expect(createdData.status).toBe('LOADED');
    expect(createdData.controlPending).toBe(true);

    const started = await managerApp.inject({
      method: 'POST',
      url: '/api/v1/t0-instances/T0-9001/actions',
      headers: { ...auth(token), 'idempotency-key': 't0-rpc-start' },
      payload: { action: 'start' },
    });
    expect(started.statusCode).toBe(200);
    const startedData = (started.json() as Envelope<{ status: string; controlPending?: boolean }>).data;
    expect(startedData.status).toBe('LOADED');
    expect(startedData.controlPending).toBe(true);
    const now = new Date();
    const today = `${now.getFullYear()}-${String(now.getMonth() + 1).padStart(2, '0')}-${String(now.getDate()).padStart(2, '0')}`;
    expect(calls).toEqual([
      { kind: 'create', input: { acctId: 'A1001', code: '600519', baseQty: 500, buySignalPpm: 1000, sellSignalPpm: 1000, params: {
        effectiveStartDate: today, effectiveEndDate: today, startTime: '09:30', endTime: '14:50',
        qtyPerLevel: 100, maxDeviationQty: 1_000, bandStepPpm: 10_000, bandLevels: 3,
        confidenceLowPpm: 600_000, confidenceHighPpm: 750_000, anchorPrice: '16880000',
      } } },
      { kind: 'action', action: 'start', instanceId: 'T0-9001' },
    ]);
    await managerApp.close();
  });

  test('filters private data and write operations by the session account scope', async () => {
    const scopedApp = await buildApp({
      liveQuotes: false,
      auth: new AuthService([{
        userId: 'U-MARGIN-ONLY',
        username: 'margin-only',
        password: 'secret',
        accounts: [{ acctId: 'A1002', name: '两融信用账户', type: 'margin', bizType: 'margin' }],
      }]),
    });
    await scopedApp.ready();
    const token = await (async () => {
      const response = await scopedApp.inject({
        method: 'POST',
        url: '/api/v1/auth/login',
        payload: { username: 'margin-only', password: 'secret', totp: '123456' },
      });
      return (response.json() as Envelope<{ token: string }>).data.token;
    })();

    const boot = await scopedApp.inject({ method: 'GET', url: '/api/v1/boot', headers: auth(token) });
    expect((boot.json() as Envelope<{ accounts: { acctId: string }[]; orders: { acctId: string }[] }>).data.accounts)
      .toEqual([{ acctId: 'A1002', name: '两融信用账户', type: 'margin', bizType: 'margin' }]);
    expect((boot.json() as Envelope<{ orders: { acctId: string }[] }>).data.orders.every((item) => item.acctId === 'A1002')).toBe(true);

    for (const request of [
      { method: 'GET' as const, url: '/api/v1/orders?acctId=A1001' },
      { method: 'GET' as const, url: '/api/v1/fills?acctId=A1001' },
      { method: 'GET' as const, url: '/api/v1/positions?acct=A1001' },
      { method: 'GET' as const, url: '/api/v1/parent-orders/P-2001' },
      { method: 'GET' as const, url: '/api/v1/t0-instances/T0-3001' },
    ]) {
      const response = await scopedApp.inject({ ...request, headers: auth(token) });
      expect(response.statusCode).toBe(403);
      expect((response.json() as Envelope).code).toBe(40004);
    }

    const fills = await scopedApp.inject({ method: 'GET', url: '/api/v1/fills?date=today', headers: auth(token) });
    expect((fills.json() as Envelope<{ acctId: string }[]>).data.every((item) => item.acctId === 'A1002')).toBe(true);

    const order = await scopedApp.inject({
      method: 'POST',
      url: '/api/v1/orders',
      headers: { ...auth(token), 'idempotency-key': 'private-scope-1' },
      payload: {
        acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy', orderType: 'limit',
        price: '16880000', quantity: 100,
      },
    });
    expect(order.statusCode).toBe(403);
    expect((order.json() as Envelope).code).toBe(40004);
    await scopedApp.close();
  });

  test('places an order once per idempotency key and rejects an unknown code', async () => {
    const token = await login(app);
    const payload = {
      acctId: 'A1001',
      bizType: 'spot',
      code: '600519',
      side: 'buy',
      orderType: 'limit',
      price: '16880000',
      quantity: 100,
    };
    const headers = { ...auth(token), 'idempotency-key': 'key-1' };

    const first = await app.inject({ method: 'POST', url: '/api/v1/orders', headers, payload });
    const second = await app.inject({ method: 'POST', url: '/api/v1/orders', headers, payload });
    const placed = first.json() as Envelope<{ orderId: string; status: string; price: string }>;
    expect(placed.data.status).toBe('submitted');
    expect(placed.data.price).toBe('16880000');
    expect((second.json() as Envelope<{ orderId: string }>).data.orderId).toBe(placed.data.orderId);

    const list = await app.inject({
      method: 'GET',
      url: '/api/v1/orders?acctId=A1001',
      headers: auth(token),
    });
    const orders = (list.json() as Envelope<{ orderId: string }[]>).data;
    expect(orders.filter((order) => order.orderId === placed.data.orderId)).toHaveLength(1);

    const bad = await app.inject({
      method: 'POST',
      url: '/api/v1/orders',
      headers: auth(token),
      payload: { ...payload, code: '999999' },
    });
    expect((bad.json() as Envelope).code).toBe(10002);
  });

  test('rejects a halted code and reports the counterparty reason', async () => {
    const token = await login(app);
    const response = await app.inject({
      method: 'POST',
      url: '/api/v1/orders',
      headers: auth(token),
      payload: {
        acctId: 'A1001',
        bizType: 'spot',
        code: '600000',
        side: 'buy',
        orderType: 'limit',
        price: '820000',
        quantity: 100,
      },
    });
    const body = response.json() as Envelope<{ status: string; errorCode: number; rejectReason: string }>;
    expect(body.data.status).toBe('rejected');
    expect(body.data.errorCode).toBe(20001);
    expect(body.data.rejectReason).toContain('暂停交易');
  });

  test('cancel-batch drops open orders and leaves filled ones', async () => {
    const token = await login(app);
    const response = await app.inject({
      method: 'POST',
      url: '/api/v1/orders/cancel-batch',
      headers: auth(token),
      payload: { acctId: 'A1001' },
    });
    expect((response.json() as Envelope<{ cancelled: number }>).data.cancelled).toBe(2);

    const list = await app.inject({
      method: 'GET',
      url: '/api/v1/orders?acctId=A1001',
      headers: auth(token),
    });
    const orders = (list.json() as Envelope<{ orderId: string; status: string }[]>).data;
    expect(orders.find((order) => order.orderId === 'ORD-1001')?.status).toBe('filled');
    expect(orders.find((order) => order.orderId === 'ORD-1002')?.status).toBe('cancelled');
    expect(orders.find((order) => order.orderId === 'ORD-1004')?.status).toBe('rejected');
  });

  test('refuses to pause a finished parent order', async () => {
    const token = await login(app);
    const response = await app.inject({
      method: 'POST',
      url: '/api/v1/parent-orders/P-2002/actions',
      headers: auth(token),
      payload: { action: 'pause' },
    });
    expect(response.statusCode).toBe(400);
    expect((response.json() as Envelope).code).toBe(40003);
  });

  test('pauses a running parent and creates a new one as pending', async () => {
    const token = await login(app);
    const paused = await app.inject({
      method: 'POST',
      url: '/api/v1/parent-orders/P-2001/actions',
      headers: auth(token),
      payload: { action: 'pause' },
    });
    expect((paused.json() as Envelope<{ status: string }>).data.status).toBe('PAUSED');

    const created = await app.inject({
      method: 'POST',
      url: '/api/v1/parent-orders',
      headers: auth(token),
      payload: {
        name: '茅台加仓',
        acctId: 'A1001',
        bizType: 'spot',
        code: '600519',
        side: 'buy',
        targetQty: 1000,
        benchmark: 'VWAP',
        startTime: '09:30',
        endTime: '14:30',
        priceLimit: '1700.00',
      },
    });
    const parent = (created.json() as Envelope<{ parentId: string; status: string }>).data;
    expect(parent.status).toBe('PENDING');

    const detail = await app.inject({
      method: 'GET',
      url: `/api/v1/parent-orders/${parent.parentId}`,
      headers: auth(token),
    });
    expect((detail.json() as Envelope<{ children: unknown[] }>).data.children).toHaveLength(0);
  });

  test('starts a loaded T0 instance and rejects a second start', async () => {
    const token = await login(app);
    const created = await app.inject({
      method: 'POST',
      url: '/api/v1/t0-instances',
      headers: auth(token),
      payload: { acctId: 'A1001', code: '600519', baseQty: 500, buySignalPpm: 1000, sellSignalPpm: 1000 },
    });
    const instanceId = (created.json() as Envelope<{ instanceId: string; status: string }>).data.instanceId;
    expect((created.json() as Envelope<{ status: string }>).data.status).toBe('LOADED');

    const started = await app.inject({
      method: 'POST',
      url: `/api/v1/t0-instances/${instanceId}/actions`,
      headers: auth(token),
      payload: { action: 'start' },
    });
    expect((started.json() as Envelope<{ status: string }>).data.status).toBe('RUNNING');

    const again = await app.inject({
      method: 'POST',
      url: `/api/v1/t0-instances/${instanceId}/actions`,
      headers: auth(token),
      payload: { action: 'start' },
    });
    expect((again.json() as Envelope).code).toBe(40003);
  });

  test('positions report fixed-point market value without floats', async () => {
    const token = await login(app);
    const response = await app.inject({
      method: 'GET',
      url: '/api/v1/positions?acct=A1001',
      headers: auth(token),
    });
    const body = response.json() as Envelope<{
      positions: { code: string; marketValue: string }[];
      funds: { totalAsset: string };
      marginDebt: unknown;
    }>;
    const maotai = body.data.positions.find((item) => item.code === '600519');
    expect(maotai?.marketValue).toBe('1688000000');
    expect(body.data.funds.totalAsset).toMatch(/^\d+$/);
    expect(body.data.marginDebt).toBeNull();
  });

  test('a rejected order raises a risk alert', async () => {
    const token = await login(app);
    await app.inject({
      method: 'POST',
      url: '/api/v1/orders',
      headers: auth(token),
      payload: {
        acctId: 'A1001',
        bizType: 'spot',
        code: '600000',
        side: 'buy',
        orderType: 'limit',
        price: '820000',
        quantity: 100,
      },
    });

    const response = await app.inject({
      method: 'GET',
      url: '/api/v1/risk-alerts',
      headers: auth(token),
    });
    const alerts = (response.json() as Envelope<{ rule: string; level: string; read: boolean }[]>).data;
    const raised = alerts.find((item) => item.rule === 'G1-交易状态');
    expect(raised?.level).toBe('D1');
    expect(raised?.read).toBe(false);
  });

  test('fills stay inside the session account and honour the date', async () => {
    const token = await login(app);
    const today = await app.inject({
      method: 'GET',
      url: '/api/v1/fills?date=today',
      headers: auth(token),
    });
    const fills = (today.json() as Envelope<{ fillId: string; acctId: string }[]>).data;
    expect(fills.map((item) => item.fillId).sort()).toEqual(['FILL-1001', 'FILL-1002']);
    expect(fills.every((item) => item.acctId === 'A1001')).toBe(true);

    const yesterday = await app.inject({
      method: 'GET',
      url: '/api/v1/fills?date=2000-01-01',
      headers: auth(token),
    });
    expect((yesterday.json() as Envelope<unknown[]>).data).toHaveLength(0);
  });
});

describe('trade-backend health endpoints', () => {
  test('exposes liveness, readiness and metrics without authentication', async () => {
    const app = await buildApp({ liveQuotes: false });
    await app.ready();
    expect((await app.inject('/healthz')).statusCode).toBe(200);
    expect((await app.inject('/healthz')).json()).toEqual({ status: 'ok' });
    const ready = await app.inject('/readyz');
    expect(ready.statusCode).toBe(200);
    expect(ready.json().status).toBe('ready');
    const metrics = await app.inject('/metrics');
    expect(metrics.statusCode).toBe(200);
    expect(metrics.headers['content-type']).toContain('text/plain');
    expect(metrics.body).toContain('lumin_trade_backend_ready 1');
    await app.close();
  });

  test('reports an unavailable injected K-line dependency in readiness', async () => {
    const app = await buildApp({
      requireRealData: true,
      tradeManager: {} as never,
      tradeQuery: {} as never,
      accountQuery: {} as never,
      operationalQuery: {} as never,
      kline: { history: async () => ({ bars: [] }), watch: () => () => {}, ready: async () => false },
      liveQuotes: false,
    });
    await app.ready();
    const ready = await app.inject('/readyz');
    expect(ready.statusCode).toBe(503);
    expect(ready.json()).toMatchObject({ status: 'not_ready', dependencies: { kline: 'configured' } });
    expect((await app.inject('/metrics')).body).toContain('lumin_trade_backend_ready 0');
    await app.close();
  });
});

describe('trade-backend single-port frontend hosting', () => {
  let app: FastifyInstance;
  let dist: string;

  beforeEach(async () => {
    dist = await mkdtemp(path.join(os.tmpdir(), 'lumin-trade-web-'));
    await writeFile(path.join(dist, 'index.html'), '<!doctype html><html><body><div id="root">spa</div></body></html>');
    await writeFile(path.join(dist, 'app.js'), 'console.log("trade-web");');
    await writeFile(path.join(dist, 'assets.css'), 'body { color: red; }');
    app = await buildApp({ liveQuotes: false, serveFrontend: true, frontendDist: dist });
    await app.ready();
  });

  afterEach(async () => {
    await app.close();
    await rm(dist, { recursive: true, force: true });
  });

  test('serves static files and falls back to index.html for React routes', async () => {
    const root = await app.inject({ method: 'GET', url: '/' });
    expect(root.statusCode).toBe(200);
    expect(root.headers['content-type']).toContain('text/html');
    expect(root.body).toContain('id="root"');

    const route = await app.inject({ method: 'GET', url: '/order' });
    expect(route.statusCode).toBe(200);
    expect(route.body).toContain('id="root"');

    const asset = await app.inject({ method: 'GET', url: '/app.js' });
    expect(asset.statusCode).toBe(200);
    expect(asset.headers['content-type']).toContain('text/javascript');
    expect(asset.body).toContain('trade-web');
  });

  test('keeps API and WebSocket paths out of SPA fallback', async () => {
    const api = await app.inject({ method: 'GET', url: '/api/v1/does-not-exist' });
    expect(api.statusCode).toBe(404);
    expect(api.headers['content-type']).toContain('application/json');
    expect(api.json()).toMatchObject({ code: 40401 });

    const asset = await app.inject({ method: 'GET', url: '/assets/missing.js' });
    expect(asset.statusCode).toBe(404);
    expect(asset.json()).toMatchObject({ code: 40401 });
  });
});

describe('trade-backend websocket', () => {
  let app: FastifyInstance;
  let port: number;

  beforeEach(async () => {
    app = await buildApp({ liveQuotes: false });
    await app.listen({ port: 0, host: '127.0.0.1' });
    port = (app.server.address() as { port: number }).port;
  });

  afterEach(async () => {
    await app.close();
  });

  /**
   * 按到达顺序取下一帧。
   * 服务端在握手完成的回调里同步下发首帧，而 `open` 也在同一个回调里同步触发，
   * 所以帧可能在测试挂上监听之前就到了，必须在发起连接时就把监听挂上并缓冲。
   */
  function messages(socket: WebSocket): () => Promise<Record<string, unknown>> {
    const queue: Record<string, unknown>[] = [];
    const waiting: ((frame: Record<string, unknown>) => void)[] = [];
    socket.on('message', (raw) => {
      const frame = JSON.parse(raw.toString()) as Record<string, unknown>;
      const resolve = waiting.shift();
      if (resolve) {
        resolve(frame);
      } else {
        queue.push(frame);
      }
    });
    return () => {
      const buffered = queue.shift();
      if (buffered) {
        return Promise.resolve(buffered);
      }
      return new Promise((resolve) => waiting.push(resolve));
    };
  }

  function openSocket(wsToken: string): Promise<{ socket: WebSocket; next: () => Promise<Record<string, unknown>> }> {
    const socket = new WebSocket(`ws://127.0.0.1:${port}/ws?token=${wsToken}`);
    const next = messages(socket);
    return new Promise((resolve, reject) => {
      socket.once('open', () => resolve({ socket, next }));
      socket.once('error', reject);
    });
  }

  test('rejects a missing token, then subscribes and replays after reconnect', async () => {
    const loginResponse = await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN });
    const { token } = (loginResponse.json() as Envelope<{ token: string }>).data;

    const refused = new WebSocket(`ws://127.0.0.1:${port}/ws`);
    const refusedNext = messages(refused);
    const refusal = await refusedNext();
    expect(refusal.op).toBe('error');
    refused.close();

    const wsToken = (
      (await app.inject({ method: 'POST', url: '/api/v1/auth/ws-token', headers: auth(token) })).json() as Envelope<{
        wsToken: string;
      }>
    ).data.wsToken;
    const { socket, next } = await openSocket(wsToken);
    expect((await next()).op).toBe('connected');

    socket.send(JSON.stringify({ op: 'subscribe', topic: 'orders:A1001', lastSeq: 0 }));
    expect((await next()).op).toBe('subscribed');
    socket.send(JSON.stringify({ op: 'subscribe', topic: 'risk:A1001', lastSeq: 0 }));
    expect((await next()).op).toBe('subscribed');
    socket.send(JSON.stringify({ op: 'subscribe', topic: 'account:A1001', lastSeq: 0 }));
    expect((await next()).op).toBe('subscribed');

    // 越权订阅别人的账户被拒绝。
    socket.send(JSON.stringify({ op: 'subscribe', topic: 'orders:A9999' }));
    const denied = await next();
    expect(denied.op).toBe('error');
    expect(denied.code).toBe(40004);

    const orderResponse = await app.inject({
      method: 'POST',
      url: '/api/v1/orders',
      headers: auth(token),
      payload: {
        acctId: 'A1001',
        bizType: 'spot',
        code: '600519',
        side: 'buy',
        orderType: 'limit',
        price: '16880000',
        quantity: 200,
      },
    });
    const orderId = (orderResponse.json() as Envelope<{ orderId: string }>).data.orderId;
    const pushed = await next();
    expect(pushed.topic).toBe('orders:A1001');
    expect(pushed.type).toBe('order.accept');
    expect((pushed.data as { orderId: string }).orderId).toBe(orderId);
    const seq = pushed.seq as number;

    socket.send(JSON.stringify({ op: 'ping', t: 42 }));
    expect((await next()).op).toBe('pong');

    // 撤单后资金快照失效，推一帧 account.changed。
    const cancelResponse = await app.inject({
      method: 'DELETE',
      url: `/api/v1/orders/${orderId}`,
      headers: auth(token),
    });
    expect(cancelResponse.statusCode).toBe(200);
    const afterCancel: Record<string, unknown>[] = [];
    while (!afterCancel.some((item) => item.type === 'account.changed')) {
      afterCancel.push(await next());
    }
    expect(afterCancel.some((item) => item.type === 'order.cancel')).toBe(true);

    // 停牌标的被拒时推一帧 risk.blocked，字段对齐前端 toRiskEvent。
    await app.inject({
      method: 'POST',
      url: '/api/v1/orders',
      headers: auth(token),
      payload: {
        acctId: 'A1001',
        bizType: 'spot',
        code: '600000',
        side: 'buy',
        orderType: 'limit',
        price: '820000',
        quantity: 100,
      },
    });
    const riskFrames: Record<string, unknown>[] = [];
    while (!riskFrames.some((item) => item.type === 'risk.blocked')) {
      riskFrames.push(await next());
    }
    const blocked = riskFrames.find((item) => item.type === 'risk.blocked');
    const payload = blocked?.data as { action: string; rule: string; code: number };
    expect(payload.action).toBe('D1');
    expect(payload.rule).toBe('G1-交易状态');
    expect(payload.code).toBe(20001);

    // token 单连接有效，重连必须换新的。
    const refreshed = (
      (await app.inject({ method: 'POST', url: '/api/v1/auth/ws-token', headers: auth(token) })).json() as Envelope<{
        wsToken: string;
      }>
    ).data.wsToken;
    socket.close();
    const { socket: again, next: againNext } = await openSocket(refreshed);
    expect((await againNext()).op).toBe('connected');
    again.send(JSON.stringify({ op: 'resync', topic: 'orders:A1001', lastSeq: seq - 1 }));
    const replayed: Record<string, unknown>[] = [];
    const deadline = Date.now() + 1000;
    while (Date.now() < deadline && !replayed.some((item) => item.topic === 'orders:A1001')) {
      replayed.push(await againNext());
    }
    const frames = replayed.filter((item) => item.topic === 'orders:A1001');
    expect(frames.some((item) => (item.data as { orderId: string }).orderId === orderId)).toBe(true);
    again.close();

    // 越权订阅记入审计。
    const audits = await app.inject({ method: 'GET', url: '/api/v1/audit-logs', headers: auth(token) });
    const logs = (audits.json() as Envelope<{ action: string; target: string }[]>).data;
    expect(logs.some((item) => item.action === 'subscribe.denied' && item.target === 'orders:A9999')).toBe(true);
  });
});
