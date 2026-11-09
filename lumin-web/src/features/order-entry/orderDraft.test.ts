import { describe, expect, test } from 'vitest';
import { buildPlaceOrderRequest, validateDraft } from './orderDraft';
import type { OrderDraft } from './orderDraft';

const base: OrderDraft = {
  bizType: 'spot',
  code: '600519',
  side: 'buy',
  orderType: 'limit',
  priceInput: '1688.00',
  quantity: 100,
};

describe('order draft validation', () => {
  test('limit order without price reports the price field', () => {
    expect(validateDraft({ ...base, priceInput: '' })).toEqual({ price: '请输入价格' });
    expect(validateDraft({ ...base, priceInput: 'abc' })).toEqual({ price: '请输入价格' });
  });

  test('market order ignores the price input', () => {
    expect(validateDraft({ ...base, orderType: 'market', priceInput: 'abc' })).toEqual({});
  });

  test('margin order requires a margin type', () => {
    expect(validateDraft({ ...base, bizType: 'margin' })).toEqual({
      marginType: '请选择两融类型',
    });
  });

  test('future order requires an open/close direction', () => {
    expect(validateDraft({ ...base, bizType: 'future' })).toEqual({
      futureFlag: '请选择开平方向',
    });
  });

  test('quantity must be a positive integer', () => {
    expect(validateDraft({ ...base, quantity: 0 })).toEqual({
      quantity: '数量必须为正整数',
    });
    expect(validateDraft({ ...base, quantity: 100.5 })).toEqual({
      quantity: '数量必须为正整数',
    });
    expect(validateDraft({ ...base, quantity: null })).toEqual({
      quantity: '数量必须为正整数',
    });
  });
});

describe('buildPlaceOrderRequest', () => {
  test('converts price input to fixed point and keeps quantity numeric', () => {
    const request = buildPlaceOrderRequest(base, 'A1001');
    expect(request).toMatchObject({
      acctId: 'A1001',
      bizType: 'spot',
      code: '600519',
      side: 'buy',
      orderType: 'limit',
      price: '16880000',
      quantity: 100,
    });
  });

  test('sends null price for market orders', () => {
    const request = buildPlaceOrderRequest(
      { ...base, orderType: 'market', priceInput: '1688.00' },
      'A1001',
    );
    expect(request.price).toBeNull();
  });
});
