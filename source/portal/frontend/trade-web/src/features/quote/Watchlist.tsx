import type { CodeInfo } from '../../shared/types';

interface WatchlistProps {
  codes: string[];
  codeInfos: CodeInfo[];
}

function WatchRow({ code, name }: { code: string; name: string }) {
  return (
    <li
      className="watch-row"
    >
      <span className="code-name">
        <strong>{code}</strong>
        <span>{name}</span>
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
