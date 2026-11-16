import { afterEach, describe, expect, test } from 'vitest';
import type { FastifyInstance } from 'fastify';
import { buildApp } from '../src/main.js';
import type { TradeGatewayClient } from '../src/gateway/tradeGatewayGrpc.js';
import { Ledger } from '../src/domain/ledger.js';
import type { GatewayExecutionReport, Order } from '../src/domain/types.js';
import { decodeGatewayReport } from '../src/gateway/tradeGatewayReports.js';
import type { GatewayReportSource } from '../src/gateway/tradeGatewayReports.js';

const LOGIN = { username: 'trader01', password: 'lumin-trade', totp: '123456' };

describe('trade_gateway gRPC write adapter', () => {
  let app: FastifyInstance;

  afterEach(async () => {
    if (app) await app.close();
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
    const gateway: TradeGatewayClient = {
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

    app = await buildApp({ liveQuotes: false, tradeGateway: gateway });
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

  test('buildApp wires an injected report stream into the ledger', async () => {
    let deliver: ((report: GatewayExecutionReport) => void) | undefined;
    const source: GatewayReportSource = {
      start(handler) { deliver = handler; },
      stop() {},
    };
    const gateway: TradeGatewayClient = {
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
    app = await buildApp({ liveQuotes: false, tradeGateway: gateway, gatewayReports: source });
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
