import { afterEach, describe, expect, test } from 'vitest';
import type { FastifyInstance } from 'fastify';
import { buildApp } from '../src/main.js';
import type { TradeGatewayClient } from '../src/gateway/tradeGatewayGrpc.js';
import type { Order } from '../src/domain/types.js';

const LOGIN = { username: 'trader01', password: 'lumin-trade', totp: '123456' };

describe('trade_gateway gRPC write adapter', () => {
  let app: FastifyInstance;

  afterEach(async () => {
    if (app) await app.close();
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
});
