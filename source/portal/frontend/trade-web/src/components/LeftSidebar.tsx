import { MenuFoldOutlined, MenuUnfoldOutlined } from '@ant-design/icons';
import { Button, Empty } from 'antd';
import { formatPercent, formatPrice, signClass } from '../shared/format';
import { useBoot, usePositions } from '../api/hooks';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';
import Watchlist from '../features/quote/Watchlist';

export default function LeftSidebar() {
  const leftCollapsed = useUiStore((state) => state.leftCollapsed);
  const toggleLeft = useUiStore((state) => state.toggleLeft);
  const acctId = useSessionStore((state) => state.acctId);
  const { data: boot } = useBoot();
  const { data: positionsData } = usePositions(acctId);
  const positions = positionsData?.positions.slice(0, 3) ?? [];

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
              <h3>自选</h3>
              <span className="data-status">行情未接入</span>
            </div>
            <Watchlist codes={boot?.watchlist ?? []} codeInfos={boot?.codes ?? []} />
          </section>
          <section className="sidebar-section">
            <h3>持仓</h3>
            {positions.length === 0 ? (
              <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="暂无持仓" />
            ) : (
              <ul className="position-list">
                {positions.map((item) => (
                  <li key={item.code} className="quote-line">
                    <span className="code-name">
                      {item.code} {item.codeName}
                    </span>
                    <span className="mono-number">{formatPrice(item.last)}</span>
                    <span className={`mono-number ${signClass(item.pnlPpm)}`}>
                      {formatPercent(item.pnlPpm)}
                    </span>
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
