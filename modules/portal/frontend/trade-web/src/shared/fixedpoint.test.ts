import { describe, expect, test } from 'vitest';
import {
  estimateAmount,
  formatMoney,
  formatPpm,
  formatPrice,
  formatQty,
  parseUserPrice,
} from './fixedpoint';

describe('formatPrice', () => {
  test('formats 1e-4 units with at least two decimals and no float rounding', () => {
    expect(formatPrice('16880000')).toBe('1688.00');
    expect(formatPrice('16881234')).toBe('1688.1234');
    expect(formatPrice('9007199254740993')).toBe('900719925474.0993');
  });
});

describe('parseUserPrice', () => {
  test('parses user input exactly into 1e-4 units', () => {
    expect(parseUserPrice('1688')).toBe('16880000');
    expect(parseUserPrice('1688.12')).toBe('16881200');
    expect(parseUserPrice('0.0001')).toBe('1');
    expect(parseUserPrice('0')).toBe('0');
  });

  test('rejects malformed or over-precise input', () => {
    expect(parseUserPrice('1.23456')).toBeNull();
    expect(parseUserPrice('abc')).toBeNull();
    expect(parseUserPrice('-1')).toBeNull();
    expect(parseUserPrice('')).toBeNull();
  });
});

describe('estimateAmount', () => {
  test('multiplies price by quantity in 1e-4 units', () => {
    expect(estimateAmount('16880000', 100)).toBe('1688000000');
    expect(estimateAmount('1', 3)).toBe('3');
  });

  test('returns null when inputs are invalid', () => {
    expect(estimateAmount('abc', 100)).toBeNull();
    expect(estimateAmount('10000', 0)).toBeNull();
  });
});

describe('formatMoney', () => {
  test('groups thousands and keeps two decimals', () => {
    expect(formatMoney('1688000000')).toBe('168,800.00');
    expect(formatMoney('9007199254740993')).toBe('900,719,925,474.10');
  });
});

describe('formatPpm', () => {
  test('renders signed percentage with up to four decimals', () => {
    expect(formatPpm(12345)).toBe('+1.2345%');
    expect(formatPpm(-500)).toBe('-0.05%');
    expect(formatPpm(0)).toBe('0.00%');
  });
});

describe('formatQty', () => {
  test('groups thousands', () => {
    expect(formatQty(1234567)).toBe('1,234,567');
    expect(formatQty(0)).toBe('0');
  });
});
