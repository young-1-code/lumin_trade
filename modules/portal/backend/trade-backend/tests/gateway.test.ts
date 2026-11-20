import { afterEach, describe, expect, test } from 'vitest';
import type { FastifyInstance } from 'fastify';
import { buildApp } from '../src/main.js';
import type { TradeManagerClient } from '../src/gateway/tradeManagerGrpc.js';
import { Ledger } from '../src/domain/ledger.js';
import type { GatewayControlAck, GatewayExecutionReport, GatewayParentProgress, GatewayParentState, GatewayReportEvent, GatewayReservationEvent, GatewayT0Event, Order } from '../src/domain/types.js';
import { decodeGatewayReport } from '../src/gateway/tradeGatewayReports.js';
import type { GatewayReportSource } from '../src/gateway/tradeGatewayReports.js';
import { PushGateway } from '../src/push/gateway.js';
import type { Session } from '../src/auth/authService.js';

const LOGIN = { username: 'trader01', password: 'lumin-trade', totp: '123456' };

describe('trade-manager gRPC write adapter', () => {
  let app: FastifyInstance;

  afterEach(async () => {
    if (app) await app.close();
  });

  test('authorizes private websocket topics by account ownership', () => {
    const push = new PushGateway();
    const session: Session = {
      userId: 'U-MARGIN-ONLY',
      name: 'margin-only',
      roles: ['trader'],
      accounts: [{ acctId: 'A1002', name: '两融信用账户', type: 'margin', bizType: 'margin' }],
    };
    expect(push.authorize(session, 'orders:A1001')).toBe(false);
    expect(push.authorize(session, 'account:A1002')).toBe(true);
    expect(push.authorize(session, 'parent:P-2001', () => 'A1001')).toBe(false);
    expect(push.authorize(session, 'parent:P-2001', () => 'A1002')).toBe(true);
    expect(push.authorize(session, 'quote:600519')).toBe(true);
  });

  test('decodes signed int64 report fields using protobuf two\'s complement', () => {
    // field 12 (price_e4) = -100 encoded as an unsigned 64-bit varint.
    const value = (1n << 64n) - 100n;
    const bytes: number[] = [0x60];
    let remaining = value;
    do {
      let byte = Number(remaining & 0x7fn);
      remaining >>= 7n;
      if (remaining !== 0n) byte |= 0x80;
      bytes.push(byte);
    } while (remaining !== 0n);
    expect(decodeGatewayReport(Buffer.from(bytes)).price).toBe('-100');
  });

  test('routes a REST order and cancellation through the injected gateway client', async () => {
    const calls: string[] = [];
    const gateway: TradeManagerClient = {
      async placeOrder(input, idempotencyKey, actor): Promise<Order> {
        calls.push(`place:${input.code}:${idempotencyKey}:${actor}`);
        return {
          orderId: 'GW-7',
          clientOrderId: 'GW-7',
          acctId: input.acctId,
          bizType: input.bizType,
          code: input.code,
          codeName: '贵州茅台',
          side: input.side,
          orderType: input.orderType,
          price: input.price,
          quantity: input.quantity,
          filledQty: 0,
          avgPrice: null,
          status: 'submitted',
          createdAt: 1,
          updatedAt: 1,
        };
      },
      async cancelOrder(orderId, idempotencyKey, actor): Promise<void> {
        calls.push(`cancel:${orderId}:${idempotencyKey}:${actor}`);
      },
      async cancelBatch(): Promise<{ cancelled: number }> {
        return { cancelled: 0 };
      },
    };

    app = await buildApp({ liveQuotes: false, tradeManager: gateway });
    await app.ready();
    const login = await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN });
    const token = (login.json() as { data: { token: string } }).data.token;
    const headers = {
      authorization: `Bearer ${token}`,
      'idempotency-key': 'gateway-test-1',
    };
    const order = await app.inject({
      method: 'POST',
      url: '/api/v1/orders',
      headers,
      payload: {
        acctId: 'A1001',
        bizType: 'spot',
        code: '600519',
        side: 'buy',
        orderType: 'limit',
        price: '16880000',
        quantity: 100,
      },
    });
    expect(order.statusCode).toBe(200);
    expect((order.json() as { data: { orderId: string } }).data.orderId).toBe('GW-7');

    const cancelled = await app.inject({
      method: 'DELETE',
      url: '/api/v1/orders/GW-7',
      headers: { authorization: headers.authorization, 'idempotency-key': 'gateway-cancel-1' },
    });
    expect(cancelled.statusCode).toBe(200);
    expect(calls).toEqual([
      'place:600519:gateway-test-1:trader01',
      'cancel:GW-7:gateway-cancel-1:trader01',
    ]);
  });

  test('routes gateway-backed batch cancellation before updating the local mirror', async () => {
    const calls: string[] = [];
    const gateway: TradeManagerClient = {
      async placeOrder(input): Promise<Order> {
        return {
          orderId: 'GW-8', clientOrderId: 'GW-8', acctId: input.acctId, bizType: input.bizType,
          code: input.code, codeName: '贵州茅台', side: input.side, orderType: input.orderType,
          price: input.price, quantity: input.quantity, filledQty: 0, avgPrice: null,
          status: 'submitted', createdAt: 1, updatedAt: 1,
        };
      },
      async cancelOrder() {},
      async cancelBatch(orderIds, idempotencyKey, actor) {
        calls.push(`${orderIds.join(',')}:${idempotencyKey}:${actor}`);
        return { cancelled: orderIds.length };
      },
    };
    app = await buildApp({ liveQuotes: false, tradeManager: gateway });
    await app.ready();
    const login = await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN });
    const token = (login.json() as { data: { token: string } }).data.token;
    const placed = await app.inject({
      method: 'POST', url: '/api/v1/orders', headers: {
        authorization: `Bearer ${token}`, 'idempotency-key': 'batch-place-1',
      }, payload: {
        acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy', orderType: 'limit',
        price: '16880000', quantity: 100,
      },
    });
    expect(placed.statusCode).toBe(200);
    const cancelled = await app.inject({
      method: 'POST', url: '/api/v1/orders/cancel-batch', headers: {
        authorization: `Bearer ${token}`, 'idempotency-key': 'batch-cancel-1',
      }, payload: { ids: ['GW-8'] },
    });
    expect(cancelled.statusCode).toBe(200);
    expect((cancelled.json() as { data: { cancelled: number } }).data.cancelled).toBe(1);
    expect(calls).toEqual(['GW-8:batch-cancel-1:trader01']);
    const orders = await app.inject({
      method: 'GET', url: '/api/v1/orders?acctId=A1001', headers: { authorization: `Bearer ${token}` },
    });
    expect((orders.json() as { data: Array<{ orderId: string; status: string }> }).data
      .find((item) => item.orderId === 'GW-8')?.status).toBe('cancelled');
  });

  test('routes parent create and actions through the gateway control client', async () => {
    const calls: string[] = [];
    const gateway: TradeManagerClient = {
      async placeOrder(input): Promise<Order> {
        return {
          orderId: 'GW-9', clientOrderId: 'GW-9', acctId: input.acctId, bizType: input.bizType,
          code: input.code, codeName: '贵州茅台', side: input.side, orderType: input.orderType,
          price: input.price, quantity: input.quantity, filledQty: 0, avgPrice: null,
          status: 'submitted', createdAt: 1, updatedAt: 1,
        };
      },
      async cancelOrder() {},
      async cancelBatch() { return { cancelled: 0 }; },
      async createParent(input, idempotencyKey, actor) {
        calls.push(`create:${input.code}:${idempotencyKey}:${actor}`);
        return { parentId: 'P-77' };
      },
      async parentAction(parentId, action, params, idempotencyKey, actor) {
        calls.push(`action:${parentId}:${action}:${String(params?.remainingQty ?? '')}:${idempotencyKey}:${actor}`);
      },
    };
    app = await buildApp({ liveQuotes: false, tradeManager: gateway });
    await app.ready();
    const login = await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN });
    const token = (login.json() as { data: { token: string } }).data.token;
    const headers = { authorization: `Bearer ${token}`, 'idempotency-key': 'parent-control-1' };
    const created = await app.inject({
      method: 'POST', url: '/api/v1/parent-orders', headers,
      payload: {
        name: '网关母单', acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy',
        targetQty: 1000, benchmark: 'TWAP', startTime: '09:30', endTime: '14:30', priceLimit: '1700.00',
      },
    });
    expect(created.statusCode).toBe(200);
    expect((created.json() as { data: { parentId: string; status: string } }).data)
      .toMatchObject({ parentId: 'P-77', status: 'PENDING' });
    const action = await app.inject({
      method: 'POST', url: '/api/v1/parent-orders/P-77/actions',
      headers: { authorization: headers.authorization, 'idempotency-key': 'parent-action-1' },
      payload: { action: 'start' },
    });
    expect(action.statusCode).toBe(200);
    expect((action.json() as { data: { status: string } }).data.status).toBe('RUNNING');
    expect(calls).toEqual([
      'create:600519:parent-control-1:trader01',
      'action:P-77:start::parent-action-1:trader01',
    ]);
  });

  test('rolls back the optimistic parent action when the gateway RPC fails', async () => {
    const gateway: TradeManagerClient = {
      async placeOrder(input): Promise<Order> {
        return {
          orderId: 'GW-11', clientOrderId: 'GW-11', acctId: input.acctId, bizType: input.bizType,
          code: input.code, codeName: '贵州茅台', side: input.side, orderType: input.orderType,
          price: input.price, quantity: input.quantity, filledQty: 0, avgPrice: null,
          status: 'submitted', createdAt: 1, updatedAt: 1,
        };
      },
      async cancelOrder() {},
      async cancelBatch() { return { cancelled: 0 }; },
      async createParent() { return { parentId: 'P-78' }; },
      async parentAction() { throw new Error('gateway unavailable'); },
    };
    app = await buildApp({ liveQuotes: false, tradeManager: gateway });
    await app.ready();
    const login = await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN });
    const token = (login.json() as { data: { token: string } }).data.token;
    const created = await app.inject({
      method: 'POST', url: '/api/v1/parent-orders', headers: {
        authorization: `Bearer ${token}`, 'idempotency-key': 'parent-fail-create',
      }, payload: {
        name: '网关失败母单', acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy',
        targetQty: 1000, benchmark: 'TWAP', startTime: '09:30', endTime: '14:30', priceLimit: '1700.00',
      },
    });
    expect(created.statusCode).toBe(200);
    const action = await app.inject({
      method: 'POST', url: '/api/v1/parent-orders/P-78/actions', headers: {
        authorization: `Bearer ${token}`, 'idempotency-key': 'parent-fail-action',
      }, payload: { action: 'start' },
    });
    expect(action.statusCode).toBe(500);
    const detail = await app.inject({
      method: 'GET', url: '/api/v1/parent-orders/P-78', headers: { authorization: `Bearer ${token}` },
    });
    expect((detail.json() as { data: { parent: { status: string; controlPending?: boolean } } }).data.parent)
      .toMatchObject({ status: 'PENDING', controlPending: false });
  });

  test('applies CtrlAck delivered during create and action gateway calls', async () => {
    let deliver: ((report: GatewayReportEvent) => void) | undefined;
    const source: GatewayReportSource = {
      start(handler) { deliver = handler; },
      stop() {},
    };
    const gateway: TradeManagerClient = {
      async placeOrder(input): Promise<Order> {
        return {
          orderId: 'GW-12', clientOrderId: 'GW-12', acctId: input.acctId, bizType: input.bizType,
          code: input.code, codeName: '贵州茅台', side: input.side, orderType: input.orderType,
          price: input.price, quantity: input.quantity, filledQty: 0, avgPrice: null,
          status: 'submitted', createdAt: 1, updatedAt: 1,
        };
      },
      async cancelOrder() {},
      async cancelBatch() { return { cancelled: 0 }; },
      async createParent() {
        // The report stream may beat BFF's local row creation.
        deliver?.({ eventKind: 'control_ack', parentId: '79', ctrlId: '1', accepted: true });
        return { parentId: 'P-79' };
      },
      async parentAction() {
        // The action acknowledgement may beat the RPC response.
        deliver?.({ eventKind: 'control_ack', parentId: '79', ctrlId: '2', accepted: true });
      },
    };
    app = await buildApp({ liveQuotes: false, tradeManager: gateway, gatewayReports: source });
    await app.ready();
    const login = await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN });
    const token = (login.json() as { data: { token: string } }).data.token;
    const created = await app.inject({
      method: 'POST', url: '/api/v1/parent-orders', headers: {
        authorization: `Bearer ${token}`, 'idempotency-key': 'parent-race-create',
      }, payload: {
        name: '竞态母单', acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy',
        targetQty: 1000, benchmark: 'TWAP', startTime: '09:30', endTime: '14:30', priceLimit: '1700.00',
      },
    });
    expect((created.json() as { data: { status: string; controlPending?: boolean } }).data)
      .toMatchObject({ status: 'PENDING', controlPending: false });
    const action = await app.inject({
      method: 'POST', url: '/api/v1/parent-orders/P-79/actions', headers: {
        authorization: `Bearer ${token}`, 'idempotency-key': 'parent-race-action',
      }, payload: { action: 'start' },
    });
    expect((action.json() as { data: { status: string; controlPending?: boolean } }).data)
      .toMatchObject({ status: 'RUNNING', controlPending: false });
  });

  test('validates a parent locally before calling the gateway', async () => {
    let createCalls = 0;
    const gateway: TradeManagerClient = {
      async placeOrder(input): Promise<Order> {
        return {
          orderId: 'GW-10', clientOrderId: 'GW-10', acctId: input.acctId, bizType: input.bizType,
          code: input.code, codeName: '贵州茅台', side: input.side, orderType: input.orderType,
          price: input.price, quantity: input.quantity, filledQty: 0, avgPrice: null,
          status: 'submitted', createdAt: 1, updatedAt: 1,
        };
      },
      async cancelOrder() {},
      async cancelBatch() { return { cancelled: 0 }; },
      async createParent() {
        createCalls += 1;
        return { parentId: 'P-88' };
      },
    };
    app = await buildApp({ liveQuotes: false, tradeManager: gateway });
    await app.ready();
    const login = await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN });
    const token = (login.json() as { data: { token: string } }).data.token;
    const response = await app.inject({
      method: 'POST', url: '/api/v1/parent-orders',
      headers: { authorization: `Bearer ${token}`, 'idempotency-key': 'invalid-parent-1' },
      payload: {
        name: '', acctId: 'A1001', bizType: 'spot', code: 'NOT-A-CODE', side: 'buy',
        targetQty: 0, benchmark: 'TWAP', startTime: '09:30', endTime: '14:30', priceLimit: '1700.00',
      },
    });
    expect(response.statusCode).toBe(400);
    expect(createCalls).toBe(0);

    const invalidWindow = await app.inject({
      method: 'POST', url: '/api/v1/parent-orders',
      headers: { authorization: `Bearer ${token}`, 'idempotency-key': 'invalid-parent-2' },
      payload: {
        name: '时间窗无效', acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy',
        targetQty: 100, benchmark: 'TWAP', startTime: '14:30', endTime: '09:30', priceLimit: '1700.00',
      },
    });
    expect(invalidWindow.statusCode).toBe(400);
    expect(createCalls).toBe(0);
  });

  test('correlates a report that races the manager order response by client id', () => {
    const ledger = new Ledger();
    const report = {
      reportSeq: '1', clOrdId: '55', clientOrderId: '42', reportType: 'fill' as const,
      symbol: '600519', acctId: 'A1001', side: 'buy' as const, price: '16990000',
      qty: 40, filledQty: 40, avgFillPrice: '16990000', fillNo: 'F-55-1', tsNs: '1730000000000000000',
    };
    ledger.ingestGatewayReport(report);
    const managerOrder: Order = {
      orderId: 'GW-42', clientOrderId: 'GW-42', acctId: 'A1001', bizType: 'spot',
      code: '600519', codeName: '贵州茅台', side: 'buy', orderType: 'limit', price: '17000000',
      quantity: 40, filledQty: 0, avgPrice: null, status: 'submitted', createdAt: 1, updatedAt: 1,
    };
    ledger.ingestGatewayOrder(managerOrder, 'trader01');
    const orders = ledger.listOrders({ acctId: 'A1001' });
    expect(orders.filter((item) => item.clientOrderId === 'GW-42')).toHaveLength(1);
    expect(orders.find((item) => item.clientOrderId === 'GW-42')?.status).toBe('filled');
  });

  test('uses the manager client id for an early algorithm child report', () => {
    const ledger = new Ledger();
    ledger.createParent({
      name: '算法母单', acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy',
      targetQty: 100, benchmark: 'TWAP', startTime: '09:30', endTime: '14:30', priceLimit: '1700.00',
    }, 'trader01', 'P-77');
    ledger.ingestGatewayReport({
      reportSeq: '2', clOrdId: '55', clientOrderId: '42', parentId: '77', reportType: 'fill',
      symbol: '600519', acctId: 'A1001', side: 'buy', price: '16990000', qty: 40,
      filledQty: 40, avgFillPrice: '16990000', fillNo: 'F-55-1', tsNs: '1730000000000000000',
    });
    const orders = ledger.listOrders({ acctId: 'A1001' });
    expect(orders.some((item) => item.orderId === 'GW-42' && item.parentId === 'P-77')).toBe(true);
    expect(orders.some((item) => item.orderId === 'GW-55')).toBe(false);
  });

  test('applies asynchronous gateway fills once and broadcasts order/account events', () => {
    const events: Array<{ topic: string; type: string }> = [];
    const ledger = new Ledger((event) => events.push({ topic: event.topic, type: event.type }));
    const order: Order = {
      orderId: 'GW-55',
      clientOrderId: 'GW-55',
      acctId: 'A1001',
      bizType: 'spot',
      code: '600519',
      codeName: '贵州茅台',
      side: 'buy',
      orderType: 'limit',
      price: '17000000',
      quantity: 100,
      filledQty: 0,
      avgPrice: null,
      status: 'submitted',
      createdAt: 1,
      updatedAt: 1,
    };
    ledger.ingestGatewayOrder(order, 'trader01');
    const initialFillCount = ledger.listFills({ acctId: 'A1001' }).length;
    const report = {
      reportSeq: '1',
      clOrdId: '55',
      reportType: 'fill' as const,
      price: '16990000',
      qty: 40,
      filledQty: 40,
      avgFillPrice: '16990000',
      fillNo: 'F-55-1',
      tsNs: '1730000000000000000',
    };
    expect(ledger.ingestGatewayReport(report)?.status).toBe('partial');
    expect(ledger.ingestGatewayReport(report)?.filledQty).toBe(40);
    expect(ledger.listFills({ acctId: 'A1001' })).toHaveLength(initialFillCount + 1);
    expect(events.filter((event) => event.type === 'order.fill')).toHaveLength(1);
    expect(events.filter((event) => event.type === 'account.changed')).toHaveLength(1);
  });

  test('projects strategy parent state and progress into the parent WS topic', () => {
    const events: Array<{ topic: string; type: string }> = [];
    const ledger = new Ledger((event) => events.push({ topic: event.topic, type: event.type }));
    const parent = ledger.createParent({
      name: '策略母单', acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy',
      targetQty: 1000, benchmark: 'TWAP', startTime: '09:30', endTime: '14:30', priceLimit: '1700.00',
    }, 'trader01', 'P-77');
    const progress: GatewayParentProgress = {
      eventKind: 'parent_progress', parentId: '77', targetQty: 1000, filledQty: 250,
      avgFillPrice: '16990000', progressPpm: 250000, tsNs: '1730000000000000000',
    };
    const state: GatewayParentState = {
      eventKind: 'parent_state', parentId: '77', state: 1, termReason: 0,
      filledQty: 250, avgFillPrice: '16990000', tsNs: '1730000000000000000',
    };
    expect(ledger.ingestGatewayReport(progress)).toMatchObject({ parentId: parent.parentId, filledQty: 250, progressPpm: 250000 });
    expect(ledger.ingestGatewayReport(state)).toMatchObject({ parentId: parent.parentId, status: 'RUNNING' });
    expect(ledger.getParent('77').progressSeries).toHaveLength(1);
    expect(events.filter((event) => event.topic === 'parent:P-77' && event.type === 'parent.updated')).toHaveLength(3);
  });

  test('reconciles optimistic parent actions with CtrlAck and ignores stale state', () => {
    const events: Array<{ topic: string; type: string }> = [];
    const ledger = new Ledger((event) => events.push({ topic: event.topic, type: event.type }));
    ledger.createParent({
      name: '确认母单', acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy',
      targetQty: 1000, benchmark: 'TWAP', startTime: '09:30', endTime: '14:30', priceLimit: '1700.00',
    }, 'trader01', 'P-91');
    const optimistic = ledger.parentAction('P-91', 'start', undefined, 'trader01');
    expect(optimistic).toMatchObject({ status: 'RUNNING', controlPending: true });
    const rejected: GatewayControlAck = {
      eventKind: 'control_ack', parentId: '91', ctrlId: '2', accepted: false, errorCode: 40003,
      tsNs: '1730000000000000000',
    };
    expect(ledger.ingestGatewayReport(rejected)).toMatchObject({
      parentId: 'P-91', status: 'PENDING', controlPending: false, controlErrorCode: 40003,
    });
    // query_gateway streams are replayable; the same CtrlAck must be applied
    // once even when a reconnect delivers it again.
    expect(ledger.ingestGatewayReport(rejected)).toMatchObject({
      parentId: 'P-91', status: 'PENDING', controlPending: false, controlErrorCode: 40003,
    });
    const stale: GatewayParentState = {
      eventKind: 'parent_state', parentId: '91', state: 1, filledQty: 0, tsNs: '1729999999000000000',
    };
    expect(ledger.ingestGatewayReport(stale)).toMatchObject({ status: 'PENDING' });
    expect(events.filter((event) => event.topic === 'parent:P-91' && event.type === 'parent.updated')).toHaveLength(3);
  });

  test('projects T0 signal and reservation events into the private T0 topic', () => {
    const events: Array<{ topic: string; type: string }> = [];
    const ledger = new Ledger((event) => events.push({ topic: event.topic, type: event.type }));
    ledger.markT0ControlPending('T0-3001', 'start');
    const initialSignalCount = ledger.getInstance('T0-3001').instance.signalCount;
    const signal: GatewayT0Event = {
      eventKind: 't0_event', parentId: '3001', event: 2, signalId: 'sig-1',
      deviationQty: 0, carryQty: 0, confidencePpm: 800000, armedMask: 3,
      tsNs: '1730000000000000000',
    };
    const exposure: GatewayT0Event = {
      eventKind: 't0_event', parentId: '3001', event: 3, deviationQty: 25, carryQty: 5,
      confidencePpm: 0, armedMask: 0, tsNs: '1730000000000000001',
    };
    // Signal and exposure are distinct event kinds. A replay can deliver them
    // back-to-back (or deliver the signal again after the exposure); neither
    // event should overwrite the other's watermark or count twice.
    ledger.ingestGatewayReport(signal);
    ledger.ingestGatewayReport(exposure);
    ledger.ingestGatewayReport(signal);
    expect(ledger.getInstance('T0-3001').instance.netExposure).toBe(25);
    expect(ledger.getInstance('T0-3001').instance.signalCount).toBe(initialSignalCount + 1);
    const reservation: GatewayReservationEvent = {
      eventKind: 'reservation', parentId: '3001', kind: 1, event: 1,
      delta: 100, balance: 100, requestId: '9', tsNs: '1730000000000000001',
    };
    ledger.ingestGatewayReport(reservation);
    expect(ledger.getInstance('T0-3001').instance)
      .toMatchObject({ status: 'RUNNING', controlPending: false });
    expect(events.filter((event) => event.topic === 't0:T0-3001' && event.type === 't0.updated').length)
      .toBeGreaterThanOrEqual(3);
  });

  test('buildApp wires an injected report stream into the ledger', async () => {
    let deliver: ((report: GatewayExecutionReport) => void) | undefined;
    const source: GatewayReportSource = {
      start(handler) { deliver = handler; },
      stop() {},
    };
    const gateway: TradeManagerClient = {
      async placeOrder(input): Promise<Order> {
        return {
          orderId: 'GW-55', clientOrderId: 'GW-55', acctId: input.acctId, bizType: input.bizType,
          code: input.code, codeName: '贵州茅台', side: input.side, orderType: input.orderType,
          price: input.price, quantity: input.quantity, filledQty: 0, avgPrice: null,
          status: 'submitted', createdAt: 1, updatedAt: 1,
        };
      },
      async cancelOrder() {},
      async cancelBatch() { return { cancelled: 0 }; },
    };
    app = await buildApp({ liveQuotes: false, tradeManager: gateway, gatewayReports: source });
    await app.ready();
    const login = await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN });
    const token = (login.json() as { data: { token: string } }).data.token;
    const placed = await app.inject({
      method: 'POST', url: '/api/v1/orders', headers: {
        authorization: `Bearer ${token}`, 'idempotency-key': 'stream-place-1',
      }, payload: {
        acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy', orderType: 'limit',
        price: '16880000', quantity: 100,
      },
    });
    expect(placed.statusCode).toBe(200);
    deliver?.({
      reportSeq: '77', clOrdId: '55', reportType: 'fill', symbol: '600519', acctId: 'A1001',
      side: 'buy', price: '16880000', qty: 100, filledQty: 100, avgFillPrice: '16880000',
      fillNo: '77', tsNs: '1730000000000000000',
    });
    const orders = await app.inject({ method: 'GET', url: '/api/v1/orders?acctId=A1001', headers: {
      authorization: `Bearer ${token}`,
    } });
    expect((orders.json() as { data: Array<{ orderId: string; status: string; filledQty: number }> }).data
      .find((item) => item.orderId === 'GW-55')).toMatchObject({ status: 'filled', filledQty: 100 });
  });
});
