import { Progress, Tag } from 'antd';
import type { ColDef, ICellRendererParams } from 'ag-grid-community';
import DataGrid from '../../components/DataGrid';
import { BIZ_TEXT, PARENT_STATUS_TEXT, SIDE_TEXT } from '../../shared/constants';
import { formatPpm, formatPrice, formatQty } from '../../shared/format';
import type { ParentOrder, ParentStatus } from '../../shared/types';

const STATUS_COLOR: Record<ParentStatus, string> = {
  PENDING: 'default',
  RUNNING: 'processing',
  PAUSED: 'warning',
  FINISHED: 'success',
};

export const PARENT_COLUMNS: ColDef<ParentOrder>[] = [
  { headerName: '名称', field: 'name', minWidth: 130 },
  { headerName: '代码', field: 'code', width: 90 },
  { headerName: '名称', field: 'codeName', width: 110 },
  {
    headerName: '方向',
    field: 'side',
    width: 70,
    valueFormatter: (params) => SIDE_TEXT[params.value as keyof typeof SIDE_TEXT] ?? '',
  },
  {
    headerName: '业务',
    field: 'bizType',
    width: 80,
    valueFormatter: (params) => BIZ_TEXT[params.value as keyof typeof BIZ_TEXT] ?? '',
  },
  {
    headerName: '目标量',
    field: 'targetQty',
    width: 100,
    valueFormatter: (params) => formatQty(params.value),
  },
  {
    headerName: '已成交',
    field: 'filledQty',
    width: 100,
    valueFormatter: (params) => formatQty(params.value),
  },
  {
    headerName: '进度',
    field: 'progressPpm',
    width: 130,
    cellRenderer: (params: ICellRendererParams<ParentOrder>) =>
      params.data ? (
        <Progress
          percent={Math.min(100, params.data.progressPpm / 10_000)}
          size="small"
        />
      ) : null,
  },
  {
    headerName: '基准价',
    field: 'benchmarkPrice',
    width: 100,
    valueFormatter: (params) => formatPrice(params.value),
  },
  {
    headerName: '均价',
    field: 'avgPrice',
    width: 100,
    valueFormatter: (params) => formatPrice(params.value),
  },
  {
    headerName: '滑点',
    field: 'slippagePpm',
    width: 100,
    valueFormatter: (params) => formatPpm(params.value),
  },
  {
    headerName: '状态',
    field: 'status',
    width: 100,
    cellRenderer: (params: ICellRendererParams<ParentOrder>) =>
      params.data ? (
        <Tag color={STATUS_COLOR[params.data.status]}>
          {PARENT_STATUS_TEXT[params.data.status]}
        </Tag>
      ) : null,
  },
];

export default function ParentGrid({
  parents,
  onRowClick,
  onSelectionChanged,
}: {
  parents: ParentOrder[];
  onRowClick?: (parent: ParentOrder) => void;
  onSelectionChanged?: (parents: ParentOrder[]) => void;
}) {
  return (
    <DataGrid<ParentOrder>
      columnDefs={PARENT_COLUMNS}
      rowData={parents}
      selection="single"
      onSelectionChanged={onSelectionChanged}
      onRowClicked={onRowClick}
      emptyText="暂无母单"
    />
  );
}
