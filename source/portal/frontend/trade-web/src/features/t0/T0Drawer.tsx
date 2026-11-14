import { useEffect, useMemo, useState } from 'react';
import { Button, Descriptions, Modal, Tag } from 'antd';
import type { ColDef } from 'ag-grid-community';
import type { EChartsOption } from 'echarts';
import { useT0Instance } from '../../api/hooks';
import Chart from '../../components/Chart';
import DataGrid from '../../components/DataGrid';
import { ORDER_STATUS_TEXT, T0_STATUS_TEXT } from '../../shared/constants';
import {
  formatDateTime,
  formatPpm,
  formatPrice,
  formatQty,
  formatSignedMoney,
  signClass,
} from '../../shared/format';
import type { ChildOrder, T0Action, T0Status } from '../../shared/types';
import { allowedT0Actions } from '../parent-order/stateMachine';
import { formatCountdown, msUntilForcedClose } from './countdown';

const ACTION_TEXT: Record<T0Action, string> = {
  start: '启动',
  pause: '暂停',
  resume: '继续',
  stop: '停止',
};

const STATUS_COLOR: Record<T0Status, string> = {
  LOADED: 'default',
  RUNNING: 'processing',
  PAUSED: 'warning',
  FINISHED: 'success',
};

const SIGNAL_SOURCE_TEXT = {
  builtin: '系统内置信号',
  ai: 'AI 外部信号',
  hybrid: '内置 + AI',
} as const;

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

export default function T0Drawer({
  instanceId,
  busy,
  onClose,
  onAction,
}: {
  instanceId: string | null;
  busy?: boolean;
  onClose(): void;
  onAction(instanceId: string, action: T0Action): void;
}) {
  const { data } = useT0Instance(instanceId);
  const instance = data?.instance;
  const [now, setNow] = useState(() => new Date());

  useEffect(() => {
    // 弹窗关闭时不跑秒表；打开时立即对齐一次，避免首秒显示旧值。
    if (!instanceId) {
      return;
    }
    setNow(new Date());
    const timer = setInterval(() => setNow(new Date()), 1000);
    return () => clearInterval(timer);
  }, [instanceId]);

  const remaining = instance
    ? msUntilForcedClose(now, instance.forcedCloseAt)
    : 0;

  const signalOption = useMemo<EChartsOption>(() => {
    const signals = data?.signals ?? [];
    const price = (value: string) => Number(value) / 10_000;
    return {
      tooltip: { trigger: 'axis' },
      legend: { data: ['买入信号', '卖出信号'] },
      grid: { left: 56, right: 24, top: 36, bottom: 28 },
      xAxis: { type: 'category', data: signals.map((signal) => formatDateTime(signal.ts)) },
      yAxis: { type: 'value', scale: true, name: '价格' },
      series: [
        {
          name: '买入信号',
          type: 'scatter',
          symbol: 'triangle',
          symbolSize: 12,
          itemStyle: { color: '#cf1322' },
          data: signals.map((signal) =>
            signal.side === 'buy' ? price(signal.price) : null,
          ),
        },
        {
          name: '卖出信号',
          type: 'scatter',
          symbol: 'triangle',
          symbolRotate: 180,
          symbolSize: 12,
          itemStyle: { color: '#389e0d' },
          data: signals.map((signal) =>
            signal.side === 'sell' ? price(signal.price) : null,
          ),
        },
      ],
    };
  }, [data]);

  const exposureOption = useMemo<EChartsOption>(() => {
    const series = data?.exposureSeries ?? [];
    return {
      tooltip: { trigger: 'axis' },
      grid: { left: 56, right: 24, top: 24, bottom: 28 },
      xAxis: { type: 'category', data: series.map((point) => formatDateTime(point.ts)) },
      yAxis: { type: 'value', name: '净敞口' },
      series: [
        {
          name: '净敞口',
          type: 'line',
          smooth: true,
          areaStyle: { opacity: 0.15 },
          data: series.map((point) => point.exposure),
        },
      ],
    };
  }, [data]);

  const actions = instance ? allowedT0Actions(instance.status) : [];

  return (
    <Modal
      open={Boolean(instanceId)}
      centered
      width="min(760px, calc(100vw - 24px))"
      className="t0-detail-modal"
      onCancel={onClose}
      footer={null}
      title={instance ? `${instance.code} ${instance.codeName}` : 'T0 详情'}
      destroyOnHidden
    >
      {instance && (
        <div className="t0-detail">
          <Descriptions column={2} size="small" bordered>
            <Descriptions.Item label="状态">
              <Tag color={STATUS_COLOR[instance.status]}>
                {T0_STATUS_TEXT[instance.status]}
              </Tag>
            </Descriptions.Item>
            <Descriptions.Item label="底仓">
              {formatQty(instance.baseQty)}
            </Descriptions.Item>
            <Descriptions.Item label="买入">{formatQty(instance.buyQty)}</Descriptions.Item>
            <Descriptions.Item label="卖出">{formatQty(instance.sellQty)}</Descriptions.Item>
            <Descriptions.Item label="敞口">
              <span className={signClass(instance.netExposure)}>
                {formatQty(Math.abs(instance.netExposure))}
              </span>
              （上限 {formatQty(instance.exposureLimit)}）
            </Descriptions.Item>
            <Descriptions.Item label="T 收益">
              {formatPpm(instance.tReturnPpm)}
            </Descriptions.Item>
            <Descriptions.Item label="盈亏">
              <span className={signClass(instance.pnl.startsWith('-') ? -1 : instance.pnl === '0' ? 0 : 1)}>
                {formatSignedMoney(instance.pnl)}
              </span>
            </Descriptions.Item>
          </Descriptions>

          <h3>策略参数</h3>
          <Descriptions column={2} size="small" bordered>
            <Descriptions.Item label="生效日期">
              {instance.params.effectiveStartDate} 至 {instance.params.effectiveEndDate}
            </Descriptions.Item>
            <Descriptions.Item label="运行时段">
              {instance.params.startTime} - {instance.params.endTime}
            </Descriptions.Item>
            <Descriptions.Item label="强平时间">
              {instance.params.forcedCloseAt}
            </Descriptions.Item>
            <Descriptions.Item label="单档下单量">
              {formatQty(instance.params.qtyPerLevel)}
            </Descriptions.Item>
            <Descriptions.Item label="日内敞口上限">
              {formatQty(instance.params.maxDeviationQty)}
            </Descriptions.Item>
            <Descriptions.Item label="买入信号阈值">
              {formatPpm(instance.params.buySignalPpm)}
            </Descriptions.Item>
            <Descriptions.Item label="卖出信号阈值">
              {formatPpm(instance.params.sellSignalPpm)}
            </Descriptions.Item>
            <Descriptions.Item label="价格保护带">
              {formatPpm(instance.params.bandStepPpm)}
            </Descriptions.Item>
            <Descriptions.Item label="网格档位">
              {instance.params.bandLevels}
            </Descriptions.Item>
            <Descriptions.Item label="置信度区间">
              {formatPpm(instance.params.confidenceLowPpm)} -{' '}
              {formatPpm(instance.params.confidenceHighPpm)}
            </Descriptions.Item>
            <Descriptions.Item label="信号有效期">
              {instance.params.signalStaleSeconds} 秒
            </Descriptions.Item>
            <Descriptions.Item label="保护触发幅度">
              {formatPpm(instance.params.panicMovePpm)}
            </Descriptions.Item>
            <Descriptions.Item label="信号源">
              {SIGNAL_SOURCE_TEXT[instance.params.signalSource]}
            </Descriptions.Item>
          </Descriptions>

          <h3>{instance.forcedCloseAt} 强平倒计时</h3>
          <div
            className={`countdown mono-number${remaining === 0 ? ' is-over' : ''}`}
            data-testid="t0-countdown"
          >
            {remaining === 0 ? '已到强平时间' : formatCountdown(remaining)}
          </div>

          {actions.length > 0 && (
            <div className="drawer-actions" data-testid="t0-actions">
              {actions.map((action) => (
                <Button
                  key={action}
                  type={action === 'stop' ? 'default' : 'primary'}
                  danger={action === 'stop'}
                  loading={busy}
                  onClick={() => onAction(instance.instanceId, action)}
                >
                  {ACTION_TEXT[action]}
                </Button>
              ))}
            </div>
          )}

          <h3>信号与成交</h3>
          <Chart testId="chart-signals" option={signalOption} height={220} />

          <h3>净敞口曲线</h3>
          <Chart testId="chart-exposure" option={exposureOption} height={200} />

          <h3>子单</h3>
          <DataGrid<ChildOrder>
            columnDefs={CHILD_COLUMNS}
            rowData={data?.children ?? []}
            emptyText="暂无子单"
          />
        </div>
      )}
    </Modal>
  );
}
