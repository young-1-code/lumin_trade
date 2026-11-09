import type {
  BizType,
  OrderStatus,
  ParentStatus,
  Side,
  T0Status,
} from './types';

export const ORDER_STATUS_TEXT: Record<OrderStatus, string> = {
  pending: '待报',
  submitted: '已报',
  partial: '部分成交',
  filled: '全部成交',
  cancelled: '已撤',
  rejected: '已拒绝',
};

export const BIZ_TEXT: Record<BizType, string> = {
  spot: '现货',
  margin: '两融',
  future: '期货',
};

export const SIDE_TEXT: Record<Side, string> = {
  buy: '买入',
  sell: '卖出',
};

export const PARENT_STATUS_TEXT: Record<ParentStatus, string> = {
  PENDING: '待启动',
  RUNNING: '运行中',
  PAUSED: '已暂停',
  FINISHED: '已完成',
};

export const T0_STATUS_TEXT: Record<T0Status, string> = {
  LOADED: '待启动',
  RUNNING: '运行中',
  PAUSED: '已暂停',
  FINISHED: '已完成',
};

export const NAV_ITEMS = [
  { key: 'order', path: '/order', label: '普通委托' },
  { key: 'algo', path: '/algo', label: '算法拆单' },
  { key: 't0', path: '/t0', label: 'T0 交易' },
] as const;
