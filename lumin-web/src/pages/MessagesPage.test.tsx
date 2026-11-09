import { beforeEach, describe, expect, test } from 'vitest';
import { screen, waitFor } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import MessagesPage from './MessagesPage';
import { backend } from '../api';
import { renderWithProviders } from '../test/render';
import { useUiStore } from '../stores/ui';

beforeEach(() => {
  backend.reset();
  sessionStorage.clear();
  useUiStore.setState({ unreadAlerts: 0 });
});

describe('MessagesPage', () => {
  test('shows every alert by default', async () => {
    renderWithProviders(<MessagesPage />);
    await waitFor(() => {
      expect(screen.getAllByTestId('alert-item')).toHaveLength(4);
    });
  });

  test('filters alerts down to a single level', async () => {
    const user = userEvent.setup();
    renderWithProviders(<MessagesPage />);
    await screen.findAllByTestId('alert-item');

    // AntD 按钮型 Radio 的可点击区域是外层 label，内部 input 带 pointer-events: none。
    const d1 = screen.getByRole('radio', { name: 'D1' });
    await user.click(d1.closest('label') as HTMLElement);

    expect(screen.getAllByTestId('alert-item')).toHaveLength(1);
    expect(screen.getByText(/单一标的自营持仓占比/)).toBeInTheDocument();
  });

  test('marking everything read clears the unread badge', async () => {
    const user = userEvent.setup();
    renderWithProviders(<MessagesPage />);

    await waitFor(() => {
      expect(useUiStore.getState().unreadAlerts).toBe(2);
    });
    await user.click(screen.getByRole('button', { name: /全部已读/ }));

    expect(useUiStore.getState().unreadAlerts).toBe(0);
  });
});
