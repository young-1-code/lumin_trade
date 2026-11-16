import { describe, expect, test } from 'vitest';
import { toRiskEvent } from './riskEvent';

describe('toRiskEvent', () => {
  test('normalizes a risk.blocked payload', () => {
    const event = toRiskEvent(
      { rule: 'K02', action: 'D5', code: 31001, detail: { text: '全局急停已触发' } },
      1000,
    );
    expect(event).toEqual({
      eventId: 'K02-1000',
      level: 'D5',
      rule: 'K02',
      code: 31001,
      message: '全局急停已触发',
      ts: 1000,
      detail: { text: '全局急停已触发' },
    });
  });

  test('prefers explicit ids, messages and timestamps', () => {
    const event = toRiskEvent(
      { eventId: 'EV-1', rule: 'G01', level: 'D2', message: '级联终止', ts: 2000 },
      1000,
    );
    expect(event).toMatchObject({
      eventId: 'EV-1',
      level: 'D2',
      message: '级联终止',
      ts: 2000,
    });
  });

  test('falls back to D1 and a readable message for incomplete payloads', () => {
    expect(toRiskEvent({ rule: 'M01' }, 42)).toMatchObject({
      eventId: 'M01-42',
      level: 'D1',
      message: '风控规则 M01 触发',
      ts: 42,
    });
    expect(toRiskEvent({ action: 'X' as never, rule: 'M02' }, 43).level).toBe('D1');
  });
});
