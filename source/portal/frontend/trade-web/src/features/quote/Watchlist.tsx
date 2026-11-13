import type { CodeInfo } from '../../shared/types';
import { formatPercent, formatPrice, signClass } from '../../shared/format';
import { useQuote } from '../../stores/quoteHooks';
import { useUiStore } from '../../stores/ui';

interface WatchlistProps {
  codes: string[];
  codeInfos: CodeInfo[];
}

function WatchRow({ code, name }: { code: string; name: string }) {
  const quote = useQuote(code);
  const activeCode = useUiStore((state) => state.activeCode);
  const setActiveCode = useUiStore((state) => state.setActiveCode);

  return (
    <li
      className={`quote-line watch-row${activeCode === code ? ' is-active' : ''}`}
      onClick={() => setActiveCode(code)}
      role="button"
      tabIndex={0}
      onKeyDown={(event) => {
        if (event.key === 'Enter' || event.key === ' ') {
          setActiveCode(code);
        }
      }}
    >
      <span className="code-name">
        {code} {name}
      </span>
      <span className={`mono-number ${signClass(quote?.changePpm ?? 0)}`}>
        {quote ? formatPrice(quote.last) : '—'}
      </span>
      <span className={`mono-number ${signClass(quote?.changePpm ?? 0)}`}>
        {quote ? formatPercent(quote.changePpm) : '—'}
      </span>
    </li>
  );
}

export default function Watchlist({ codes, codeInfos }: WatchlistProps) {
  return (
    <ul className="watch-list">
      {codes.map((code) => (
        <WatchRow
          key={code}
          code={code}
          name={codeInfos.find((item) => item.code === code)?.name ?? ''}
        />
      ))}
    </ul>
  );
}
