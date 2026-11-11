import { formatPpm, formatQty } from './fixedpoint';

export { formatMoney, formatPpm, formatPrice, formatQty } from './fixedpoint';

export function formatDateTime(ts: number): string {
  const date = new Date(ts);
  const pad = (value: number) => String(value).padStart(2, '0');
  return `${pad(date.getHours())}:${pad(date.getMinutes())}:${pad(date.getSeconds())}`;
}

export function formatClock(date: Date): string {
  const pad = (value: number) => String(value).padStart(2, '0');
  return `${pad(date.getHours())}:${pad(date.getMinutes())}:${pad(date.getSeconds())}`;
}

/** 红涨绿跌：返回样式类名。 */
export function signClass(value: number): string {
  if (value > 0) {
    return 'text-up';
  }
  if (value < 0) {
    return 'text-down';
  }
  return '';
}

export { formatPpm as formatPercent, formatQty as formatQuantity };
