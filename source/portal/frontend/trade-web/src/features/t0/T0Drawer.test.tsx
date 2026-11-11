import { describe, expect, test, vi } from 'vitest';
import { renderWithProviders } from '../../test/render';
import T0Drawer from './T0Drawer';

describe('T0Drawer', () => {
  test('does not run the countdown timer while closed', () => {
    const spy = vi.spyOn(window, 'setInterval');
    renderWithProviders(
      <T0Drawer instanceId={null} onClose={() => {}} onAction={() => {}} />,
    );

    const countdownTimers = spy.mock.calls.filter(([, delay]) => delay === 1000);
    expect(countdownTimers).toHaveLength(0);
  });
});
