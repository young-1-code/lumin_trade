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

function loginWithTradingAccounts(): void {
  useSessionStore.getState().login({
    user: { userId: 'U1', name: 'trader01', roles: ['trader'] },
    token: 'token-1',
    wsToken: 'ws-1',
    accounts: [
      { acctId: 'A1001', name: '自营现货账户', type: 'cash', bizType: 'spot' },
      { acctId: 'A1002', name: '两融信用账户', type: 'margin', bizType: 'margin' },
      { acctId: 'A1003', name: '期货账户', type: 'future', bizType: 'future' },
    ],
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

    expect(await screen.findByText('点击蓝色母单名称查看详情')).toBeInTheDocument();
    expect(
      await screen.findByRole('button', { name: '查看母单 茅台建仓-1112 详情' }),
    ).toBeInTheDocument();
    await user.click(await screen.findByText('茅台建仓-1112'));
    const drawer = await screen.findByRole('dialog');

    expect(document.querySelector('.parent-detail-modal')).toBeInTheDocument();
    expect(within(drawer).getByText('执行轨迹')).toBeInTheDocument();
    expect(within(drawer).getByTestId('chart-progress')).toBeInTheDocument();
    expect(within(drawer).getByText('子单')).toBeInTheDocument();
  });

  test('opens details only from the highlighted parent name', async () => {
    const user = userEvent.setup();
    renderWithProviders(<AlgoPage />, { route: '/algo' });

    await user.click(await screen.findByText('600519'));
    expect(screen.queryByRole('dialog')).not.toBeInTheDocument();

    await user.click(await screen.findByRole('button', { name: '查看母单 茅台建仓-1112 详情' }));
    expect(await screen.findByRole('dialog')).toBeInTheDocument();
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

  test('selecting a row activates toolbar actions for its state', async () => {
    const user = userEvent.setup();
    renderWithProviders(<AlgoPage />, { route: '/algo' });

    const toolbar = screen.getByTestId('algo-toolbar');
    expect(within(toolbar).getByRole('button', { name: /暂\s*停/ })).toBeDisabled();

    const parentName = await screen.findByRole('button', {
      name: '查看母单 平安银行减仓 详情',
    });
    const parentRow = parentName.closest('[role="row"]');
    expect(parentRow).not.toBeNull();
    await user.click(within(parentRow as HTMLElement).getByRole('checkbox'));

    await waitFor(() => {
      expect(within(toolbar).getByRole('button', { name: /暂\s*停/ })).toBeEnabled();
    });
    expect(within(toolbar).getByRole('button', { name: /终\s*止/ })).toBeEnabled();
    expect(within(toolbar).getByRole('button', { name: /改\s*单/ })).toBeEnabled();

    await user.click(within(toolbar).getByRole('button', { name: /暂\s*停/ }));
    await waitFor(() => {
      expect(screen.getAllByText('已暂停').length).toBeGreaterThan(0);
    });
  });

  test('batch actions apply to the selected parents', async () => {
    const user = userEvent.setup();
    renderWithProviders(<AlgoPage />, { route: '/algo' });

    const selectParent = async (name: string) => {
      const nameButton = await screen.findByRole('button', {
        name: `查看母单 ${name} 详情`,
      });
      const row = nameButton.closest('[role="row"]');
      expect(row).not.toBeNull();
      await user.click(within(row as HTMLElement).getByRole('checkbox'));
    };

    await selectParent('茅台建仓-1112');
    await selectParent('平安银行减仓');
    const batchStop = await screen.findByRole('button', { name: /批量终\s*止/ });
    await waitFor(() => expect(batchStop).toBeEnabled());
    await user.click(batchStop);

    await waitFor(async () => {
      const parents = await backend.api.listParents({});
      expect(
        parents
          .filter((parent) => ['茅台建仓-1112', '平安银行减仓'].includes(parent.name))
          .every((parent) => parent.status === 'FINISHED'),
      ).toBe(true);
    });
  });

  test('amend modal edits remaining qty, price cap and time window', async () => {
    const user = userEvent.setup();
    renderWithProviders(<AlgoPage />, { route: '/algo' });

    await user.click(await screen.findByText('平安银行减仓'));
    const drawer = await screen.findByRole('dialog');
    await user.click(within(drawer).getByRole('button', { name: /改\s*单/ }));

    const dialogs = await screen.findAllByRole('dialog');
    const modal = dialogs[dialogs.length - 1];
    const remaining = within(modal).getByLabelText('剩余量');
    expect(remaining).toHaveValue('26600');

    await user.clear(remaining);
    await user.type(remaining, '10000');
    const priceLimit = within(modal).getByLabelText('价格约束');
    await user.clear(priceLimit);
    await user.type(priceLimit, '基准价 - 0.3%');
    await user.click(within(modal).getByRole('button', { name: /确\s*定/ }));

    await waitFor(() => {
      expect(screen.queryByText('剩余量')).not.toBeInTheDocument();
    });
    const reopened = screen.getByRole('dialog');
    expect(await within(reopened).findByText('33,400')).toBeInTheDocument();
    expect(within(reopened).getByText('基准价 - 0.3%')).toBeInTheDocument();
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

  test('switches the create form to margin directions and persists the selected type', async () => {
    const user = userEvent.setup();
    loginWithTradingAccounts();
    useSessionStore.getState().setAcct('A1002');
    renderWithProviders(<AlgoPage />, { route: '/algo?tab=create' });

    const marginDirection = await screen.findByLabelText('两融方向');
    await user.click(marginDirection);
    await user.click(await screen.findByText('融资买入'));
    await user.type(screen.getByLabelText('名称'), '融资买入拆单');
    await user.type(screen.getByLabelText('代码'), '600519');
    await user.type(screen.getByLabelText('目标数量'), '1000');
    await user.click(screen.getByRole('button', { name: /提\s*交/ }));

    await waitFor(async () => {
      const parents = await backend.api.listParents({});
      const parent = parents.find((item) => item.name === '融资买入拆单');
      expect(parent?.bizType).toBe('margin');
      expect(parent?.marginType).toBe('fin_buy');
      expect(parent?.side).toBe('buy');
    });
  });

  test('import wizard flags an invalid row and skips it on submit', async () => {
    const user = userEvent.setup();
    renderWithProviders(<AlgoPage />, { route: '/algo' });

    await user.click(await screen.findByRole('button', { name: /批量导入/ }));
    const dialog = await screen.findByRole('dialog');
    const csv = within(dialog).getByLabelText('导入 CSV');
    await user.click(csv);
    await user.paste('code,side,qty\n600519,buy,100\n,buy,200');
    await user.click(within(dialog).getByRole('button', { name: /校\s*验/ }));

    expect(await within(dialog).findByText('代码无效')).toBeInTheDocument();
    expect(within(dialog).getByText('跳过 1 行错误数据')).toBeInTheDocument();
    const submit = within(dialog).getByRole('button', { name: /提\s*交/ });
    expect(submit).toBeEnabled();

    await user.click(submit);
    await waitFor(() => {
      expect(screen.queryByText('批量导入母单')).not.toBeInTheDocument();
    });
    const parents = await backend.api.listParents({});
    expect(parents.some((parent) => parent.name.startsWith('导入-600519'))).toBe(true);
    expect(parents.some((parent) => parent.name.startsWith('导入--'))).toBe(false);
  });

  test('import wizard reads rows from an uploaded csv file', async () => {
    const user = userEvent.setup();
    renderWithProviders(<AlgoPage />, { route: '/algo' });

    await user.click(await screen.findByRole('button', { name: /批量导入/ }));
    const dialog = await screen.findByRole('dialog');
    const file = new File(['code,side,qty\n600519,buy,100'], 'orders.csv', {
      type: 'text/csv',
    });

    await user.upload(within(dialog).getByLabelText('上传 CSV 文件'), file);

    await waitFor(() => {
      expect(within(dialog).getByLabelText('导入 CSV')).toHaveValue(
        'code,side,qty\n600519,buy,100',
      );
    });
  });
});
