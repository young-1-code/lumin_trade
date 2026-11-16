import { Button, List, Tag } from 'antd';
import { formatDateTime } from '../../shared/format';
import type { AlertLevel, RiskAlert } from '../../shared/types';

const LEVEL_COLOR: Record<AlertLevel, string> = {
  D0: 'red',
  D1: 'orange',
  D2: 'gold',
  D5: 'blue',
};

interface AlertListProps {
  alerts: RiskAlert[];
  readIds: Set<string>;
  onMarkRead(alertId: string): void;
}

export default function AlertList({ alerts, readIds, onMarkRead }: AlertListProps) {
  return (
    <List
      dataSource={alerts}
      locale={{ emptyText: '暂无告警' }}
      renderItem={(alert) => {
        const read = alert.read || readIds.has(alert.alertId);
        return (
          <List.Item
            data-testid="alert-item"
            actions={[
              read ? (
                <span className="muted" key="read">
                  已读
                </span>
              ) : (
                <Button
                  key="mark"
                  size="small"
                  type="link"
                  onClick={() => onMarkRead(alert.alertId)}
                >
                  标记已读
                </Button>
              ),
            ]}
          >
            <List.Item.Meta
              title={
                <span>
                  <Tag color={LEVEL_COLOR[alert.level]}>{alert.level}</Tag>
                  {alert.rule}
                  {alert.code ? ` · ${alert.code}` : ''}
                </span>
              }
              description={
                <span>
                  {alert.message}{' '}
                  <span className="muted mono-number">{formatDateTime(alert.ts)}</span>
                </span>
              }
            />
          </List.Item>
        );
      }}
    />
  );
}
