import type {
  BizType,
  MarginType,
  OrderStatus,
  ParentAction,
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

export const MARGIN_TYPE_TEXT: Record<MarginType, string> = {
  collat_buy: '担保品买入',
  collat_sell: '担保品卖出',
  fin_buy: '融资买入',
  sec_sell: '融券卖出',
  buy_to_cover: '买券还券',
  direct_repay: '直接还款',
};

export const PARENT_STATUS_TEXT: Record<ParentStatus, string> = {
  PENDING: '待启动',
  RUNNING: '运行中',
  PAUSED: '已暂停',
  FINISHED: '已完成',
};

export const PARENT_ACTION_TEXT: Record<ParentAction, string> = {
  start: '启动',
  pause: '暂停',
  resume: '继续',
  stop: '终止',
  amend: '改单',
};

export const T0_STATUS_TEXT: Record<T0Status, string> = {
  LOADED: '待启动',
  RUNNING: '运行中',
  PAUSED: '已暂停',
  FINISHED: '已完成',
};

export const NAV_ITEMS = [
  { key: 'order', path: '/order', label: '普通交易' },
  { key: 'algo', path: '/algo', label: '拆单交易' },
  { key: 't0', path: '/t0', label: 'T0 交易' },
] as const;

/** A 股交易时段：9:30–11:30、13:00–15:00，周末休市。 */
export function marketPhase(date: Date = new Date()): '交易中' | '休市' {
  const day = date.getDay();
  if (day === 0 || day === 6) {
    return '休市';
  }
  const minutes = date.getHours() * 60 + date.getMinutes();
  const morning = minutes >= 9 * 60 + 30 && minutes <= 11 * 60 + 30;
  const afternoon = minutes >= 13 * 60 && minutes <= 15 * 60;
  return morning || afternoon ? '交易中' : '休市';
}
