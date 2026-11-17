import { useMemo } from 'react';
import { Button, Descriptions, Modal, Progress, Tag } from 'antd';
import type { ColDef } from 'ag-grid-community';
import type { EChartsOption } from 'echarts';
import { useParent } from '../../api/hooks';
import Chart from '../../components/Chart';
import DataGrid from '../../components/DataGrid';
import {
  BIZ_TEXT,
  MARGIN_TYPE_TEXT,
  ORDER_STATUS_TEXT,
  PARENT_ACTION_TEXT,
  PARENT_STATUS_TEXT,
  SIDE_TEXT,
} from '../../shared/constants';
import { formatDateTime, formatPpm, formatPrice, formatQty } from '../../shared/format';
import type { ChildOrder, ParentAction, ParentStatus } from '../../shared/types';
import { allowedActions } from './stateMachine';

const STATUS_COLOR: Record<ParentStatus, string> = {
  PENDING: 'default',
  RUNNING: 'processing',
  PAUSED: 'warning',
  FINISHED: 'success',
};

const CHILD_COLUMNS: ColDef<ChildOrder>[] = [
  { headerName: '委托号', field: 'orderId', minWidth: 110 },
  {
    headerName: '价格',
    field: 'price',
    width: 100,
    valueFormatter: (params) => (params.value ? formatPrice(params.value) : '市价'),
  },
  {
    headerName: '数量',
    field: 'quantity',
    width: 90,
    valueFormatter: (params) => formatQty(params.value),
  },
  {
    headerName: '已成',
    field: 'filledQty',
    width: 80,
    valueFormatter: (params) => formatQty(params.value),
  },
  {
    headerName: '状态',
    field: 'status',
    width: 100,
    valueFormatter: (params) =>
      ORDER_STATUS_TEXT[params.value as keyof typeof ORDER_STATUS_TEXT] ?? '',
  },
  {
    headerName: '时间',
    field: 'createdAt',
    width: 100,
    valueFormatter: (params) => formatDateTime(params.value),
  },
];

export default function ParentDrawer({
  parentId,
  busy,
  onClose,
  onAction,
}: {
  parentId: string | null;
  busy?: boolean;
  onClose(): void;
  onAction(parentId: string, action: ParentAction): void;
}) {
  const { data } = useParent(parentId);
  const parent = data?.parent;

  const chartOption = useMemo<EChartsOption>(() => {
    const series = data?.progressSeries ?? [];
    return {
      tooltip: { trigger: 'axis' },
      legend: { data: ['累计成交', '基准价'] },
      grid: { left: 56, right: 56, top: 36, bottom: 28 },
      xAxis: { type: 'category', data: series.map((point) => formatDateTime(point.ts)) },
      yAxis: [
        { type: 'value', name: '成交(股)' },
        { type: 'value', name: '价格', scale: true },
      ],
      series: [
        { name: '累计成交', type: 'line', smooth: true, data: series.map((point) => point.filled) },
        {
          name: '基准价',
          type: 'line',
          yAxisIndex: 1,
          data: series.map((point) => Number(point.benchmark) / 10_000),
        },
      ],
    };
  }, [data]);

  const actions = parent ? allowedActions(parent.status) : [];

  return (
    <Modal
      open={Boolean(parentId)}
      centered
      width="min(760px, calc(100vw - 24px))"
      className="parent-detail-modal"
      onCancel={onClose}
      footer={null}
      title={parent?.name ?? '母单详情'}
      destroyOnHidden
    >
      {parent && (
        <div className="parent-detail">
          <Descriptions column={2} size="small" bordered>
            <Descriptions.Item label="状态">
              <Tag
                color={parent.controlPending ? 'processing' : STATUS_COLOR[parent.status]}
                title={parent.controlErrorCode ? `策略拒绝（${parent.controlErrorCode}）` : undefined}
              >
                {PARENT_STATUS_TEXT[parent.status]}
                {parent.controlPending ? '（确认中）' : ''}
              </Tag>
              {!parent.controlPending && parent.controlErrorCode && (
                <Tag color="error">策略拒绝（{parent.controlErrorCode}）</Tag>
              )}
            </Descriptions.Item>
            <Descriptions.Item label="标的">
              {parent.code} {parent.codeName}
            </Descriptions.Item>
            <Descriptions.Item label="方向">{SIDE_TEXT[parent.side]}</Descriptions.Item>
            {parent.bizType === 'margin' && parent.marginType && (
              <Descriptions.Item label="两融方向">
                {MARGIN_TYPE_TEXT[parent.marginType]}
              </Descriptions.Item>
            )}
            <Descriptions.Item label="业务">{BIZ_TEXT[parent.bizType]}</Descriptions.Item>
            <Descriptions.Item label="目标量">
              {formatQty(parent.targetQty)}
            </Descriptions.Item>
            <Descriptions.Item label="已成交">
              {formatQty(parent.filledQty)}
            </Descriptions.Item>
            <Descriptions.Item label="基准价">
              {formatPrice(parent.benchmarkPrice)}
            </Descriptions.Item>
            <Descriptions.Item label="均价">{formatPrice(parent.avgPrice)}</Descriptions.Item>
            <Descriptions.Item label="滑点">
              {formatPpm(parent.slippagePpm)}
            </Descriptions.Item>
            <Descriptions.Item label="进度">
              <Progress
                percent={Math.min(100, parent.progressPpm / 10_000)}
                size="small"
              />
            </Descriptions.Item>
          </Descriptions>

          {actions.length > 0 && (
            <div className="drawer-actions" data-testid="parent-actions">
              {actions.map((action) => (
                <Button
                  key={action}
                  type={action === 'stop' ? 'default' : 'primary'}
                  danger={action === 'stop'}
                  loading={busy}
                  disabled={Boolean(parent.controlPending)}
                  onClick={() => onAction(parent.parentId, action)}
                >
                  {PARENT_ACTION_TEXT[action]}
                </Button>
              ))}
            </div>
          )}

          <h3>执行轨迹</h3>
          <Chart testId="chart-progress" option={chartOption} height={240} />

          <h3>子单</h3>
          <DataGrid<ChildOrder>
            columnDefs={CHILD_COLUMNS}
            rowData={data?.children ?? []}
            emptyText="暂无子单"
          />

          <h3>信号参数</h3>
          <Descriptions column={1} size="small">
            {Object.entries(parent.signalParams).map(([key, value]) => (
              <Descriptions.Item key={key} label={key}>
                {value}
              </Descriptions.Item>
            ))}
          </Descriptions>
        </div>
      )}
    </Modal>
  );
}
