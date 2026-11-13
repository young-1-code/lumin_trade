import { beforeEach, describe, expect, test } from 'vitest';
import { screen } from '@testing-library/react';
import LeftSidebar from './LeftSidebar';
import { backend } from '../api';
import { renderWithProviders } from '../test/render';
import { useSessionStore } from '../stores/session';

describe('LeftSidebar', () => {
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

  test('shows last price and pnl percent separately on a position', async () => {
    renderWithProviders(<LeftSidebar />);

    const price = await screen.findByText('1688.00');
    const percent = screen.getByText('+5.50%');
    const row = price.closest('li');

    expect(row).not.toBeNull();
    expect(row).toContainElement(percent);
    expect(row).toHaveClass('quote-line');
    expect(percent).toHaveClass('text-up');
    expect(screen.getByText('+4.55%')).toBeInTheDocument();
    expect(screen.queryByText('+4.5454%')).not.toBeInTheDocument();
  });
});
