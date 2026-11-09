import { Tag } from 'antd';
import type { ColDef, ICellRendererParams } from 'ag-grid-community';
import DataGrid from '../../components/DataGrid';
import { T0_STATUS_TEXT } from '../../shared/constants';
import { formatPpm, formatQty } from '../../shared/format';
import type { T0Instance, T0Status } from '../../shared/types';

const STATUS_COLOR: Record<T0Status, string> = {
  LOADED: 'default',
  RUNNING: 'processing',
  PAUSED: 'warning',
  FINISHED: 'success',
};

export const T0_COLUMNS: ColDef<T0Instance>[] = [
  { headerName: '实例号', field: 'instanceId', minWidth: 110 },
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
    width: 100,
    valueFormatter: (params) => formatQty(params.value),
  },
  {
    headerName: 'T 收益',
    field: 'tReturnPpm',
    width: 100,
    valueFormatter: (params) => formatPpm(params.value),
  },
  { headerName: '信号数', field: 'signalCount', width: 90 },
  { headerName: '强平时间', field: 'forcedCloseAt', width: 100 },
];

export default function T0Grid({
  instances,
  onRowClick,
}: {
  instances: T0Instance[];
  onRowClick?: (instance: T0Instance) => void;
}) {
  return (
    <DataGrid<T0Instance>
      columnDefs={T0_COLUMNS}
      rowData={instances}
      onRowClicked={onRowClick}
      emptyText="暂无 T0 实例"
    />
  );
}
