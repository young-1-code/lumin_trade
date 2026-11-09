import { describe, expect, test } from 'vitest';
import { formatCountdown, msUntilForcedClose } from './countdown';

describe('forced-close countdown', () => {
  test('counts down to 14:50 on the same day', () => {
    expect(msUntilForcedClose(new Date('2026-11-09T14:49:59'), '14:50')).toBe(1000);
    expect(msUntilForcedClose(new Date('2026-11-09T09:30:00'), '14:50')).toBe(
      5 * 3_600_000 + 20 * 60_000,
    );
  });

  test('returns zero once the close time has passed', () => {
    expect(msUntilForcedClose(new Date('2026-11-09T14:50:00'), '14:50')).toBe(0);
    expect(msUntilForcedClose(new Date('2026-11-09T15:00:00'), '14:50')).toBe(0);
  });

  test('formats milliseconds as HH:mm:ss', () => {
    expect(formatCountdown(3_723_000)).toBe('01:02:03');
    expect(formatCountdown(-1)).toBe('00:00:00');
  });
});
