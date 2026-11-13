import { useMemo } from 'react';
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

export function createParentColumns(
  onNameClick?: (parent: ParentOrder) => void,
): ColDef<ParentOrder>[] {
  return [
  {
    headerName: '名称',
    field: 'name',
    minWidth: 160,
    cellRenderer: (params: ICellRendererParams<ParentOrder>) => {
      const parent = params.data;
      if (!parent || !onNameClick) {
        return parent?.name ?? '';
      }
      return (
        <button
          type="button"
          className="parent-name-link"
          title="点击查看母单详情"
          aria-label={`查看母单 ${parent.name} 详情`}
          onClick={(event) => {
            event.stopPropagation();
            onNameClick(parent);
          }}
        >
          {parent.name}
        </button>
      );
    },
  },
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
}

export const PARENT_COLUMNS: ColDef<ParentOrder>[] = createParentColumns();

export default function ParentGrid({
  parents,
  onNameClick,
  onSelectionChanged,
}: {
  parents: ParentOrder[];
  onNameClick?: (parent: ParentOrder) => void;
  onSelectionChanged?: (parents: ParentOrder[]) => void;
}) {
  const columnDefs = useMemo(
    () => createParentColumns(onNameClick),
    [onNameClick],
  );

  return (
    <DataGrid<ParentOrder>
      columnDefs={columnDefs}
      rowData={parents}
      selection="multiple"
      onSelectionChanged={onSelectionChanged}
      emptyText="暂无母单"
    />
  );
}
