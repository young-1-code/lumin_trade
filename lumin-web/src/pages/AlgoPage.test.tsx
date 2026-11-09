import { beforeEach, describe, expect, test } from 'vitest';
import { screen, waitFor, within } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import AlgoPage from './AlgoPage';
import { backend } from '../api';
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

beforeEach(() => {
  backend.reset();
  sessionStorage.clear();
  login();
});

describe('AlgoPage', () => {
  test('lists parents and opens a drawer with chart and child orders', async () => {
    const user = userEvent.setup();
    renderWithProviders(<AlgoPage />, { route: '/algo' });

    await user.click(await screen.findByText('茅台建仓-1112'));
    const drawer = await screen.findByRole('dialog');

    expect(within(drawer).getByText('执行轨迹')).toBeInTheDocument();
    expect(within(drawer).getByTestId('chart-progress')).toBeInTheDocument();
    expect(within(drawer).getByText('子单')).toBeInTheDocument();
  });

  test('pauses a running parent and hides actions for finished ones', async () => {
    const user = userEvent.setup();
    renderWithProviders(<AlgoPage />, { route: '/algo' });

    await user.click(await screen.findByText('平安银行减仓'));
    const drawer = await screen.findByRole('dialog');
    await user.click(within(drawer).getByRole('button', { name: /暂\s*停/ }));

    await waitFor(() => {
      expect(within(screen.getByRole('dialog')).getByText('已暂停')).toBeInTheDocument();
    });

    await user.click(within(drawer).getByRole('button', { name: 'Close' }));
    await waitFor(() => {
      expect(screen.queryByRole('dialog')).not.toBeInTheDocument();
    });

    await user.click(await screen.findByText('ETF 调仓'));
    const finishedDrawer = await screen.findByRole('dialog');
    expect(within(finishedDrawer).getByText('已完成')).toBeInTheDocument();
    expect(within(finishedDrawer).queryByTestId('parent-actions')).not.toBeInTheDocument();
  });

  test('create form validates required fields and adds a pending parent', async () => {
    const user = userEvent.setup();
    renderWithProviders(<AlgoPage />, { route: '/algo?tab=create' });

    await user.click(screen.getByRole('button', { name: /提\s*交/ }));
    expect(await screen.findByText('请输入名称')).toBeInTheDocument();
    expect(await screen.findByText('请输入目标数量')).toBeInTheDocument();

    await user.type(screen.getByLabelText('名称'), '测试母单-01');
    await user.type(screen.getByLabelText('代码'), '600519');
    await user.type(screen.getByLabelText('目标数量'), '1000');
    await user.click(screen.getByRole('button', { name: /提\s*交/ }));

    expect(await screen.findByText('测试母单-01')).toBeInTheDocument();
    expect(screen.getAllByText('待启动').length).toBeGreaterThan(0);
  });

  test('import wizard flags an invalid row and disables submit', async () => {
    const user = userEvent.setup();
    renderWithProviders(<AlgoPage />, { route: '/algo' });

    await user.click(await screen.findByRole('button', { name: /批量导入/ }));
    const dialog = await screen.findByRole('dialog');
    const csv = within(dialog).getByLabelText('导入 CSV');
    await user.click(csv);
    await user.paste('code,side,qty\n600519,buy,100\n,buy,200');
    await user.click(within(dialog).getByRole('button', { name: /校\s*验/ }));

    expect(await within(dialog).findByText('代码无效')).toBeInTheDocument();
    expect(within(dialog).getByRole('button', { name: /提\s*交/ })).toBeDisabled();
  });
});
