import { formatPercent, formatPrice, signClass } from '../shared/format';
import { useQuote } from '../stores/quoteHooks';
import { useUiStore } from '../stores/ui';
import { useBoot } from '../api/hooks';

function QuoteCard({ code, name, active, onSelect }: {
  code: string;
  name: string;
  active: boolean;
  onSelect: () => void;
}) {
  const quote = useQuote(code);
  const sign = signClass(quote?.changePpm ?? 0);

  return (
    <button
      className={`market-ticker-card${active ? ' is-active' : ''}`}
      type="button"
      onClick={onSelect}
      aria-label={`${name} ${code}`}
    >
      <span className="market-ticker-name">
        <strong>{name}</strong>
        <small>{code}</small>
      </span>
      <span className={`market-ticker-price mono-number ${sign}`}>
        {quote ? formatPrice(quote.last) : '等待'}
      </span>
      <span className={`market-ticker-change mono-number ${sign}`}>
        {quote ? formatPercent(quote.changePpm) : '行情连接中'}
      </span>
    </button>
  );
}

/** Compact quote strip for the captured replay; it intentionally has no order book. */
export default function MarketTicker() {
  const { data: boot } = useBoot();
  const activeCode = useUiStore((state) => state.activeCode);
  const setActiveCode = useUiStore((state) => state.setActiveCode);
  const codeInfos = boot?.codes ?? [];
  const codes = boot?.watchlist ?? [];

  if (codes.length === 0) {
    return null;
  }

  return (
    <section className="market-ticker" aria-label="行情回放">
      <div className="market-ticker-heading">
        <div>
          <strong>行情回放</strong>
          <span>公开日线样本 · 循环播放</span>
        </div>
        <span className="data-status">无盘口</span>
      </div>
      <div className="market-ticker-list">
        {codes.map((code) => (
          <QuoteCard
            key={code}
            code={code}
            name={codeInfos.find((item) => item.code === code)?.name ?? code}
            active={activeCode === code}
            onSelect={() => setActiveCode(code)}
          />
        ))}
      </div>
    </section>
  );
}
