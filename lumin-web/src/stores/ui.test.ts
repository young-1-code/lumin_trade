import { beforeEach, describe, expect, test } from 'vitest';
import type { RiskEvent } from '../shared/types';
import { useUiStore } from './ui';

const event = (
  eventId: string,
  level: RiskEvent['level'] = 'D1',
): RiskEvent => ({
  eventId,
  level,
  rule: 'M01',
  message: '风控提示',
  ts: 1,
});

beforeEach(() => {
  useUiStore.setState({ riskEvents: [] });
});

describe('risk event queue', () => {
  test('dedupes by event id and keeps the latest payload', () => {
    const { pushRiskEvent } = useUiStore.getState();
    pushRiskEvent(event('E1'));
    pushRiskEvent(event('E1', 'D5'));

    const queue = useUiStore.getState().riskEvents;
    expect(queue).toHaveLength(1);
    expect(queue[0].level).toBe('D5');
  });

  test('acknowledging removes only that event', () => {
    const { pushRiskEvent, ackRiskEvent } = useUiStore.getState();
    pushRiskEvent(event('E1'));
    pushRiskEvent(event('E2'));

    ackRiskEvent('E1');

    expect(useUiStore.getState().riskEvents.map((item) => item.eventId)).toEqual(['E2']);
  });

  test('caps the queue at the newest 20 events', () => {
    const { pushRiskEvent } = useUiStore.getState();
    for (let i = 1; i <= 21; i += 1) {
      pushRiskEvent(event(`E${i}`));
    }

    const queue = useUiStore.getState().riskEvents;
    expect(queue).toHaveLength(20);
    expect(queue[0].eventId).toBe('E2');
    expect(queue[19].eventId).toBe('E21');
  });
});
