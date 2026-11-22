import { afterEach, describe, expect, test } from 'vitest';
import type { FastifyInstance } from 'fastify';
import { buildApp } from '../src/main.js';
import { TradeQueryClient } from '../src/gateway/tradeQuery.js';
import type { TradeAccountQueryClient } from '../src/gateway/tradeAccountQuery.js';
import type { Fill, Order, ParentDetail, ParentOrder } from '../src/domain/types.js';

interface Envelope<T = unknown> {
  code: number;
  message: string;
  data: T;
}

const LOGIN = { username: 'trader01', password: 'lumin-trade', totp: '123456' };

async function login(app: FastifyInstance): Promise<string> {
  const response = await app.inject({ method: 'POST', url: '/api/v1/auth/login', payload: LOGIN });
  return (response.json() as Envelope<{ token: string }>).data.token;
}

function auth(token: string): { authorization: string } {
  return { authorization: `Bearer ${token}` };
}

function queryClient(): TradeQueryClient {
  const order: Order = {
    orderId: 'GW-9001', clientOrderId: 'GW-9001', parentId: 'P-900', acctId: 'A1001',
    bizType: 'spot', code: '600519', codeName: '贵州茅台', side: 'buy', orderType: 'limit',
    price: '16880000', quantity: 100, filledQty: 50, avgPrice: '16880000', status: 'partial',
    createdAt: 10, updatedAt: 20,
  };
  const fill: Fill = {
    fillId: 'TM-FILL-9001', orderId: order.orderId, acctId: 'A1001', code: '600519',
    codeName: '贵州茅台', side: 'buy', price: '16880000', quantity: 50,
    amount: '844000000', tradedAt: Date.now(),
  };
  const parent: ParentOrder = {
    parentId: 'P-900', name: '持久化母单', acctId: 'A1001', bizType: 'spot', code: '600519',
    codeName: '贵州茅台', side: 'buy', targetQty: 100, filledQty: 50, progressPpm: 500000,
    status: 'RUNNING', benchmarkPrice: '16880000', avgPrice: '16880000', slippagePpm: 0,
    createdAt: 10, updatedAt: 20, signalParams: {},
  };
  const detail: ParentDetail = {
    parent,
    children: [{ ...order, parentId: parent.parentId }],
    progressSeries: [{ ts: 20, filled: 50, benchmark: parent.benchmarkPrice }],
  };
  return {
    getOrder: async () => order,
    listOrders: async ({ accountIds, acctId }) => accountIds.includes('A1001') && (!acctId || acctId === 'A1001') ? [order] : [],
    listFills: async ({ accountIds, acctId }) => accountIds.includes('A1001') && (!acctId || acctId === 'A1001') ? [fill] : [],
    listParents: async ({ accountIds, status }) => accountIds.includes('A1001') && (!status || status === 'RUNNING') ? [parent] : [],
    getParent: async () => detail,
  };
}

function accountQuery(): TradeAccountQueryClient {
  return {
    positions: async (acctId) => ({
      positions: [],
      funds: { acctId, available: '100', frozen: '0', marketValue: '0', totalAsset: '100' },
      marginDebt: null,
    }),
  };
}

describe('trade-manager durable query source', () => {
  let app: FastifyInstance | undefined;

  afterEach(async () => {
    await app?.close();
  });

  test('serves orders, fills and parent details through TradeQueryClient', async () => {
    app = await buildApp({
      liveQuotes: false,
      tradeQuery: queryClient(),
      accountQuery: accountQuery(),
    });
    await app.ready();
    const token = await login(app);

    const boot = await app.inject({ method: 'GET', url: '/api/v1/boot', headers: auth(token) });
    expect(boot.statusCode).toBe(200);
    expect((boot.json() as Envelope<{ orders: Order[] }>).data.orders).toEqual([
      expect.objectContaining({ orderId: 'GW-9001' }),
    ]);

    const orders = await app.inject({ method: 'GET', url: '/api/v1/orders?acctId=A1001', headers: auth(token) });
    expect(orders.statusCode).toBe(200);
    expect((orders.json() as Envelope<Order[]>).data).toEqual([expect.objectContaining({ orderId: 'GW-9001' })]);

    const fills = await app.inject({ method: 'GET', url: '/api/v1/fills?acctId=A1001', headers: auth(token) });
    expect(fills.statusCode).toBe(200);
    expect((fills.json() as Envelope<Fill[]>).data).toEqual([expect.objectContaining({ fillId: 'TM-FILL-9001' })]);

    const parents = await app.inject({ method: 'GET', url: '/api/v1/parent-orders', headers: auth(token) });
    expect(parents.statusCode).toBe(200);
    expect((parents.json() as Envelope<ParentOrder[]>).data).toEqual([expect.objectContaining({ parentId: 'P-900' })]);

    const detail = await app.inject({ method: 'GET', url: '/api/v1/parent-orders/P-900', headers: auth(token) });
    expect(detail.statusCode).toBe(200);
    expect((detail.json() as Envelope<ParentDetail>).data.parent.parentId).toBe('P-900');

    const positions = await app.inject({ method: 'GET', url: '/api/v1/positions?acct=A1001', headers: auth(token) });
    expect(positions.statusCode).toBe(200);
    expect((positions.json() as Envelope<{ funds: { totalAsset: string } }>).data.funds.totalAsset).toBe('100');
  });

  test('fails closed when durable query source is selected but unavailable', async () => {
    app = await buildApp({ liveQuotes: false, allowLocalQuery: false });
    await app.ready();
    const token = await login(app);
    const response = await app.inject({ method: 'GET', url: '/api/v1/orders', headers: auth(token) });
    expect(response.statusCode).toBe(503);
    expect((response.json() as Envelope).code).toBe(50304);

    const positions = await app.inject({ method: 'GET', url: '/api/v1/positions?acct=A1001', headers: auth(token) });
    expect(positions.statusCode).toBe(503);
    expect((positions.json() as Envelope).code).toBe(50305);
  });
});
