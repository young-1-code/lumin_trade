import { describe, expect, test } from 'vitest';
import { Ledger } from '../src/domain/ledger.js';

describe('trade-manager history bootstrap', () => {
  test('hydrates durable orders and fills within the account catalog', () => {
    const ledger = new Ledger(undefined, {
      seedData: false,
      accounts: [{ acctId: 'A1001', name: 'test', type: 'cash', bizType: 'spot' }],
    });
    ledger.hydrateHistory({
      orders: [{
        orderId: 'GW-101', clientOrderId: 'GW-101', acctId: 'A1001', bizType: 'spot',
        code: '600519', codeName: '贵州茅台', side: 'buy', orderType: 'limit', price: '16880000',
        quantity: 100, filledQty: 100, avgPrice: '16880000', status: 'filled', createdAt: 1, updatedAt: 2,
      }, {
        orderId: 'GW-999', clientOrderId: 'GW-999', acctId: 'A9999', bizType: 'spot',
        code: '600519', codeName: '贵州茅台', side: 'buy', orderType: 'limit', price: '1',
        quantity: 1, filledQty: 0, avgPrice: null, status: 'submitted', createdAt: 1, updatedAt: 1,
      }],
      fills: [{
        fillId: 'TM-FILL-1', orderId: 'GW-101', acctId: 'A1001', code: '600519', codeName: '贵州茅台',
        side: 'buy', price: '16880000', quantity: 100, amount: '1688000000', tradedAt: 3,
      }],
      parents: [{
        parentId: 'P-77', name: '历史母单', acctId: 'A1001', bizType: 'spot', code: '600519', codeName: '贵州茅台',
        side: 'buy', targetQty: 100, filledQty: 100, progressPpm: 1_000_000, status: 'RUNNING',
        benchmarkPrice: '16880000', avgPrice: '16880000', slippagePpm: 0, createdAt: 1, updatedAt: 2,
        signalParams: { 来源: 'history' },
      }],
    });
    // An overlapping snapshot may contain an older row followed by a newer
    // row. It must remain one order/parent and converge to the newest state.
    const order = ledger.listOrders({})[0];
    const parent = ledger.listParents()[0];
    ledger.hydrateHistory({
      orders: [
        { ...order, status: 'submitted', filledQty: 0, updatedAt: 1 },
        { ...order, status: 'filled', filledQty: 100, updatedAt: 3 },
      ],
      fills: [{
        fillId: 'TM-FILL-1', orderId: 'GW-101', acctId: 'A1001', code: '600519', codeName: '贵州茅台',
        side: 'buy', price: '16880000', quantity: 100, amount: '1688000000', tradedAt: 3,
      }],
      parents: [{ ...parent, status: 'PENDING', filledQty: 0, updatedAt: 1 }],
    });
    expect(ledger.listOrders({})).toHaveLength(1);
    expect(ledger.listOrders({})[0]).toMatchObject({ status: 'filled', filledQty: 100, updatedAt: 3 });
    expect(ledger.listParents()).toHaveLength(1);
    expect(ledger.listParents()[0]).toMatchObject({ status: 'RUNNING', filledQty: 100, updatedAt: 2 });
    expect(ledger.listFills({}).map((fill) => fill.fillId)).toEqual(['TM-FILL-1']);
  });
});
