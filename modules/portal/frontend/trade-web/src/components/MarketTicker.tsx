import { useState } from 'react';
import { usePositions } from '../api/hooks';
import { formatMoney } from '../shared/format';
import { useSessionStore } from '../stores/session';

/** Account summary for the replay environment; it intentionally has no quote selector or order book. */
export default function MarketTicker() {
  const [collapsed, setCollapsed] = useState(false);
  const acctId = useSessionStore((state) => state.acctId);
  const account = useSessionStore((state) => state.accounts.find((item) => item.acctId === acctId));
  const { data } = usePositions(acctId);
  const funds = data?.funds;

  return (
    <section
      className={`account-overview${collapsed ? ' is-collapsed' : ''}`}
      aria-label="资金概览"
    >
      <button
        type="button"
        className="account-overview-heading"
        aria-expanded={!collapsed}
        aria-controls="account-overview-content"
        aria-label={collapsed ? '展开资金概览' : '收起资金概览'}
        onClick={() => setCollapsed((value) => !value)}
      >
        <span className="account-overview-heading-main">
          <strong>资金概览</strong>
          <span>
            {account?.name ?? '未选择资金账号'} · {account?.acctId ?? '—'}
          </span>
        </span>
        <span className="account-overview-toggle" aria-hidden="true">
          {collapsed ? '展开' : '收起'}
          <span className="account-overview-caret">{collapsed ? '⌄' : '⌃'}</span>
        </span>
      </button>
      <div
        id="account-overview-content"
        className="account-overview-list"
        hidden={collapsed}
      >
        <AccountMetric label="可用资金" value={funds?.available} />
        <AccountMetric label="冻结资金" value={funds?.frozen} />
        <AccountMetric label="持仓市值" value={funds?.marketValue} />
        <AccountMetric label="总资产" value={funds?.totalAsset} />
      </div>
    </section>
  );
}

function AccountMetric({ label, value }: { label: string; value?: string }) {
  return (
    <div className="account-overview-metric">
      <span>{label}</span>
      <strong className="mono-number">{value ? formatMoney(value) : '—'}</strong>
    </div>
  );
}
