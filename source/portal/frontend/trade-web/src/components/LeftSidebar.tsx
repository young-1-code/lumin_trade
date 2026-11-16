import { MenuFoldOutlined, MenuUnfoldOutlined } from '@ant-design/icons';
import { Button, Empty } from 'antd';
import { formatPercent, formatPrice, signClass } from '../shared/format';
import { usePositions } from '../api/hooks';
import { accountBizType } from '../shared/accounts';
import type { Account } from '../shared/types';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';

export default function LeftSidebar() {
  const leftCollapsed = useUiStore((state) => state.leftCollapsed);
  const toggleLeft = useUiStore((state) => state.toggleLeft);
  const setActiveCode = useUiStore((state) => state.setActiveCode);
  const activeCode = useUiStore((state) => state.activeCode);
  const acctId = useSessionStore((state) => state.acctId);
  const bizType = useSessionStore((state) => state.bizType);
  const accounts = useSessionStore((state) => state.accounts);
  const setAcct = useSessionStore((state) => state.setAcct);
  const { data: positionsData } = usePositions(acctId);
  const positions = positionsData?.positions.slice(0, 3) ?? [];
  const accountRows = accounts.filter((account) => accountBizType(account) === bizType);

  return (
    <aside className="left-sidebar" data-testid="left-sidebar">
      <div className="sidebar-toolbar">
        <Button
          type="text"
          aria-label={leftCollapsed ? '展开侧栏' : '收起侧栏'}
          icon={leftCollapsed ? <MenuUnfoldOutlined /> : <MenuFoldOutlined />}
          onClick={toggleLeft}
        />
      </div>
      {!leftCollapsed && (
        <div className="sidebar-body">
          <section className="sidebar-section">
            <div className="sidebar-section-heading">
              <h3>资金账号</h3>
              <span className="data-status">可选账号</span>
            </div>
            <ul className="account-list">
              {accountRows.map((account) => (
                <AccountRow
                  key={account.acctId}
                  account={account}
                  active={account.acctId === acctId}
                  onSelect={() => setAcct(account.acctId)}
                />
              ))}
            </ul>
          </section>
          <section className="sidebar-section">
            <h3>持仓</h3>
            {positions.length === 0 ? (
              <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="暂无持仓" />
            ) : (
              <ul className="position-list">
                {positions.map((item) => (
                  <li key={item.code} className="quote-line">
                    <button
                      className={`position-row${activeCode === item.code ? ' is-active' : ''}`}
                      type="button"
                      title="点击查看行情"
                      aria-label={`查看 ${item.codeName} ${item.code} 行情`}
                      aria-pressed={activeCode === item.code}
                      onClick={() => setActiveCode(item.code)}
                    >
                      <span className="code-name">
                        {item.code} {item.codeName}
                      </span>
                      <span className="mono-number">{formatPrice(item.last)}</span>
                      <span className={`mono-number ${signClass(item.pnlPpm)}`}>
                        {formatPercent(item.pnlPpm)}
                      </span>
                      <span className="position-row-action">查看行情</span>
                    </button>
                  </li>
                ))}
              </ul>
            )}
          </section>
        </div>
      )}
    </aside>
  );
}

function AccountRow({
  account,
  active,
  onSelect,
}: {
  account: Account;
  active: boolean;
  onSelect: () => void;
}) {
  return (
    <li>
      <button className={`account-row${active ? ' is-active' : ''}`} type="button" onClick={onSelect}>
        <span className="account-row-name">{account.name}</span>
        <span className="account-row-id mono-number">{account.acctId}</span>
      </button>
    </li>
  );
}
