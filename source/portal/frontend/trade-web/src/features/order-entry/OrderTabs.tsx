import { useMemo, useState } from 'react';
import { useQueryClient } from '@tanstack/react-query';
import { Button, Empty, Radio, Tabs, message } from 'antd';
import type { ColDef, ICellRendererParams } from 'ag-grid-community';
import { api } from '../../api';
import { queryKeys, useFills, useOrders, usePositions } from '../../api/hooks';
import DataGrid from '../../components/DataGrid';
import { ORDER_STATUS_TEXT, SIDE_TEXT } from '../../shared/constants';
import {
  formatDateTime,
  formatMoney,
  formatPercent,
  formatPrice,
  formatQty,
  signClass,
} from '../../shared/format';
import type { Fill, Order, OrderStatus, Position } from '../../shared/types';
import { useSessionStore } from '../../stores/session';
import { useUiStore } from '../../stores/ui';

/** 委托页工具条过滤：全部 / 未成（仍可撤）/ 废单（柜台拒绝）。 */
type OrderFilter = 'all' | 'open' | 'rejected';

/** 未完成、仍可撤：待报、已报、部分成交。 */
const OPEN_STATUSES: OrderStatus[] = ['pending', 'submitted', 'partial'];

const isOpenOrder = (order: Order): boolean => OPEN_STATUSES.includes(order.status);

function sideClass(side: string | null | undefined): string {
  if (side === 'buy') {
    return 'text-up';
  }
  if (side === 'sell') {
    return 'text-down';
  }
  return '';
}

function orderColumns(onCancel: (order: Order) => void): ColDef<Order>[] {
  return [
    {
      headerName: '时间',
      field: 'createdAt',
      minWidth: 88,
      flex: 1.1,
      valueFormatter: (params) => formatDateTime(params.value),
    },
    {
      headerName: '代码',
      field: 'code',
      minWidth: 72,
      cellClassRules: {
        'cell-rejected': (params) => params.data?.status === 'rejected',
      },
    },
    {
      headerName: '名称',
      field: 'codeName',
      minWidth: 72,
      cellClassRules: {
        'cell-rejected': (params) => params.data?.status === 'rejected',
      },
    },
    {
      headerName: '方向',
      field: 'side',
      minWidth: 56,
      maxWidth: 72,
      valueFormatter: (params) => SIDE_TEXT[params.value as keyof typeof SIDE_TEXT] ?? '',
      cellClass: (params) => sideClass(params.value as string | null),
    },
    {
      headerName: '价格',
      field: 'price',
      minWidth: 72,
      valueFormatter: (params) => (params.value ? formatPrice(params.value) : '市价'),
    },
    {
      headerName: '数量',
      field: 'quantity',
      minWidth: 64,
      valueFormatter: (params) => formatQty(params.value),
    },
    {
      headerName: '状态',
      field: 'status',
      minWidth: 72,
      valueFormatter: (params) =>
        ORDER_STATUS_TEXT[params.value as OrderStatus] ?? params.value,
      cellClassRules: {
        'cell-rejected': (params) => params.data?.status === 'rejected',
      },
      tooltipValueGetter: (params) => params.data?.rejectReason ?? '',
    },
    {
      headerName: '操作',
      colId: 'cancel',
      minWidth: 64,
      maxWidth: 80,
      sortable: false,
      cellRenderer: (params: ICellRendererParams<Order>) => {
        const order = params.data;
        if (!order || !isOpenOrder(order)) {
          return null;
        }
        return (
          <Button type="link" size="small" onClick={() => onCancel(order)}>
            撤单
          </Button>
        );
      },
    },
  ];
}

const FILL_COLUMNS: ColDef<Fill>[] = [
  {
    headerName: '时间',
    field: 'tradedAt',
    minWidth: 88,
    flex: 1.1,
    valueFormatter: (params) => formatDateTime(params.value),
  },
  { headerName: '代码', field: 'code', minWidth: 72 },
  { headerName: '名称', field: 'codeName', minWidth: 72 },
  {
    headerName: '方向',
    field: 'side',
    minWidth: 56,
    maxWidth: 72,
    valueFormatter: (params) => SIDE_TEXT[params.value as keyof typeof SIDE_TEXT] ?? '',
    cellClass: (params) => sideClass(params.value as string | null),
  },
  {
    headerName: '成交价',
    field: 'price',
    minWidth: 72,
    valueFormatter: (params) => formatPrice(params.value),
  },
  {
    headerName: '数量',
    field: 'quantity',
    minWidth: 64,
    valueFormatter: (params) => formatQty(params.value),
  },
  {
    headerName: '金额',
    field: 'amount',
    minWidth: 96,
    flex: 1.2,
    valueFormatter: (params) => formatMoney(params.value),
  },
];

const POSITION_COLUMNS: ColDef<Position>[] = [
  { headerName: '代码', field: 'code', minWidth: 72 },
  { headerName: '名称', field: 'codeName', minWidth: 72 },
  {
    headerName: '持仓',
    field: 'qty',
    minWidth: 64,
    valueFormatter: (params) => formatQty(params.value),
  },
  {
    headerName: '可用',
    field: 'availableQty',
    minWidth: 64,
    valueFormatter: (params) => formatQty(params.value),
  },
  {
    headerName: '成本',
    field: 'avgCost',
    minWidth: 72,
    valueFormatter: (params) => formatPrice(params.value),
  },
  {
    headerName: '现价',
    field: 'last',
    minWidth: 72,
    valueFormatter: (params) => formatPrice(params.value),
  },
  {
    headerName: '盈亏比例',
    field: 'pnlPpm',
    minWidth: 80,
    valueFormatter: (params) => formatPercent(params.data?.pnlPpm ?? 0),
    cellClass: (params) => signClass(params.data?.pnlPpm ?? 0),
  },
  {
    headerName: '盈亏',
    field: 'pnl',
    minWidth: 96,
    flex: 1.2,
    valueFormatter: (params) => formatMoney(params.value),
    cellClass: (params) => signClass(params.data?.pnlPpm ?? 0),
  },
  {
    headerName: '市值',
    field: 'marketValue',
    minWidth: 96,
    flex: 1.3,
    valueFormatter: (params) => formatMoney(params.value),
  },
];

/** 维持担保比例是倍数，不是涨跌，不带正号。2_630_000 ppm → 263.00%。 */
function formatMaintenance(ppm: number): string {
  if (ppm <= 0) {
    return '—';
  }
  return `${(ppm / 10_000).toFixed(2)}%`;
}

function Metric({ label, value }: { label: string; value: string }) {
  return (
    <div className="metric-card">
      <span>{label}</span>
      <strong className="mono-number">{value}</strong>
    </div>
  );
}

export default function OrderTabs() {
  const queryClient = useQueryClient();
  const acctId = useSessionStore((state) => state.acctId);
  const bizType = useSessionStore((state) => state.bizType);
  const setActiveCode = useUiStore((state) => state.setActiveCode);
  const { data: orders = [] } = useOrders(acctId);
  const { data: fills = [] } = useFills(acctId);
  const { data: positionsData } = usePositions(acctId);
  const [selected, setSelected] = useState<Order[]>([]);
  const [orderFilter, setOrderFilter] = useState<OrderFilter>('all');
  const [checkedOrders, setCheckedOrders] = useState<Order[]>([]);

  const visibleOrders = useMemo(() => {
    if (orderFilter === 'open') {
      return orders.filter(isOpenOrder);
    }
    if (orderFilter === 'rejected') {
      return orders.filter((order) => order.status === 'rejected');
    }
    return orders;
  }, [orders, orderFilter]);

  const visibleOpen = useMemo(
    () => visibleOrders.filter(isOpenOrder),
    [visibleOrders],
  );

  const accountFills = useMemo(
    () => fills.filter((fill) => fill.acctId === acctId),
    [fills, acctId],
  );

  const cancellable = useMemo(() => orders.filter(isOpenOrder), [orders]);

  const cancelBatch = async (ids: string[]) => {
    if (ids.length === 0) {
      return;
    }
    const idSet = new Set(ids);
    try {
      const result = await api.cancelBatch({ ids });
      if (result.cancelled < ids.length) {
        message.warning(`${ids.length - result.cancelled} 笔撤单失败，请刷新后重试`);
      }
      queryClient.setQueryData<Order[]>(queryKeys.orders('today', acctId), (old) =>
        old?.map((order) =>
          idSet.has(order.orderId) && isOpenOrder(order)
            ? { ...order, status: 'cancelled' }
            : { ...order },
        ),
      );
    } catch {
      message.error('撤单失败，请刷新后重试');
    }
    setCheckedOrders([]);
  };

  const cancelSelected = async () => {
    let failed = 0;
    for (const order of selected) {
      try {
        await api.cancelOrder(order.orderId);
      } catch {
        failed += 1;
      }
    }
    setSelected([]);
    if (failed > 0) {
      void message.warning(`${failed} 笔撤单失败，请刷新后重试`);
    }
    await queryClient.invalidateQueries({
      queryKey: queryKeys.orders('today', acctId),
      refetchType: 'all',
    });
  };

  const cancelOne = async (order: Order) => {
    try {
      await api.cancelOrder(order.orderId);
    } catch {
      message.error('撤单失败，请刷新后重试');
      return;
    }
    await queryClient.invalidateQueries({
      queryKey: queryKeys.orders('today', acctId),
      refetchType: 'all',
    });
  };

  const columns = orderColumns((order) => void cancelOne(order));
  const funds = positionsData?.funds;
  const debt = positionsData?.marginDebt;
  const showDebt = bizType === 'margin' || Boolean(debt);

  return (
    <Tabs
      className="order-tabs"
      defaultActiveKey="orders"
      items={[
        {
          key: 'orders',
          label: '今日委托',
          children: (
            <div className="orders-pane">
              <div className="grid-toolbar" data-testid="orders-toolbar">
                <Radio.Group
                  size="small"
                  value={orderFilter}
                  options={[
                    { label: '全部', value: 'all' },
                    { label: '未成', value: 'open' },
                    { label: '废单', value: 'rejected' },
                  ]}
                  onChange={(event) => setOrderFilter(event.target.value as OrderFilter)}
                />
                <div className="toolbar-actions">
                  <Button
                    danger
                    size="small"
                    disabled={visibleOpen.length === 0}
                    onClick={() => void cancelBatch(visibleOpen.map((order) => order.orderId))}
                  >
                    全撤
                  </Button>
                  <Button
                    danger
                    size="small"
                    disabled={checkedOrders.length === 0}
                    onClick={() => void cancelBatch(checkedOrders.map((order) => order.orderId))}
                  >
                    批撤
                  </Button>
                </div>
              </div>
              <DataGrid<Order>
                key={orderFilter}
                columnDefs={columns}
                rowData={visibleOrders}
                getRowId={(params) => params.data.orderId}
                selection="multiple"
                onSelectionChanged={(rows) => setCheckedOrders(rows.filter(isOpenOrder))}
              />
            </div>
          ),
        },
        {
          key: 'fills',
          label: '今日成交',
          children: (
            <div data-testid="fills-pane">
              <DataGrid<Fill>
                columnDefs={FILL_COLUMNS}
                rowData={accountFills}
                getRowId={(params) => params.data.fillId}
              />
            </div>
          ),
        },
        {
          key: 'cancellable',
          label: '可撤单',
          children: (
            <div className="cancellable-pane" data-testid="cancellable-pane">
              <div className="grid-toolbar">
                <span className="muted">已选 {selected.length} 笔</span>
                <Button
                  danger
                  size="small"
                  disabled={selected.length === 0}
                  onClick={() => void cancelSelected()}
                >
                  批量撤单
                </Button>
              </div>
              <DataGrid<Order>
                columnDefs={columns}
                rowData={cancellable}
                getRowId={(params) => params.data.orderId}
                selection="multiple"
                onSelectionChanged={setSelected}
              />
            </div>
          ),
        },
        {
          key: 'positions',
          label: '持仓',
          children: (
            <div data-testid="positions-pane">
              <DataGrid<Position>
                columnDefs={POSITION_COLUMNS}
                rowData={positionsData?.positions ?? []}
                getRowId={(params) => params.data.code}
                onRowClicked={(row) => setActiveCode(row.code)}
              />
            </div>
          ),
        },
        {
          key: 'funds',
          label: '资金',
          children: (
            <div data-testid="funds-pane">
              {funds ? (
                <div className="metric-grid">
                  <Metric label="可用资金" value={formatMoney(funds.available)} />
                  <Metric label="冻结" value={formatMoney(funds.frozen)} />
                  <Metric label="市值" value={formatMoney(funds.marketValue)} />
                  <Metric label="总资产" value={formatMoney(funds.totalAsset)} />
                </div>
              ) : (
                <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="暂无资金数据" />
              )}
            </div>
          ),
        },
        ...(showDebt
          ? [
              {
                key: 'debt',
                label: '两融负债',
                children: (
                  <div data-testid="debt-pane">
                    {debt ? (
                      <div className="metric-grid">
                        <Metric label="负债余额" value={formatMoney(debt.debtBalance)} />
                        <Metric label="利息" value={formatMoney(debt.interest)} />
                        <Metric label="维持担保比例" value={formatMaintenance(debt.maintenanceRatioPpm)} />
                      </div>
                    ) : (
                      <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="暂无两融负债" />
                    )}
                  </div>
                ),
              },
            ]
          : []),
      ]}
    />
  );
}
