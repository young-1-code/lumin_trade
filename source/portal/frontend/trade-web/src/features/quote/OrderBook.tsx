import { Empty } from 'antd';
import { formatPpm, formatPrice, formatQty, signClass } from '../../shared/format';
import { useQuote } from '../../stores/quoteHooks';

export default function OrderBook({ code }: { code: string }) {
  const quote = useQuote(code);
  if (!quote) {
    return <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="等待行情" />;
  }

  const asks = [...quote.asks].reverse();
  return (
    <div className="order-book">
      {asks.map((level, index) => (
        <div className="book-row ask" key={`ask-${index}`}>
          <span>卖 {asks.length - index}</span>
          <span className="mono-number text-down">{formatPrice(level.price)}</span>
          <span className="mono-number">{formatQty(level.qty)}</span>
        </div>
      ))}
      <div className="book-last">
        <span className={`mono-number ${signClass(quote.changePpm)}`}>
          {formatPrice(quote.last)}
        </span>
        <span className={`mono-number ${signClass(quote.changePpm)}`}>
          {formatPpm(quote.changePpm)}
        </span>
      </div>
      {quote.bids.map((level, index) => (
        <div className="book-row bid" key={`bid-${index}`}>
          <span>买 {index + 1}</span>
          <span className="mono-number text-up">{formatPrice(level.price)}</span>
          <span className="mono-number">{formatQty(level.qty)}</span>
        </div>
      ))}
    </div>
  );
}
