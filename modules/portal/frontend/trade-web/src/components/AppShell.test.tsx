import { describe, expect, test } from 'vitest';
import { screen } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import App from '../App';
import { renderWithProviders } from '../test/render';
import { useSessionStore } from '../stores/session';

describe('AppShell', () => {
  test('renders three navigation entries and account selector after login', async () => {
    useSessionStore.getState().login({
      user: { userId: 'U1', name: 'trader01', roles: ['trader'] },
      token: 'token-1',
      wsToken: 'ws-1',
      accounts: [{ acctId: 'A1001', name: '自营现货账户', type: 'cash' }],
    });

    renderWithProviders(<App />, { route: '/order' });

    expect(await screen.findByTestId('app-shell')).toBeInTheDocument();
    expect(screen.getByText('拆单交易')).toBeInTheDocument();
    expect(screen.getByText('T0 交易')).toBeInTheDocument();
    expect(screen.getByText('自营现货账户')).toBeInTheDocument();
  });

  test('collapses and expands the account overview on demand', async () => {
    useSessionStore.getState().login({
      user: { userId: 'U1', name: 'trader01', roles: ['trader'] },
      token: 'token-1',
      wsToken: 'ws-1',
      accounts: [{ acctId: 'A1001', name: '自营现货账户', type: 'cash' }],
    });

    renderWithProviders(<App />, { route: '/order' });

    const user = userEvent.setup();
    const toggle = await screen.findByRole('button', { name: '收起资金概览' });
    const content = document.getElementById('account-overview-content');
    expect(content).not.toBeNull();
    expect(content).not.toHaveAttribute('hidden');

    await user.click(toggle);
    expect(toggle).toHaveAttribute('aria-expanded', 'false');
    expect(content).toHaveAttribute('hidden');

    await user.click(screen.getByRole('button', { name: '展开资金概览' }));
    expect(screen.getByRole('button', { name: '收起资金概览' })).toHaveAttribute(
      'aria-expanded',
      'true',
    );
    expect(content).not.toHaveAttribute('hidden');
  });
});
