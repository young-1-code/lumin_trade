import type { CodeInfo } from '../../shared/types';
import { formatPercent, formatPrice, signClass } from '../../shared/format';
import { useQuote } from '../../stores/quoteHooks';
import { useUiStore } from '../../stores/ui';

interface WatchlistProps {
  codes: string[];
  codeInfos: CodeInfo[];
}

function WatchRow({
  code,
  name,
  active,
  onSelect,
}: {
  code: string;
  name: string;
  active: boolean;
  onSelect: () => void;
}) {
  const quote = useQuote(code);

  return (
    <li
      className={`watch-row${active ? ' is-active' : ''}`}
      onClick={onSelect}
      onKeyDown={(event) => {
        if (event.key === 'Enter' || event.key === ' ') {
          event.preventDefault();
          onSelect();
        }
      }}
      role="button"
      tabIndex={0}
    >
      <span className="code-name">
        <strong>{code}</strong>
        <span>{name}</span>
      </span>
      <span className="watch-quote">
        <span className={`mono-number ${signClass(quote?.changePpm ?? 0)}`}>
          {quote ? formatPrice(quote.last) : '等待'}
        </span>
        <span className={`mono-number ${signClass(quote?.changePpm ?? 0)}`}>
          {quote ? formatPercent(quote.changePpm) : '行情'}
        </span>
      </span>
    </li>
  );
}

export default function Watchlist({ codes, codeInfos }: WatchlistProps) {
  const activeCode = useUiStore((state) => state.activeCode);
  const setActiveCode = useUiStore((state) => state.setActiveCode);

  return (
    <ul className="watch-list">
      {codes.map((code) => (
        <WatchRow
          key={code}
          code={code}
          name={codeInfos.find((item) => item.code === code)?.name ?? ''}
          active={activeCode === code}
          onSelect={() => setActiveCode(code)}
        />
      ))}
    </ul>
  );
}
