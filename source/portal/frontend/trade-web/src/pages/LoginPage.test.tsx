import { beforeEach, describe, expect, test } from 'vitest';
import { screen, waitFor } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import App from '../App';
import { renderWithProviders } from '../test/render';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';

describe('LoginPage', () => {
  beforeEach(() => {
    sessionStorage.clear();
    localStorage.clear();
    useSessionStore.getState().logout();
    sessionStorage.clear();
    useUiStore.getState().setPrefs({ defaultBiz: 'spot' });
  });

  test('login with valid credentials navigates to order page', async () => {
    const user = userEvent.setup();
    renderWithProviders(<App />, { route: '/login' });

    await user.type(screen.getByLabelText('账号'), 'trader01');
    await user.type(screen.getByLabelText('密码'), 'secret');
    await user.type(screen.getByLabelText('动态验证码'), '123456');
    await user.click(screen.getByRole('button', { name: /登\s*录/ }));

    expect(await screen.findByTestId('app-shell')).toBeInTheDocument();
    expect(screen.getAllByText('普通委托').length).toBeGreaterThan(0);
    expect(screen.getByText(/连接中|已连接/)).toBeInTheDocument();
  });

  test('applies the default business preference after login', async () => {
    useUiStore.getState().setPrefs({ defaultBiz: 'future' });
    const user = userEvent.setup();
    renderWithProviders(<App />, { route: '/login' });

    await user.type(screen.getByLabelText('账号'), 'trader01');
    await user.type(screen.getByLabelText('密码'), 'secret');
    await user.type(screen.getByLabelText('动态验证码'), '123456');
    await user.click(screen.getByRole('button', { name: /登\s*录/ }));

    await waitFor(() => {
      expect(useSessionStore.getState().bizType).toBe('future');
    });
  });

  test('authenticated users are redirected away from /login', async () => {
    useSessionStore.getState().login({
      user: { userId: 'U1', name: 'trader01', roles: ['trader'] },
      token: 'token-1',
      wsToken: 'ws-1',
      accounts: [{ acctId: 'A1001', name: '自营现货账户', type: 'cash' }],
    });
    renderWithProviders(<App />, { route: '/login' });

    expect(await screen.findByTestId('app-shell')).toBeInTheDocument();
    expect(screen.queryByRole('heading', { name: /登录/ })).not.toBeInTheDocument();
  });

  test('guard redirects anonymous user to /login', () => {
    renderWithProviders(<App />, { route: '/order' });
    expect(screen.getByRole('heading', { name: /登录/ })).toBeInTheDocument();
  });

  test('shell exposes top nav, side bars and status bar markers', async () => {
    useSessionStore.getState().login({
      user: { userId: 'U1', name: 'trader01', roles: ['trader'] },
      token: 'token-1',
      wsToken: 'ws-1',
      accounts: [{ acctId: 'A1001', name: '自营现货账户', type: 'cash' }],
    });
    renderWithProviders(<App />, { route: '/order' });

    expect(await screen.findByTestId('app-shell')).toBeInTheDocument();
    expect(screen.getByTestId('top-nav')).toBeInTheDocument();
    expect(screen.getByTestId('left-sidebar')).toBeInTheDocument();
    expect(screen.queryByTestId('right-quote-panel')).not.toBeInTheDocument();
    expect(screen.getByTestId('status-bar')).toBeInTheDocument();
  });
});
