import { describe, expect, test } from 'vitest';
import { render, screen, within } from '@testing-library/react';
import TickList from './TickList';
import { formatDateTime } from '../../shared/format';
import { quoteStore } from '../../stores/quoteStore';

describe('TickList', () => {
  test('shows newest ticks first with price, qty, side and synthetic hint', () => {
    quoteStore.pushTick('600519', {
      ts: new Date('2026-11-09T09:31:05').getTime(),
      price: '16880000',
      qty: 300,
      side: 'buy',
      synthetic: true,
    });
    quoteStore.pushTick('600519', {
      ts: new Date('2026-11-09T09:31:06').getTime(),
      price: '16870000',
      qty: 200,
      side: 'sell',
      synthetic: true,
    });

    render(<TickList code="600519" />);

    const rows = screen.getAllByTestId('tick-row');
    expect(rows).toHaveLength(2);
    expect(within(rows[0]).getByText('1687.00')).toBeInTheDocument();
    expect(within(rows[0]).getByText('200')).toBeInTheDocument();
    expect(within(rows[0]).getByText('卖')).toBeInTheDocument();
    expect(within(rows[0]).getByText(formatDateTime(new Date('2026-11-09T09:31:06').getTime())))
      .toBeInTheDocument();
    expect(within(rows[1]).getByText('买')).toBeInTheDocument();
    expect(screen.getByText('V1 合成')).toBeInTheDocument();
  });

  test('shows an empty hint before the first tick arrives', () => {
    render(<TickList code="000000" />);
    expect(screen.getByText('等待逐笔成交')).toBeInTheDocument();
  });
});
