import { afterEach, describe, expect, test } from 'vitest';
import { createServer } from 'node:http';
import { once } from 'node:events';
import type { FastifyInstance } from 'fastify';
import { WebSocket, WebSocketServer } from 'ws';
import { buildApp } from '../src/main.js';
import { KlineClient, type KlineFrame, type KlineSource } from '../src/gateway/klineClient.js';

const LOGIN = { username: 'trader01', password: 'lumin-trade', totp: '123456' };
const row = { symbol: '600519', bucket_start_ns: '1795656600000000000', close_e4: '9007199254740993', version: 1 };
const snapshot = { symbol: '600519', interval: '5m', bars: [row] };

describe('K-line BFF transport', () => {
  let app: FastifyInstance;
  const sockets: WebSocket[] = [];
  afterEach(async () => {
    for (const socket of sockets.splice(0)) socket.terminate();
    if (app) await app.close();
  });

  test('authenticates history, validates input, preserves nanoseconds and returns upstream failures', async () => {
    const calls: URLSearchParams[] = [];
    let fail = false;
    const source: KlineSource = {
      async history(params) { calls.push(params); if (fail) throw new Error('offline'); return snapshot; },
      watch() { return () => {}; },
    };
    app = await buildApp({ liveQuotes: false, kline: source });
    expect((await app.inject('/api/v1/market/bars?symbol=600519')).statusCode).toBe(401);
    const login = (await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN })).json();
    const headers = { authorization: `Bearer ${login.data.token}` };
    const response = await app.inject({ url: '/api/v1/market/bars?symbol=600519&interval=5m&start_ns=1795656600000000001', headers });
    expect(response.statusCode).toBe(200);
    expect(response.json().data.bars[0].close_e4).toBe('9007199254740993');
    expect(calls[0].get('start_ns')).toBe('1795656600000000001');
    expect((await app.inject({ url: '/api/v1/market/bars?symbol=../bad&interval=2m', headers })).statusCode).toBe(400);
    expect((await app.inject({ url: '/api/v1/market/bars?symbol=600519&limit=0', headers })).statusCode).toBe(400);
    expect((await app.inject({ url: '/api/v1/market/bars?symbol=600519&symbol=000001', headers })).statusCode).toBe(400);
    expect((await app.inject({ url: '/api/v1/market/bars?symbol=600519&start_ns=1&end_ns=1', headers })).statusCode).toBe(400);
    fail = true;
    expect((await app.inject({ url: '/api/v1/market/bars?symbol=600519', headers })).statusCode).toBe(503);
  });

  test('shares upstream by symbol/interval and cancels only after last unsubscribe', async () => {
    let opened = 0;
    let closed = 0;
    let emit: ((frame: KlineFrame) => void) | undefined;
    const source: KlineSource = {
      async history() { return snapshot; },
      watch(_topic, receive) { opened++; emit = receive; return () => { closed++; }; },
    };
    app = await buildApp({ liveQuotes: false, kline: source });
    await app.listen({ host: '127.0.0.1', port: 0 });
    const address = app.server.address() as { port: number };
    const connect = async () => {
      const login = (await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN })).json();
      const socket = new WebSocket(`ws://127.0.0.1:${address.port}/ws?token=${login.data.wsToken}`);
      sockets.push(socket);
      const frames: Array<{ type?: string; op?: string; code?: number; data?: unknown }> = [];
      socket.on('message', (raw) => frames.push(JSON.parse(raw.toString())));
      await once(socket, 'open');
      return { socket, frames };
    };
    const first = await connect();
    const second = await connect();
    const topic = 'kline:600519:5m';
    first.socket.send(JSON.stringify({ op: 'subscribe', topic }));
    second.socket.send(JSON.stringify({ op: 'subscribe', topic }));
    await expect.poll(() => first.frames.some(frame => frame.type === 'bar.snapshot')).toBe(true);
    await expect.poll(() => second.frames.some(frame => frame.type === 'bar.snapshot')).toBe(true);
    expect(opened).toBe(1);
    emit!({ type: 'bar.close', data: row });
    await expect.poll(() => second.frames.some(frame => frame.type === 'bar.close')).toBe(true);
    first.socket.send(JSON.stringify({ op: 'unsubscribe', topic }));
    await new Promise(resolve => setTimeout(resolve, 20));
    expect(closed).toBe(0);
    second.socket.send(JSON.stringify({ op: 'unsubscribe', topic }));
    await expect.poll(() => closed).toBe(1);
    first.socket.send(JSON.stringify({ op: 'subscribe', topic: 'kline:../../etc:5m' }));
    await expect.poll(() => first.frames.some(frame => frame.code === 40004)).toBe(true);
  });

  test('bootstraps a later subscriber from the cached snapshot and replays newer bars', async () => {
    let historyCalls = 0;
    let emit: ((frame: KlineFrame) => void) | undefined;
    const source: KlineSource = {
      async history() {
        historyCalls++;
        return snapshot;
      },
      watch(_topic, receive) {
        emit = receive;
        return () => {};
      },
    };
    app = await buildApp({ liveQuotes: false, kline: source });
    await app.listen({ host: '127.0.0.1', port: 0 });
    const address = app.server.address() as { port: number };
    const connect = async () => {
      const login = (await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN })).json();
      const socket = new WebSocket(`ws://127.0.0.1:${address.port}/ws?token=${login.data.wsToken}`);
      sockets.push(socket);
      const frames: Array<{ type?: string; op?: string; seq?: number; data?: unknown }> = [];
      socket.on('message', (raw) => frames.push(JSON.parse(raw.toString())));
      await once(socket, 'open');
      return { socket, frames };
    };

    const topic = 'kline:600519:5m';
    const first = await connect();
    first.socket.send(JSON.stringify({ op: 'subscribe', topic }));
    await expect.poll(() => first.frames.some(frame => frame.type === 'bar.snapshot')).toBe(true);
    expect(historyCalls).toBe(1);

    emit!({ type: 'bar.update', data: { ...row, version: 2 } });
    await expect.poll(() => first.frames.some(frame => frame.type === 'bar.update')).toBe(true);

    const second = await connect();
    second.socket.send(JSON.stringify({ op: 'subscribe', topic }));
    await expect.poll(() => second.frames.some(frame => frame.type === 'bar.snapshot')).toBe(true);
    await expect.poll(() => second.frames.some(frame => frame.type === 'bar.update')).toBe(true);
    expect(historyCalls).toBe(1);
  });

  test('replays an upstream update that arrives while REST bootstrap is pending', async () => {
    let resolveHistory!: (value: typeof snapshot) => void;
    let emit: ((frame: KlineFrame) => void) | undefined;
    const source: KlineSource = {
      history() {
        return new Promise(resolve => { resolveHistory = resolve; });
      },
      watch(_topic, receive) {
        emit = receive;
        return () => {};
      },
    };
    app = await buildApp({ liveQuotes: false, kline: source });
    await app.listen({ host: '127.0.0.1', port: 0 });
    const address = app.server.address() as { port: number };
    const login = (await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN })).json();
    const socket = new WebSocket(`ws://127.0.0.1:${address.port}/ws?token=${login.data.wsToken}`);
    sockets.push(socket);
    const frames: Array<{ type?: string; seq?: number; data?: unknown }> = [];
    socket.on('message', raw => frames.push(JSON.parse(raw.toString())));
    await once(socket, 'open');
    socket.send(JSON.stringify({ op: 'subscribe', topic: 'kline:600519:5m' }));
    await expect.poll(() => typeof emit).toBe('function');
    emit!({ type: 'bar.update', data: { ...row, version: 2 } });
    resolveHistory(snapshot);
    await expect.poll(() => frames.some(frame => frame.type === 'bar.snapshot')).toBe(true);
    await expect.poll(() => frames.some(frame => frame.type === 'bar.update')).toBe(true);
    const snapshotIndex = frames.findIndex(frame => frame.type === 'bar.snapshot');
    const updateIndex = frames.findIndex(frame => frame.type === 'bar.update');
    expect(snapshotIndex).toBeLessThan(updateIndex);
    expect(frames[updateIndex].seq).toBe(1);
  });

  test('refreshes REST when the cached snapshot falls behind the retained tail', async () => {
    let historyCalls = 0;
    let emit: ((frame: KlineFrame) => void) | undefined;
    const source: KlineSource = {
      async history() {
        historyCalls++;
        return { ...snapshot, bars: [{ ...row, version: historyCalls }] };
      },
      watch(_topic, receive) {
        emit = receive;
        return () => {};
      },
    };
    app = await buildApp({ liveQuotes: false, kline: source });
    await app.listen({ host: '127.0.0.1', port: 0 });
    const address = app.server.address() as { port: number };
    const connect = async () => {
      const login = (await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN })).json();
      const socket = new WebSocket(`ws://127.0.0.1:${address.port}/ws?token=${login.data.wsToken}`);
      sockets.push(socket);
      const frames: Array<{ type?: string; seq?: number; data?: any }> = [];
      socket.on('message', raw => frames.push(JSON.parse(raw.toString())));
      await once(socket, 'open');
      return { socket, frames };
    };
    const topic = 'kline:600519:5m';
    const first = await connect();
    first.socket.send(JSON.stringify({ op: 'subscribe', topic }));
    await expect.poll(() => historyCalls).toBe(1);
    await expect.poll(() => typeof emit).toBe('function');
    for (let version = 2; version <= 202; version++) {
      emit!({ type: 'bar.update', data: { ...row, version } });
    }
    const second = await connect();
    second.socket.send(JSON.stringify({ op: 'subscribe', topic }));
    await expect.poll(() => historyCalls).toBe(2);
    await expect.poll(() => second.frames.some(frame => frame.type === 'bar.snapshot')).toBe(true);
    expect((second.frames.find(frame => frame.type === 'bar.snapshot')?.data as any[])[0].version).toBe(2);
  });

  test('real HTTP/WS client forwards snapshots, reports gaps, reconnects, and stops cleanly', async () => {
    const server = createServer((_request, response) => {
      response.setHeader('content-type', 'application/json');
      response.end(JSON.stringify(snapshot));
    });
    const upstream = new WebSocketServer({ server });
    const connections: WebSocket[] = [];
    upstream.on('connection', socket => { connections.push(socket); socket.send(JSON.stringify({ type: 'bar.snapshot', data: [row] })); });
    server.listen(0, '127.0.0.1');
    await once(server, 'listening');
    const port = (server.address() as { port: number }).port;
    const client = new KlineClient(`http://127.0.0.1:${port}`);
    let stop: (() => void) | undefined;
    try {
      expect(await client.history(new URLSearchParams({ symbol: '600519', interval: '5m' }))).toEqual(snapshot);
      const frames: KlineFrame[] = [];
      stop = client.watch('kline:600519:5m', frame => frames.push(frame));
      await expect.poll(() => frames.length).toBe(1);
      connections[0].close();
      await expect.poll(() => frames.some(frame => frame.type === 'bar.gap')).toBe(true);
      await expect.poll(() => connections.length, { timeout: 3000 }).toBe(2);
    } finally {
      stop?.();
      for (const socket of connections) socket.terminate();
      await new Promise<void>(resolve => upstream.close(() => resolve()));
      await new Promise<void>(resolve => server.close(() => resolve()));
    }
  });
});
