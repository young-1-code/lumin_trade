import { describe, expect, test } from 'vitest';
import { categorizeError, describeError, riskGateName } from './errors';

describe('categorizeError', () => {
  test('maps code bands to categories', () => {
    expect(categorizeError(10001)).toBe('param');
    expect(categorizeError(20001)).toBe('counterparty');
    expect(categorizeError(31001)).toBe('risk');
    expect(categorizeError(39001)).toBe('risk');
    expect(categorizeError(40003)).toBe('permission');
    expect(categorizeError(51005)).toBe('system');
    expect(categorizeError(0)).toBe('system');
  });
});

describe('riskGateName', () => {
  test('names each risk gate band', () => {
    expect(riskGateName(31001)).toBe('资金闸');
    expect(riskGateName(33001)).toBe('数量闸');
    expect(riskGateName(37001)).toBe('盘中监控');
    expect(riskGateName(39001)).toBe('急停/禁开仓');
    expect(riskGateName(20001)).toBeNull();
  });
});

describe('describeError', () => {
  test('describes communication errors with the documented detail', () => {
    expect(describeError(51005).detail).toContain('序列空洞');
    expect(describeError(51001).detail).toContain('通道不可用');
  });

  test('prefers the server message and falls back to a category title', () => {
    expect(describeError(20001, '柜台：资金不足').detail).toBe('柜台：资金不足');
    expect(describeError(20001).title).toBe('柜台拒绝');
    expect(describeError(31001).title).toBe('风控拦截');
    expect(describeError(40003).title).toBe('操作不允许');
  });

  test('distinguishes an illegal transition from a permission denial', () => {
    expect(describeError(40003, '非法状态迁移').title).toBe('操作不允许');
    expect(describeError(40004).title).toBe('权限不足');
  });
});
