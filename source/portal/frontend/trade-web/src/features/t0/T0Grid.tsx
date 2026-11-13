import { useEffect, useMemo, useState } from 'react';
import { Tag } from 'antd';
import type { ColDef, ICellRendererParams } from 'ag-grid-community';
import DataGrid from '../../components/DataGrid';
import InfoHeader from '../../components/InfoHeader';
import { T0_STATUS_TEXT } from '../../shared/constants';
import { formatPpm, formatQty, signClass } from '../../shared/format';
import type { T0Instance, T0Status } from '../../shared/types';
import { formatCountdown, msUntilForcedClose } from './countdown';

const STATUS_COLOR: Record<T0Status, string> = {
  LOADED: 'default',
  RUNNING: 'processing',
  PAUSED: 'warning',
  FINISHED: 'success',
};

const T0_COLUMN_HELP: Record<string, string> = {
  instanceId: 'T0 策略实例编号，点击蓝色编号可查看详情。',
  code: 'T0 实例对应的交易标的代码。',
  codeName: '交易标的简称。',
  status: 'T0 实例当前的运行状态。',
  baseQty: '策略开始时持有的底仓数量。',
  buyQty: '策略运行期间累计买入数量。',
  sellQty: '策略运行期间累计卖出数量。',
  netExposure: '当前净敞口方向和数量，正数为多头，负数为空头。',
  tReturnPpm: 'T0 策略当前累计收益率。',
  signalCount: '策略累计产生的交易信号数量。',
  countdown: '距离强平截止时间的剩余时间。',
};

export function t0Columns(
  now: Date,
  onInstanceClick?: (instance: T0Instance) => void,
): ColDef<T0Instance>[] {
  const columns: ColDef<T0Instance>[] = [
    {
      headerName: '实例号',
      field: 'instanceId',
      minWidth: 140,
      cellRenderer: (params: ICellRendererParams<T0Instance>) => {
        const instance = params.data;
        if (!instance || !onInstanceClick) {
          return instance?.instanceId ?? '';
        }
        return (
          <button
            type="button"
            className="grid-detail-link"
            title="点击查看 T0 详情"
            aria-label={`查看 T0 实例 ${instance.instanceId} 详情`}
            onClick={(event) => {
              event.stopPropagation();
              onInstanceClick(instance);
            }}
          >
            {instance.instanceId}
          </button>
        );
      },
    },
    { headerName: '代码', field: 'code', width: 90 },
    { headerName: '名称', field: 'codeName', width: 110 },
    {
      headerName: '状态',
      field: 'status',
      width: 100,
      cellRenderer: (params: ICellRendererParams<T0Instance>) =>
        params.data ? (
          <Tag color={STATUS_COLOR[params.data.status]}>
            {T0_STATUS_TEXT[params.data.status]}
          </Tag>
        ) : null,
    },
    {
      headerName: '底仓',
      field: 'baseQty',
      width: 90,
      valueFormatter: (params) => formatQty(params.value),
    },
    {
      headerName: '买入',
      field: 'buyQty',
      width: 90,
      valueFormatter: (params) => formatQty(params.value),
    },
    {
      headerName: '卖出',
      field: 'sellQty',
      width: 90,
      valueFormatter: (params) => formatQty(params.value),
    },
    {
      headerName: '净敞口',
      field: 'netExposure',
      width: 120,
      cellRenderer: (params: ICellRendererParams<T0Instance>) => {
        if (!params.data) {
          return null;
        }
        const { netExposure, exposureLimit, instanceId } = params.data;
        const direction = netExposure > 0 ? '多头' : netExposure < 0 ? '空头' : '中性';
        const classes = [signClass(netExposure)];
        if (exposureLimit > 0 && Math.abs(netExposure) >= exposureLimit) {
          classes.push('exposure-alert');
        }
        return (
          <span
            className={classes.filter(Boolean).join(' ')}
            data-testid={`t0-exposure-${instanceId}`}
          >
            <span className="exposure-direction">{direction}</span>
            <span className="mono-number">{formatQty(Math.abs(netExposure))}</span>
          </span>
        );
      },
    },
    {
      headerName: 'T 收益',
      field: 'tReturnPpm',
      width: 100,
      valueFormatter: (params) => formatPpm(params.value),
    },
    { headerName: '信号数', field: 'signalCount', width: 90 },
    {
      headerName: '强平倒计时',
      colId: 'countdown',
      width: 120,
      cellRenderer: (params: ICellRendererParams<T0Instance>) => {
        if (!params.data) {
          return null;
        }
        const remaining = msUntilForcedClose(now, params.data.forcedCloseAt);
        return (
          <span
            className={`countdown-cell mono-number${remaining === 0 ? ' is-over' : ''}`}
            data-testid={`t0-countdown-${params.data.instanceId}`}
            title={`${params.data.forcedCloseAt} 强平`}
          >
            {remaining === 0 ? '已到强平' : formatCountdown(remaining)}
          </span>
        );
      },
    },
  ];

  return columns.map((column) => ({
    ...column,
    headerComponent: InfoHeader,
    headerComponentParams: {
      description:
        T0_COLUMN_HELP[String(column.field ?? column.colId ?? '')] ??
        '该列用于展示 T0 策略运行信息。',
    },
  }));
}

export default function T0Grid({
  instances,
  onInstanceClick,
  onSelectionChanged,
}: {
  instances: T0Instance[];
  onInstanceClick?: (instance: T0Instance) => void;
  onSelectionChanged?: (instances: T0Instance[]) => void;
}) {
  const [now, setNow] = useState(() => new Date());

  useEffect(() => {
    // 没有实例时不跑秒表；实例变化时立即对齐一次。
    if (instances.length === 0) {
      return;
    }
    setNow(new Date());
    const timer = setInterval(() => setNow(new Date()), 1000);
    return () => clearInterval(timer);
  }, [instances.length]);

  const columns = useMemo(
    () => t0Columns(now, onInstanceClick),
    [now, onInstanceClick],
  );

  return (
    <DataGrid<T0Instance>
      columnDefs={columns}
      rowData={instances}
      selection="multiple"
      onSelectionChanged={onSelectionChanged}
      emptyText="暂无 T0 实例"
    />
  );
}
