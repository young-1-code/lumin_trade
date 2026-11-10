import { beforeEach, describe, expect, test, vi } from 'vitest';
import { act, render, screen, waitFor, within } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import RiskAlertLayer from './RiskAlertLayer';
import type { RiskEvent } from '../../shared/types';
import { useUiStore } from '../../stores/ui';
import { installFakeAudio } from '../../test/fakeAudio';

const event = (overrides: Partial<RiskEvent> = {}): RiskEvent => ({
  eventId: 'E1',
  level: 'D1',
  rule: 'K01',
  message: '数量超限',
  ts: 1,
  ...overrides,
});

beforeEach(() => {
  useUiStore.setState({ riskEvents: [] });
  useUiStore.getState().setPrefs({ soundEnabled: true });
});

describe('RiskAlertLayer', () => {
  test('beeps once for a fresh graded alert, and stays quiet when muted', async () => {
    const { oscillators } = installFakeAudio();
    render(<RiskAlertLayer />);

    act(() => useUiStore.getState().pushRiskEvent(event({ eventId: 'S1' })));
    expect(oscillators).toHaveLength(1);

    useUiStore.getState().setPrefs({ soundEnabled: false });
    act(() => useUiStore.getState().pushRiskEvent(event({ eventId: 'S2' })));
    expect(oscillators).toHaveLength(1);

    vi.unstubAllGlobals();
  });

  test('D1 shows a closable toast without a banner', async () => {
    render(<RiskAlertLayer />);
    act(() => useUiStore.getState().pushRiskEvent(event()));

    expect(await screen.findByTestId('risk-toast')).toHaveTextContent('数量超限');
    expect(screen.queryByTestId('risk-banner')).not.toBeInTheDocument();
    expect(screen.queryByTestId('risk-modal')).not.toBeInTheDocument();
  });

  test('D2 opens a modal and a site-wide banner', async () => {
    render(<RiskAlertLayer />);
    act(() =>
      useUiStore.getState().pushRiskEvent(
        event({ eventId: 'E2', level: 'D2', rule: 'G01', message: '级联终止' }),
      ),
    );

    expect(await screen.findByTestId('risk-banner')).toHaveTextContent('级联终止');
    expect(await screen.findByTestId('risk-modal')).toHaveTextContent('级联终止');
    expect(screen.queryByTestId('risk-toast')).not.toBeInTheDocument();
  });

  test('acknowledging the banner clears it', async () => {
    const user = userEvent.setup();
    render(<RiskAlertLayer />);
    act(() =>
      useUiStore.getState().pushRiskEvent(
        event({ eventId: 'E3', level: 'D5', rule: 'K02', message: '全局急停' }),
      ),
    );

    const banner = await screen.findByTestId('risk-banner');
    await user.click(within(banner).getByRole('button', { name: 'close' }));

    await waitFor(() => {
      expect(screen.queryByTestId('risk-banner')).not.toBeInTheDocument();
    });
    expect(useUiStore.getState().riskEvents).toHaveLength(0);
  });

  test('D0 stays silent', async () => {
    render(<RiskAlertLayer />);
    act(() =>
      useUiStore.getState().pushRiskEvent(
        event({ eventId: 'E4', level: 'D0', message: '纯告警' }),
      ),
    );

    await act(async () => Promise.resolve());
    expect(screen.queryByTestId('risk-toast')).not.toBeInTheDocument();
    expect(screen.queryByTestId('risk-banner')).not.toBeInTheDocument();
    expect(screen.queryByTestId('risk-modal')).not.toBeInTheDocument();
  });
});
