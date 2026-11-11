import { beforeEach, describe, expect, test } from 'vitest';
import { screen } from '@testing-library/react';
import StatusBar from './StatusBar';
import { backend } from '../api';
import { renderWithProviders } from '../test/render';
import { useSessionStore } from '../stores/session';

beforeEach(() => {
  backend.reset();
  sessionStorage.clear();
  useSessionStore.getState().login({
    user: { userId: 'U1', name: 'trader01', roles: ['trader'] },
    token: 'token-1',
    wsToken: 'ws-1',
    accounts: [{ acctId: 'A1001', name: '自营现货账户', type: 'cash' }],
  });
});

describe('StatusBar', () => {
  test('shows today fill count and risk alert count', async () => {
    renderWithProviders(<StatusBar />);

    expect(await screen.findByText(/今日成交：3/)).toBeInTheDocument();
    expect(await screen.findByText(/风控告警：4/)).toBeInTheDocument();
  });
});
