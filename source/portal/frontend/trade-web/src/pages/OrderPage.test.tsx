import { beforeEach, describe, expect, test, vi } from 'vitest';
import { screen, waitFor, within } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import OrderPage from './OrderPage';
import { api, backend } from '../api';
import { renderWithProviders } from '../test/render';
import { useSessionStore } from '../stores/session';

function login(): void {
  useSessionStore.getState().login({
    user: { userId: 'U1', name: 'trader01', roles: ['trader'] },
    token: 'token-1',
    wsToken: 'ws-1',
    accounts: [{ acctId: 'A1001', name: '自营现货账户', type: 'cash' }],
  });
}

async function fillAndSubmit(options: {
  code: string;
  price: string;
  quantity: string;
}): Promise<void> {
  const user = userEvent.setup();
  await user.type(screen.getByLabelText('代码'), options.code);
  await user.clear(screen.getByLabelText('价格'));
  await user.type(screen.getByLabelText('价格'), options.price);
  await user.type(screen.getByLabelText('数量'), options.quantity);
  await user.click(screen.getByRole('button', { name: /买\s*入/ }));
}

function ordersGrid(): HTMLElement {
  return screen.getByTestId('orders-toolbar').parentElement as HTMLElement;
}

function rowByQuantity(quantityText: string): HTMLElement {
  return screen.getByText(quantityText).closest('[role="row"]') as HTMLElement;
}

beforeEach(() => {
  backend.reset();
  sessionStorage.clear();
  login();
});

describe('OrderPage', () => {
  test('submits a limit order optimistically and settles as submitted', async () => {
    const user = userEvent.setup();
    renderWithProviders(<OrderPage />);

    await fillAndSubmit({ code: '600519', price: '1688.00', quantity: '32100' });
    expect(await screen.findByText('确认委托')).toBeInTheDocument();
    expect(
      within(screen.getByRole('dialog')).getByText(/54,184,800\.00/),
    ).toBeInTheDocument();

    await user.click(screen.getByRole('button', { name: /确\s*认/ }));

    expect(await screen.findByText('32,100')).toBeInTheDocument();
    expect(within(rowByQuantity('32,100')).getByText('待报')).toBeInTheDocument();

    await waitFor(() => {
      expect(within(rowByQuantity('32,100')).getByText('已报')).toBeInTheDocument();
    });
  });

  test('double confirming produces exactly one order', async () => {
    const user = userEvent.setup();
    const placed = vi.spyOn(api, 'placeOrder');
    renderWithProviders(<OrderPage />);

    await fillAndSubmit({ code: '600519', price: '1688.00', quantity: '11100' });
    const confirm = await screen.findByRole('button', { name: /确\s*认/ });
    await user.dblClick(confirm);

    await waitFor(() => {
      expect(within(rowByQuantity('11,100')).getByText('已报')).toBeInTheDocument();
    });
    expect(placed).toHaveBeenCalledTimes(1);
  });

  test('filters today orders to open or rejected ones', async () => {
    const user = userEvent.setup();
    renderWithProviders(<OrderPage />);

    expect(await within(ordersGrid()).findByText('宁德时代')).toBeInTheDocument();
    expect(within(ordersGrid()).getByText('贵州茅台')).toBeInTheDocument();

    await user.click(screen.getByRole('radio', { name: '废单' }));
    await waitFor(() => {
      expect(within(ordersGrid()).queryByText('宁德时代')).not.toBeInTheDocument();
    });
    expect(within(ordersGrid()).getByText('浦发银行')).toBeInTheDocument();
    expect(within(ordersGrid()).queryByText('贵州茅台')).not.toBeInTheDocument();

    await user.click(screen.getByRole('radio', { name: '未成' }));
    expect(await within(ordersGrid()).findByText('宁德时代')).toBeInTheDocument();
    expect(within(ordersGrid()).getByText('平安银行')).toBeInTheDocument();
    expect(within(ordersGrid()).queryByText('浦发银行')).not.toBeInTheDocument();
    expect(within(ordersGrid()).queryByText('贵州茅台')).not.toBeInTheDocument();
  });

  test('cancel-all cancels visible open orders and leaves finished ones alone', async () => {
    const user = userEvent.setup();
    renderWithProviders(<OrderPage />);

    await screen.findByText('宁德时代');
    await user.click(screen.getByRole('button', { name: /全\s*撤/ }));

    await waitFor(async () => {
      const orders = await backend.api.listOrders({ date: 'today', acctId: 'A1001' });
      const open = orders.filter(
        (order) => order.status === 'submitted' || order.status === 'partial',
      );
      expect(open).toHaveLength(0);
      expect(
        orders.find((order) => order.orderId === 'ORD-1001')?.status,
      ).toBe('filled');
    });
    await waitFor(() => {
      const row = rowByQuantity('1,000');
      expect(within(row).getByText('已撤')).toBeInTheDocument();
    });
  });

  test('batch cancel is disabled until rows are checked and only cancels those rows', async () => {
    const user = userEvent.setup();
    renderWithProviders(<OrderPage />);

    await screen.findByText('宁德时代');
    const batch = screen.getByRole('button', { name: /批\s*撤/ });
    expect(batch).toBeDisabled();

    await user.click(within(rowByQuantity('200')).getByRole('checkbox'));
    await waitFor(() => {
      expect(batch).toBeEnabled();
    });
    await user.click(batch);

    await waitFor(async () => {
      const orders = await backend.api.listOrders({ date: 'today', acctId: 'A1001' });
      expect(orders.find((order) => order.orderId === 'ORD-1003')?.status).toBe('cancelled');
      expect(orders.find((order) => order.orderId === 'ORD-1002')?.status).toBe('partial');
    });
  });

  test('counterparty rejection shows a red inline error with a hover reason', async () => {
    const user = userEvent.setup();
    renderWithProviders(<OrderPage />);

    await fillAndSubmit({ code: '600000', price: '8.20', quantity: '5000' });
    await user.click(await screen.findByRole('button', { name: /确\s*认/ }));

    const error = await screen.findByTestId('order-error');
    expect(error).toHaveTextContent('柜台拒绝');
    expect(error).toHaveAttribute('title', expect.stringContaining('暂停交易'));
    expect(screen.queryByText('5,000')).not.toBeInTheDocument();
  });
});
