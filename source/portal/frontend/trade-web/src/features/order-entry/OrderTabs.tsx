import { useMemo, useState } from 'react';
import { useQueryClient } from '@tanstack/react-query';
import { Button, Empty, Radio, Tabs, message } from 'antd';
import type { ColDef } from 'ag-grid-community';
import { api } from '../../api';
import { queryKeys, useFills, useOrders, usePositions } from '../../api/hooks';
import DataGrid from '../../components/DataGrid';
import { BIZ_TEXT, ORDER_STATUS_TEXT, SIDE_TEXT } from '../../shared/constants';
import { formatDateTime, formatMoney, formatPrice, formatQty } from '../../shared/format';
import type { Fill, Order, OrderStatus, Position } from '../../shared/types';
import { useSessionStore } from '../../stores/session';

const ORDER_COLUMNS: ColDef<Order>[] = [
  { headerName: '委托号', field: 'orderId', minWidth: 110 },
  { headerName: '代码', field: 'code', width: 90 },
  { headerName: '名称', field: 'codeName', width: 100 },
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
      ORDER_STATUS_TEXT[params.value as OrderStatus] ?? params.value,
    cellClassRules: {
      'cell-rejected': (params) => params.data?.status === 'rejected',
    },
    tooltipValueGetter: (params) => params.data?.rejectReason ?? '',
  },
  {
    headerName: '时间',
    field: 'createdAt',
    width: 100,
    valueFormatter: (params) => formatDateTime(params.value),
  },
];

const FILL_COLUMNS: ColDef<Fill>[] = [
  { headerName: '成交号', field: 'fillId', minWidth: 110 },
  { headerName: '代码', field: 'code', width: 90 },
  { headerName: '名称', field: 'codeName', width: 100 },
  {
    headerName: '方向',
    field: 'side',
    width: 70,
    valueFormatter: (params) => SIDE_TEXT[params.value as keyof typeof SIDE_TEXT] ?? '',
  },
  {
    headerName: '成交价',
    field: 'price',
    width: 100,
    valueFormatter: (params) => formatPrice(params.value),
  },
  {
    headerName: '数量',
    field: 'quantity',
    width: 90,
    valueFormatter: (params) => formatQty(params.value),
  },
  {
    headerName: '金额',
    field: 'amount',
    width: 120,
    valueFormatter: (params) => formatMoney(params.value),
  },
  {
    headerName: '时间',
    field: 'tradedAt',
    width: 100,
    valueFormatter: (params) => formatDateTime(params.value),
  },
];

const POSITION_COLUMNS: ColDef<Position>[] = [
  { headerName: '代码', field: 'code', width: 90 },
  { headerName: '名称', field: 'codeName', width: 110 },
  {
    headerName: '持仓',
    field: 'qty',
    width: 90,
    valueFormatter: (params) => formatQty(params.value),
  },
  {
    headerName: '可用',
    field: 'availableQty',
    width: 90,
    valueFormatter: (params) => formatQty(params.value),
  },
  {
    headerName: '成本',
    field: 'avgCost',
    width: 100,
    valueFormatter: (params) => formatPrice(params.value),
  },
  {
    headerName: '现价',
    field: 'last',
    width: 100,
    valueFormatter: (params) => formatPrice(params.value),
  },
  {
    headerName: '市值',
    field: 'marketValue',
    width: 130,
    valueFormatter: (params) => formatMoney(params.value),
  },
  {
    headerName: '盈亏',
    field: 'pnl',
    width: 130,
    valueFormatter: (params) => formatMoney(params.value),
  },
];

/** 委托页工具条过滤：全部 / 未成（仍可撤）/ 废单（柜台拒绝）。 */
type OrderFilter = 'all' | 'open' | 'rejected';

const OPEN_STATUSES: OrderStatus[] = ['pending', 'submitted', 'partial'];

const isOpenOrder = (order: Order): boolean => OPEN_STATUSES.includes(order.status);

export default function OrderTabs() {
  const queryClient = useQueryClient();
  const acctId = useSessionStore((state) => state.acctId);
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

  const cancellable = useMemo(
    () => orders.filter((item) => item.status === 'submitted' || item.status === 'partial'),
    [orders],
  );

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

  const funds = positionsData?.funds;
  const debt = positionsData?.marginDebt;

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
                columnDefs={ORDER_COLUMNS}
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
          children: <DataGrid<Fill> columnDefs={FILL_COLUMNS} rowData={fills} />,
        },
        {
          key: 'cancellable',
          label: '可撤单',
          children: (
            <div className="cancellable-pane">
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
                columnDefs={ORDER_COLUMNS}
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
            <DataGrid<Position>
              columnDefs={POSITION_COLUMNS}
              rowData={positionsData?.positions ?? []}
            />
          ),
        },
        {
          key: 'funds',
          label: '资金',
          children: funds ? (
            <dl className="summary-list">
              <dt>可用资金</dt>
              <dd className="mono-number">{formatMoney(funds.available)}</dd>
              <dt>冻结</dt>
              <dd className="mono-number">{formatMoney(funds.frozen)}</dd>
              <dt>市值</dt>
              <dd className="mono-number">{formatMoney(funds.marketValue)}</dd>
              <dt>总资产</dt>
              <dd className="mono-number">{formatMoney(funds.totalAsset)}</dd>
            </dl>
          ) : (
            <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="暂无资金数据" />
          ),
        },
        {
          key: 'debt',
          label: '两融负债',
          children: debt ? (
            <dl className="summary-list">
              <dt>负债余额</dt>
              <dd className="mono-number">{formatMoney(debt.debtBalance)}</dd>
              <dt>利息</dt>
              <dd className="mono-number">{formatMoney(debt.interest)}</dd>
              <dt>维持担保比例</dt>
              <dd className="mono-number">
                {debt.maintenanceRatioPpm > 0
                  ? `${(debt.maintenanceRatioPpm / 10_000).toFixed(2)}%`
                  : '—'}
              </dd>
            </dl>
          ) : (
            <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="暂无两融负债" />
          ),
        },
      ]}
    />
  );
}
