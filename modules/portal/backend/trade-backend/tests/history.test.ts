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
    });
    expect(ledger.listOrders({}).map((order) => order.orderId)).toEqual(['GW-101']);
    expect(ledger.listFills({}).map((fill) => fill.fillId)).toEqual(['TM-FILL-1']);
  });
});
