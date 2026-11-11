import { beforeEach, describe, expect, test } from 'vitest';
import { screen, waitFor } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import SettingsPage from './SettingsPage';
import OrderPage from './OrderPage';
import { backend } from '../api';
import { renderWithProviders } from '../test/render';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';
import { quoteStore } from '../stores/quoteStore';

function login(): void {
  useSessionStore.getState().login({
    user: { userId: 'U1', name: 'trader01', roles: ['trader'] },
    token: 'token-1',
    wsToken: 'ws-1',
    accounts: [{ acctId: 'A1001', name: '自营现货账户', type: 'cash' }],
  });
}

beforeEach(() => {
  backend.reset();
  localStorage.clear();
  sessionStorage.clear();
  login();
  useSessionStore.getState().setBiz('spot');
  useUiStore.getState().setPrefs({
    defaultBiz: 'spot',
    quoteFlushMs: 100,
    confirmOrder: true,
    soundEnabled: true,
  });
  quoteStore.setFlushMs(100);
});

describe('SettingsPage', () => {
  test('saves default business, flush interval and confirm preference', async () => {
    const user = userEvent.setup();
    renderWithProviders(<SettingsPage />);

    await user.click(screen.getByLabelText('默认业务'));
    await user.click(await screen.findByTitle('期货'));

    await user.click(screen.getByLabelText('行情刷新频率'));
    await user.click(await screen.findByTitle('200ms'));

    await user.click(screen.getByRole('switch', { name: '下单二次确认' }));
    await user.click(screen.getByRole('button', { name: /保\s*存/ }));

    expect(useSessionStore.getState().bizType).toBe('future');
    expect(quoteStore.getFlushMs()).toBe(200);
    const stored = JSON.parse(localStorage.getItem('lumin.prefs') ?? '{}');
    expect(stored.state.prefs.quoteFlushMs).toBe(200);
    expect(stored.state.prefs.confirmOrder).toBe(false);
  });

  test('toggles the risk alert sound and lists keyboard shortcuts', async () => {
    const user = userEvent.setup();
    renderWithProviders(<SettingsPage />);

    expect(screen.getByText('快捷键')).toBeInTheDocument();
    expect(screen.getByText(/❶/)).toBeInTheDocument();
    expect(screen.getByText(/❷/)).toBeInTheDocument();

    await user.click(screen.getByRole('switch', { name: '风控告警声音' }));
    await user.click(screen.getByRole('button', { name: /保\s*存/ }));

    expect(useUiStore.getState().prefs.soundEnabled).toBe(false);
  });

  test('disabling confirmation submits an order without the modal', async () => {
    const user = userEvent.setup();
    useUiStore.getState().setPrefs({ confirmOrder: false });
    renderWithProviders(<OrderPage />);

    await user.type(screen.getByLabelText('代码'), '600519');
    await user.clear(screen.getByLabelText('价格'));
    await user.type(screen.getByLabelText('价格'), '1688.00');
    await user.type(screen.getByLabelText('数量'), '4321');
    await user.click(screen.getByRole('button', { name: /买\s*入/ }));

    expect(screen.queryByText('确认委托')).not.toBeInTheDocument();
    await waitFor(() => {
      expect(screen.getByText('4,321')).toBeInTheDocument();
    });
    expect(await screen.findByText('已报')).toBeInTheDocument();
  });
});
