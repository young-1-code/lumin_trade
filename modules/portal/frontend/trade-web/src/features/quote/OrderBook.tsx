import { Empty } from 'antd';
import { formatPercent, formatPrice, formatQty, signClass } from '../../shared/format';
import { useQuote } from '../../stores/quoteHooks';

export default function OrderBook({ code }: { code: string }) {
  const quote = useQuote(code);
  if (!quote) {
    return <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="等待行情" />;
  }

  // Keep the visual contract at five levels even when an upstream snapshot has
  // fewer levels available.
  const asks = Array.from({ length: 5 }, (_, index) => quote.asks[4 - index]);
  const bids = Array.from({ length: 5 }, (_, index) => quote.bids[index]);
  const maxQuantity = Math.max(1, ...[...asks, ...bids].map((level) => level?.qty ?? 0));
  const reference = BigInt(quote.prevClose);
  const priceClass = (price: string) => signClass(Number(BigInt(price) - reference));

  return (
    <div className="order-book" aria-label={`${code} 五档盘口`}>
      <div className="book-side book-asks">
        <div className="book-column-head" aria-hidden="true"><span>档位</span><span>价格</span><span>委托量</span></div>
        {asks.map((level, index) => (
          <div className="book-row ask" key={`ask-${index}`}>
            <i className="book-depth" style={{ width: `${((level?.qty ?? 0) / maxQuantity) * 100}%` }} aria-hidden="true" />
            <span className="book-level">卖 {5 - index}</span>
            <span className={`mono-number ${level ? priceClass(level.price) : ''}`}>
              {level ? formatPrice(level.price) : '—'}
            </span>
            <span className="mono-number">{level ? formatQty(level.qty) : '—'}</span>
          </div>
        ))}
      </div>
      <div className="book-last">
        <span className={`mono-number ${signClass(quote.changePpm)}`}>
          {formatPrice(quote.last)}
        </span>
        <span className={`mono-number ${signClass(quote.changePpm)}`}>
          {formatPercent(quote.changePpm)}
        </span>
      </div>
      <div className="book-side book-bids">
        <div className="book-column-head book-bids-head" aria-hidden="true"><span>档位</span><span>价格</span><span>委托量</span></div>
        {bids.map((level, index) => (
          <div className="book-row bid" key={`bid-${index}`}>
            <i className="book-depth" style={{ width: `${((level?.qty ?? 0) / maxQuantity) * 100}%` }} aria-hidden="true" />
            <span className="book-level">买 {index + 1}</span>
            <span className={`mono-number ${level ? priceClass(level.price) : ''}`}>
              {level ? formatPrice(level.price) : '—'}
            </span>
            <span className="mono-number">{level ? formatQty(level.qty) : '—'}</span>
          </div>
        ))}
      </div>
    </div>
  );
}
