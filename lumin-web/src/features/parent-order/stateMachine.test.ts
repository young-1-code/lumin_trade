import { describe, expect, test } from 'vitest';
import { allowedActions, canTransition } from './stateMachine';

describe('parent order state machine', () => {
  test('exposes the exact action set per status', () => {
    expect(allowedActions('PENDING')).toEqual(['start', 'stop']);
    expect(allowedActions('RUNNING')).toEqual(['pause', 'stop', 'amend']);
    expect(allowedActions('PAUSED')).toEqual(['resume', 'stop', 'amend']);
    expect(allowedActions('FINISHED')).toEqual([]);
  });

  test('rejects illegal transitions', () => {
    expect(canTransition('FINISHED', 'pause')).toBe(false);
    expect(canTransition('RUNNING', 'pause')).toBe(true);
  });
});
