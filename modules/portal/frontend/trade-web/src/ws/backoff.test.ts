import { describe, expect, test } from 'vitest';
import { nextBackoff } from './backoff';

describe('nextBackoff', () => {
  test('doubles from 500ms and caps at 3s', () => {
    expect([0, 1, 2, 3, 8].map(nextBackoff)).toEqual([500, 1000, 2000, 3000, 3000]);
  });
});
