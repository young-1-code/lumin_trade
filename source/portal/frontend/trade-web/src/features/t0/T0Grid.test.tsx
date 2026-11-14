import { afterEach, describe, expect, test, vi } from 'vitest';
import { act, render, screen } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import T0Grid from './T0Grid';
import type { T0Instance } from '../../shared/types';

function instance(overrides: Partial<T0Instance> = {}): T0Instance {
  return {
    instanceId: 'T0-1',
    code: '600519',
    codeName: '贵州茅台',
    acctId: 'A1001',
    status: 'RUNNING',
    baseQty: 1_000,
    buyQty: 0,
    sellQty: 0,
    netExposure: 0,
    exposureLimit: 10_000,
    tReturnPpm: 0,
    pnl: '0',
    signalCount: 0,
    forcedCloseAt: '14:50',
    params: {
      effectiveStartDate: '2026-01-01',
      effectiveEndDate: '2026-12-31',
      startTime: '09:30',
      endTime: '14:30',
      buySignalPpm: 1000,
      sellSignalPpm: 1000,
      qtyPerLevel: 100,
      maxDeviationQty: 10000,
      bandStepPpm: 10000,
      bandLevels: 3,
      confidenceLowPpm: 600000,
      confidenceHighPpm: 750000,
      signalStaleSeconds: 180,
      panicMovePpm: 20000,
      forcedCloseAt: '14:50',
      signalSource: 'builtin',
    },
    updatedAt: Date.now(),
    ...overrides,
  };
}

afterEach(() => {
  vi.useRealTimers();
});

describe('T0Grid', () => {
  test('explains a column when its info icon is clicked', async () => {
    const user = userEvent.setup();
    render(<T0Grid instances={[instance()]} />);

    await user.click(screen.getByRole('button', { name: '代码说明' }));
    expect(await screen.findByText('T0 实例对应的交易标的代码。')).toBeInTheDocument();
  });

  test('colors positive exposure red and negative exposure green', () => {
    render(
      <T0Grid
        instances={[
          instance({ instanceId: 'T0-LONG', netExposure: 1_500 }),
          instance({ instanceId: 'T0-SHORT', netExposure: -800 }),
        ]}
      />,
    );

    expect(screen.getByTestId('t0-exposure-T0-LONG').className).toContain('text-up');
    expect(screen.getByTestId('t0-exposure-T0-SHORT').className).toContain('text-down');
    expect(screen.getByTestId('t0-exposure-T0-LONG')).toHaveTextContent('1,500');
    expect(screen.getByTestId('t0-exposure-T0-SHORT')).toHaveTextContent('800');
  });

  test('renders T0 pnl with a sign and direction color', () => {
    render(
      <T0Grid
        instances={[
          instance({ instanceId: 'T0-PROFIT', pnl: '123450000' }),
          instance({ instanceId: 'T0-LOSS', pnl: '-80000000' }),
        ]}
      />,
    );

    expect(screen.getByTestId('t0-pnl-T0-PROFIT')).toHaveTextContent('+12,345.00');
    expect(screen.getByTestId('t0-pnl-T0-PROFIT').className).toContain('text-up');
    expect(screen.getByTestId('t0-pnl-T0-LOSS')).toHaveTextContent('-8,000.00');
    expect(screen.getByTestId('t0-pnl-T0-LOSS').className).toContain('text-down');
  });

  test('marks exposure at or beyond the limit for blinking', () => {
    render(
      <T0Grid
        instances={[
          instance({ instanceId: 'T0-AT', netExposure: 10_000 }),
          instance({ instanceId: 'T0-OVER', netExposure: -12_000 }),
          instance({ instanceId: 'T0-BELOW', netExposure: 9_999 }),
        ]}
      />,
    );

    expect(screen.getByTestId('t0-exposure-T0-AT').className).toContain('exposure-alert');
    expect(screen.getByTestId('t0-exposure-T0-OVER').className).toContain('exposure-alert');
    expect(screen.getByTestId('t0-exposure-T0-BELOW').className).not.toContain('exposure-alert');
  });

  test('shows a per-row forced-close countdown that ticks every second', () => {
    vi.useFakeTimers();
    vi.setSystemTime(new Date('2026-11-09T14:00:00'));
    render(<T0Grid instances={[instance({ instanceId: 'T0-C' })]} />);

    expect(screen.getByTestId('t0-countdown-T0-C').textContent).toBe('00:50:00');

    act(() => {
      vi.advanceTimersByTime(1_000);
    });

    expect(screen.getByTestId('t0-countdown-T0-C').textContent).toBe('00:49:59');
  });

  test('marks the row countdown as over once the close time has passed', () => {
    vi.useFakeTimers();
    vi.setSystemTime(new Date('2026-11-09T14:51:00'));
    render(<T0Grid instances={[instance({ instanceId: 'T0-OVERDUE' })]} />);

    const cell = screen.getByTestId('t0-countdown-T0-OVERDUE');
    expect(cell.textContent).toBe('已到强平');
    expect(cell.className).toContain('is-over');
  });
});
