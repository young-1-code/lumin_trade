import { describe, expect, test } from 'vitest';
import { render, screen } from '@testing-library/react';
import OrderBook from './OrderBook';
import { quoteStore } from '../../stores/quoteStore';

describe('OrderBook', () => {
  test('renders a fixed five-level bid and ask book', () => {
    quoteStore.apply('BOOK-TEST', {
      code: 'BOOK-TEST',
      last: '1000000',
      prevClose: '990000',
      changePpm: 10101,
      asks: [{ price: '1001000', qty: 100 }],
      bids: [{ price: '999000', qty: 200 }],
      ts: Date.now(),
    });

    const { container } = render(<OrderBook code="BOOK-TEST" />);

    expect(container.querySelectorAll('.book-row')).toHaveLength(10);
    expect(screen.getByText('卖 5')).toBeInTheDocument();
    expect(screen.getByText('卖 1')).toBeInTheDocument();
    expect(screen.getByText('买 1')).toBeInTheDocument();
    expect(screen.getByText('买 5')).toBeInTheDocument();
    expect(screen.getAllByText('—').length).toBeGreaterThanOrEqual(6);
  });
});
