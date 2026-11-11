import { describe, expect, test } from 'vitest';
import { screen } from '@testing-library/react';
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
    expect(screen.getByText('算法拆单')).toBeInTheDocument();
    expect(screen.getByText('T0 交易')).toBeInTheDocument();
    expect(screen.getByText('自营现货账户')).toBeInTheDocument();
  });
});
