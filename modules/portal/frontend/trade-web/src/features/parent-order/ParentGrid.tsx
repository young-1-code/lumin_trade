import { useMemo } from 'react';
import { Progress, Tag } from 'antd';
import type { ColDef, ICellRendererParams } from 'ag-grid-community';
import DataGrid from '../../components/DataGrid';
import InfoHeader from '../../components/InfoHeader';
import {
  BIZ_TEXT,
  MARGIN_TYPE_TEXT,
  PARENT_STATUS_TEXT,
  SIDE_TEXT,
} from '../../shared/constants';
import { formatPpm, formatPrice, formatQty } from '../../shared/format';
import type { ParentOrder, ParentStatus } from '../../shared/types';

const STATUS_COLOR: Record<ParentStatus, string> = {
  PENDING: 'default',
  RUNNING: 'processing',
  PAUSED: 'warning',
  FINISHED: 'success',
};

const PARENT_COLUMN_HELP: Record<string, string> = {
  name: '母单策略名称，点击蓝色名称可查看完整详情。',
  code: '母单对应的交易标的代码。',
  codeName: '交易标的简称。',
  side: '现货母单的买入或卖出方向；两融母单显示具体交易方向。',
  bizType: '母单所属的交易业务类型。',
  targetQty: '母单计划完成的总数量。',
  filledQty: '当前已经成交的数量。',
  progressPpm: '已成交数量占目标数量的比例。',
  benchmarkPrice: '算法拆单使用的参考基准价格。',
  avgPrice: '当前子单的平均成交价格。',
  slippagePpm: '平均成交价相对基准价的偏离幅度。',
  status: '母单当前所处的执行状态。',
};

export function createParentColumns(
  onNameClick?: (parent: ParentOrder) => void,
): ColDef<ParentOrder>[] {
  const columns: ColDef<ParentOrder>[] = [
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
    width: 120,
    valueFormatter: (params) => {
      const parent = params.data;
      if (parent?.bizType === 'margin' && parent.marginType) {
        return MARGIN_TYPE_TEXT[parent.marginType];
      }
      return SIDE_TEXT[params.value as keyof typeof SIDE_TEXT] ?? '';
    },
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
        <Tag
          color={params.data.controlPending ? 'processing' : STATUS_COLOR[params.data.status]}
          title={params.data.controlErrorCode ? `策略拒绝（${params.data.controlErrorCode}）` : undefined}
        >
          {PARENT_STATUS_TEXT[params.data.status]}
          {params.data.controlPending ? '（确认中）' : ''}
          {!params.data.controlPending && params.data.controlErrorCode ? `（拒绝 ${params.data.controlErrorCode}）` : ''}
        </Tag>
      ) : null,
  },
  ];

  return columns.map((column) => ({
    ...column,
    headerComponent: InfoHeader,
    headerComponentParams: {
      description:
        PARENT_COLUMN_HELP[String(column.field ?? column.colId ?? '')] ??
        '该列用于展示母单执行信息。',
    },
  }));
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
