import { describe, expect, test } from 'vitest';
import { formatDateTime, formatPpm, formatQty, signClass } from './format';

describe('format', () => {
  test('groups quantity and percent values', () => {
    expect(formatQty(1234567)).toBe('1,234,567');
    expect(formatPpm(12345)).toBe('+1.2345%');
  });

  test('formats timestamps as HH:mm:ss', () => {
    expect(formatDateTime(new Date(2026, 10, 9, 9, 5, 7).getTime())).toBe('09:05:07');
  });

  test('maps sign to trading colors', () => {
    expect(signClass(1)).toBe('text-up');
    expect(signClass(-1)).toBe('text-down');
    expect(signClass(0)).toBe('');
  });
});
