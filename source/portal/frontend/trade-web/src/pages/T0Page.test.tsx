import { beforeEach, describe, expect, test } from 'vitest';
import { screen, waitFor, within } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import T0Page from './T0Page';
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

describe('T0Page', () => {
  test('lists instances and shows countdown plus charts for a running one', async () => {
    const user = userEvent.setup();
    renderWithProviders(<T0Page />);

    expect(await screen.findByText('T0-3003')).toBeInTheDocument();
    expect(screen.getAllByText('运行中').length).toBeGreaterThan(0);

    await user.click(
      await screen.findByRole('button', { name: '查看 T0 实例 T0-3002 详情' }),
    );
    const drawer = await screen.findByRole('dialog');

    expect(document.querySelector('.t0-detail-modal')).toBeInTheDocument();
    expect(within(drawer).getByText('14:50 强平倒计时')).toBeInTheDocument();
    expect(within(drawer).getByText('21,500')).toBeInTheDocument();
    expect(within(drawer).getByText(/上限 20,000/)).toBeInTheDocument();
    expect(within(drawer).getByTestId('chart-signals')).toBeInTheDocument();
    expect(within(drawer).getByTestId('chart-exposure')).toBeInTheDocument();
  });

  test('starts a loaded instance, then pause keeps the countdown running', async () => {
    const user = userEvent.setup();
    renderWithProviders(<T0Page />);

    await user.click(
      await screen.findByRole('button', { name: '查看 T0 实例 T0-3001 详情' }),
    );
    const drawer = await screen.findByRole('dialog');
    expect(within(drawer).getByText('待启动')).toBeInTheDocument();

    await user.click(within(drawer).getByRole('button', { name: /启\s*动/ }));
    await waitFor(() => {
      expect(within(screen.getByRole('dialog')).getByText('运行中')).toBeInTheDocument();
    });

    await user.click(
      within(screen.getByRole('dialog')).getByRole('button', { name: /暂\s*停/ }),
    );
    await waitFor(() => {
      expect(within(screen.getByRole('dialog')).getByText('已暂停')).toBeInTheDocument();
    });
    expect(within(screen.getByRole('dialog')).getByText('14:50 强平倒计时')).toBeInTheDocument();
  });

  test('finished instances expose no action buttons', async () => {
    const user = userEvent.setup();
    renderWithProviders(<T0Page />);

    await user.click(
      await screen.findByRole('button', { name: '查看 T0 实例 T0-3004 详情' }),
    );
    const drawer = await screen.findByRole('dialog');
    expect(within(drawer).getByText('已完成')).toBeInTheDocument();
    expect(within(drawer).queryByTestId('t0-actions')).not.toBeInTheDocument();
  });

  test('batch actions apply to the selected instances', async () => {
    const user = userEvent.setup();
    renderWithProviders(<T0Page />);

    const selectInstance = async (instanceId: string) => {
      const instanceLink = await screen.findByRole('button', {
        name: `查看 T0 实例 ${instanceId} 详情`,
      });
      const row = instanceLink.closest('[role="row"]');
      expect(row).not.toBeNull();
      await user.click(within(row as HTMLElement).getByRole('checkbox'));
    };

    await selectInstance('T0-3001');
    await selectInstance('T0-3002');
    const batchStop = await screen.findByRole('button', { name: /批量终\s*止/ });
    await waitFor(() => expect(batchStop).toBeEnabled());
    await user.click(batchStop);

    await waitFor(async () => {
      const instances = await backend.api.listInstances();
      expect(
        instances
          .filter((instance) => ['T0-3001', 'T0-3002'].includes(instance.instanceId))
          .every((instance) => instance.status === 'FINISHED'),
      ).toBe(true);
    });
  });

  test('creates a loaded T0 mother order for the current account', async () => {
    const user = userEvent.setup();
    renderWithProviders(<T0Page />);

    await user.click(await screen.findByRole('tab', { name: '创建母单' }));
    await user.clear(screen.getByLabelText('生效日期（起）'));
    await user.type(screen.getByLabelText('生效日期（起）'), '2026-11-14');
    await user.clear(screen.getByLabelText('生效日期（止）'));
    await user.type(screen.getByLabelText('生效日期（止）'), '2026-12-31');
    await user.click(screen.getByLabelText('持仓标的'));
    await user.click(await screen.findByText('600519 贵州茅台 · 可用 500'));
    await user.clear(screen.getByLabelText('底仓数量'));
    await user.type(screen.getByLabelText('底仓数量'), '1200');
    await user.click(screen.getByRole('button', { name: /提\s*交/ }));

    await waitFor(async () => {
      const instances = await backend.api.listInstances();
      const created = instances.find(
        (instance) => instance.code === '600519' && instance.baseQty === 1200,
      );
      expect(created).toBeDefined();
      expect(created?.params).toMatchObject({
        qtyPerLevel: 100,
        maxDeviationQty: 1000,
        bandLevels: 3,
        signalSource: 'builtin',
        effectiveStartDate: '2026-11-14',
        effectiveEndDate: '2026-12-31',
        endTime: '14:50',
      });
    });
    await waitFor(() => {
      expect(screen.getByRole('tab', { name: 'T0 实例列表' })).toHaveAttribute(
        'aria-selected',
        'true',
      );
    });
  });

  test('fills the T0 code and base quantity from a current holding', async () => {
    const user = userEvent.setup();
    renderWithProviders(<T0Page />, { route: '/t0?tab=create' });

    await user.click(screen.getByLabelText('持仓标的'));
    await user.click(await screen.findByText('600519 贵州茅台 · 可用 500'));

    expect(screen.getByDisplayValue('600519')).toBeInTheDocument();
    expect(screen.getByLabelText('底仓数量')).toHaveValue('500');
  });

  test('rejects an overnight intraday window', async () => {
    const user = userEvent.setup();
    renderWithProviders(<T0Page />, { route: '/t0?tab=create' });

    await user.clear(screen.getByLabelText('开始时间'));
    await user.type(screen.getByLabelText('开始时间'), '22:00');
    await user.clear(screen.getByLabelText('结束时间'));
    await user.type(screen.getByLabelText('结束时间'), '01:30');
    await user.click(screen.getByRole('button', { name: /提\s*交/ }));

    expect(
      await screen.findByText('结束时间必须晚于开始时间，按单个交易日执行'),
    ).toBeInTheDocument();
  });
});
