import { usePositions } from '../api/hooks';
import { formatMoney } from '../shared/format';
import { useSessionStore } from '../stores/session';

/** Account summary for the replay environment; it intentionally has no quote selector or order book. */
export default function MarketTicker() {
  const acctId = useSessionStore((state) => state.acctId);
  const account = useSessionStore((state) => state.accounts.find((item) => item.acctId === acctId));
  const { data } = usePositions(acctId);
  const funds = data?.funds;

  return (
    <section className="account-overview" aria-label="资金概览">
      <div className="account-overview-heading">
        <div>
          <strong>资金概览</strong>
          <span>{account?.name ?? '未选择资金账号'} · {account?.acctId ?? '—'}</span>
        </div>
        <span className="data-status">行情回放</span>
      </div>
      <div className="account-overview-list">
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
