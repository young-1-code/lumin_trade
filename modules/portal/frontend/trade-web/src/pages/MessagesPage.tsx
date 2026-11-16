import { useEffect, useMemo, useState } from 'react';
import { Button, Radio, Space } from 'antd';
import { useRiskAlerts } from '../api/hooks';
import AlertList from '../features/risk/AlertList';
import { useUiStore } from '../stores/ui';
import type { AlertLevel } from '../shared/types';

type Filter = 'all' | AlertLevel;

const FILTER_OPTIONS: { value: Filter; label: string }[] = [
  { value: 'all', label: '全部' },
  { value: 'D0', label: 'D0' },
  { value: 'D1', label: 'D1' },
  { value: 'D2', label: 'D2' },
  { value: 'D5', label: 'D5' },
];

export default function MessagesPage() {
  const { data: alerts = [] } = useRiskAlerts();
  const setUnreadAlerts = useUiStore((state) => state.setUnreadAlerts);
  const [filter, setFilter] = useState<Filter>('all');
  const [readIds, setReadIds] = useState<Set<string>>(() => new Set());

  const unread = useMemo(
    () => alerts.filter((alert) => !alert.read && !readIds.has(alert.alertId)).length,
    [alerts, readIds],
  );

  // 页面内已读状态是本地交互态，未读数同步给顶栏铃铛与持久 store。
  useEffect(() => {
    setUnreadAlerts(unread);
  }, [unread, setUnreadAlerts]);

  const visible =
    filter === 'all' ? alerts : alerts.filter((alert) => alert.level === filter);

  const markRead = (alertId: string) => {
    setReadIds((prev) => new Set(prev).add(alertId));
  };

  const markAllRead = () => {
    setReadIds(new Set(alerts.map((alert) => alert.alertId)));
    setUnreadAlerts(0);
  };

  return (
    <div className="page messages-page">
      <div className="page-heading compact-page-heading">
        <div>
          <div className="page-eyebrow">风险中心 / RISK CENTER</div>
          <h1>消息中心</h1>
          <p>查看风控告警、交易提醒与处理状态。</p>
        </div>
        <div className="page-heading-note">需关注 {unread} 条</div>
      </div>
      <div className="grid-toolbar">
        <span className="section-title">全部消息</span>
        <Space size={12}>
          <span className="muted">
            共 {visible.length} 条，未读 {unread} 条
          </span>
          <Button size="small" disabled={unread === 0} onClick={markAllRead}>
            全部已读
          </Button>
        </Space>
      </div>
      <Radio.Group
        optionType="button"
        value={filter}
        options={FILTER_OPTIONS}
        onChange={(event) => setFilter(event.target.value as Filter)}
      />
      <AlertList alerts={visible} readIds={readIds} onMarkRead={markRead} />
    </div>
  );
}
