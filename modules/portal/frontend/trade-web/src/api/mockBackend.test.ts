import { describe, expect, test } from 'vitest';
import { createMockBackend } from './mockBackend';
import type { CreateParentRequest } from '../shared/types';

describe('mock backend', () => {
  test('places order, appears in today list and emits orders topic', async () => {
    const be = createMockBackend();
    const seen: string[] = [];
    be.events.subscribe((topic) => seen.push(topic));

    const order = await be.api.placeOrder({
      acctId: 'A1001',
      bizType: 'spot',
      code: '600519',
      side: 'buy',
      orderType: 'limit',
      price: '16880000',
      quantity: 100,
    });

    expect(order.status).toBe('submitted');
    const list = await be.api.listOrders({ date: 'today', acctId: 'A1001' });
    expect(list.some((item) => item.orderId === order.orderId)).toBe(true);
    expect(seen).toContain('orders:A1001');
  });

  test('cancel moves order to cancelled and rejects unknown id with 20002', async () => {
    const be = createMockBackend();
    const order = await be.api.placeOrder({
      acctId: 'A1001',
      bizType: 'spot',
      code: '600519',
      side: 'buy',
      orderType: 'limit',
      price: '16880000',
      quantity: 100,
    });

    await be.api.cancelOrder(order.orderId);
    const list = await be.api.listOrders({ date: 'today', acctId: 'A1001' });
    expect(list.find((item) => item.orderId === order.orderId)?.status).toBe('cancelled');

    await expect(be.api.cancelOrder('missing')).rejects.toMatchObject({ code: 20002 });
    await expect(be.api.cancelOrder(order.orderId)).rejects.toMatchObject({ code: 40003 });
  });

  test('uses the market price as parent benchmark, not the price cap', async () => {
    const be = createMockBackend();
    const quote = await be.api.quotes('600519');
    const parent = await be.api.createParent({
      name: '基准价测试',
      acctId: 'A1001',
      bizType: 'spot',
      code: '600519',
      side: 'buy',
      targetQty: 1_000,
      benchmark: 'TWAP',
      startTime: '09:30',
      endTime: '11:30',
      priceLimit: '99999999',
    });

    expect(parent.benchmarkPrice).toBe(quote.last);
    expect(parent.signalParams['价格上限']).toBe('99999999');
  });

  test('accepts all execution algorithms and rejects an unknown algorithm or side', async () => {
    const be = createMockBackend();
    const input: CreateParentRequest = {
      name: '算法校验', acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy',
      targetQty: 1_000, benchmark: 'TWAP', startTime: '09:30', endTime: '14:57', priceLimit: '',
    };
    for (const benchmark of ['TWAP', 'POV', 'VWAP', 'SMART'] as const) {
      const parent = await be.api.createParent({ ...input, benchmark });
      expect(parent.signalParams['算法']).toBe(benchmark);
    }
    await expect(be.api.createParent({ ...input, benchmark: 'INVALID' } as unknown as CreateParentRequest))
      .rejects.toMatchObject({ code: 10001 });
    await expect(be.api.createParent({ ...input, side: 'INVALID' } as unknown as CreateParentRequest))
      .rejects.toMatchObject({ code: 10001 });
  });

  test('stores the concrete margin direction and rejects an incomplete direction', async () => {
    const be = createMockBackend();
    const parent = await be.api.createParent({
      name: '融资买入母单',
      acctId: 'A1002',
      bizType: 'margin',
      code: '600519',
      side: 'buy',
      marginType: 'fin_buy',
      targetQty: 1_000,
      benchmark: 'TWAP',
      startTime: '09:30',
      endTime: '14:57',
      priceLimit: '',
    });

    expect(parent.marginType).toBe('fin_buy');
    expect(parent.signalParams['两融方向']).toBe('融资买入');
    await expect(
      be.api.createParent({
        name: '缺少方向',
        acctId: 'A1002',
        bizType: 'margin',
        code: '600519',
        side: 'buy',
        targetQty: 1_000,
        benchmark: 'TWAP',
        startTime: '09:30',
        endTime: '14:57',
        priceLimit: '',
      }),
    ).rejects.toMatchObject({ code: 10001 });
  });

  test('rejects illegal parent transition with 40003', async () => {
    const be = createMockBackend();
    const [parent] = await be.api.listParents({});
    expect(parent.status).toBe('PENDING');

    await be.api.parentAction(parent.parentId, 'stop');
    await expect(be.api.parentAction(parent.parentId, 'resume')).rejects.toMatchObject({
      code: 40003,
    });
  });

  test('amend rewrites remaining qty, price cap and time window', async () => {
    const be = createMockBackend();
    const parents = await be.api.listParents({});
    const running = parents.find((item) => item.parentId === 'P-2002');
    expect(running?.status).toBe('RUNNING');

    const amended = await be.api.parentAction('P-2002', 'amend', {
      remainingQty: 10_000,
      priceLimit: '基准价 - 0.3%',
      timeWindow: '10:00-14:00',
    });

    expect(amended.targetQty).toBe((running?.filledQty ?? 0) + 10_000);
    expect(amended.progressPpm).toBe(
      Math.round(((running?.filledQty ?? 0) / amended.targetQty) * 1_000_000),
    );
    expect(amended.signalParams['价格上限']).toBe('基准价 - 0.3%');
    expect(amended.signalParams['时间窗']).toBe('10:00-14:00');
    expect(amended.status).toBe('RUNNING');
    expect(amended.filledQty).toBe(running?.filledQty);
  });

  test('amend rejects a non-positive remaining qty with 40001', async () => {
    const be = createMockBackend();
    await expect(
      be.api.parentAction('P-2002', 'amend', { remainingQty: 0, priceLimit: '' }),
    ).rejects.toMatchObject({ code: 40001 });
  });

  test('boot aggregates account, codes, watchlist and today orders', async () => {
    const be = createMockBackend();
    const boot = await be.api.boot();

    expect(boot.accounts.length).toBeGreaterThan(0);
    expect(boot.codes.some((code) => code.code === '600519')).toBe(true);
    expect(boot.watchlist.length).toBeGreaterThan(0);
    expect(Array.isArray(boot.orders)).toBe(true);
  });

  test('rejects unknown code and suspended counterparty with documented codes', async () => {
    const be = createMockBackend();
    await expect(
      be.api.placeOrder({
        acctId: 'A1001',
        bizType: 'spot',
        code: '999999',
        side: 'buy',
        orderType: 'limit',
        price: '10000',
        quantity: 100,
      }),
    ).rejects.toMatchObject({ code: 10002 });

    await expect(
      be.api.placeOrder({
        acctId: 'A1001',
        bizType: 'spot',
        code: '600000',
        side: 'buy',
        orderType: 'limit',
        price: '10000',
        quantity: 100,
      }),
    ).rejects.toMatchObject({ code: 20001 });
  });
});
