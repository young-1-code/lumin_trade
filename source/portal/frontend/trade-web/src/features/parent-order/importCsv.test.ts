import { afterEach, describe, expect, test, vi } from 'vitest';
import {
  buildErrorReport,
  downloadCsv,
  parseCsv,
  validateRows,
  type ImportRow,
} from './importCsv';

afterEach(() => {
  vi.restoreAllMocks();
});

const rowsOf = (text: string, codes = ['600519']): ImportRow[] =>
  validateRows(parseCsv(text), codes);

describe('importCsv', () => {
  test('parses an optional header and trims cells', () => {
    expect(parseCsv('code,side,qty\n 600519 , buy , 100 \n')).toEqual([
      { code: '600519', side: 'buy', qty: '100', errors: [] },
    ]);
    expect(parseCsv('600519,buy,100')).toHaveLength(1);
  });

  test('flags unknown codes, bad sides and non-positive quantities per row', () => {
    const rows = rowsOf('code,side,qty\n600519,buy,100\n999999,hold,-5');
    expect(rows[0].errors).toEqual([]);
    expect(rows[1].errors).toEqual(['代码无效', '方向无效', '数量无效']);
  });

  test('builds a csv report of the invalid rows only', () => {
    const rows = rowsOf('code,side,qty\n600519,buy,100\n,buy,200');
    expect(buildErrorReport(rows)).toBe('行,代码,方向,数量,错误\n2,,buy,200,代码无效');
  });

  test('downloadCsv clicks a temporary anchor and revokes its url', () => {
    const create = vi.fn(() => 'blob:mock');
    const revoke = vi.fn();
    // jsdom 不实现 createObjectURL，测试里补上再还原。
    Object.defineProperty(URL, 'createObjectURL', { value: create, configurable: true });
    Object.defineProperty(URL, 'revokeObjectURL', { value: revoke, configurable: true });
    const click = vi
      .spyOn(HTMLAnchorElement.prototype, 'click')
      .mockImplementation(() => {});

    try {
      downloadCsv('errors.csv', 'a,b');
    } finally {
      delete (URL as unknown as Record<string, unknown>).createObjectURL;
      delete (URL as unknown as Record<string, unknown>).revokeObjectURL;
    }

    expect(create).toHaveBeenCalledTimes(1);
    expect(click).toHaveBeenCalledTimes(1);
    expect(revoke).toHaveBeenCalledWith('blob:mock');
  });
});
