import { formatMoney, formatPpm, formatPrice, formatQty } from './fixedpoint';

export { formatMoney, formatPpm, formatPrice, formatQty };

/** 1e-4 定点金额的带符号展示；正数带 +，便于在盈亏列快速识别方向。 */
export function formatSignedMoney(raw: string): string {
  const value = formatMoney(raw);
  if (value === '—' || raw === '0') {
    return value;
  }
  return raw.startsWith('-') ? value : `+${value}`;
}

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

export { formatQty as formatQuantity } from './fixedpoint';

/** 涨跌幅展示。ppm 四舍五入到两位百分比：178 → +0.02%，45454 → +4.55%。 */
export function formatPercent(ppm: number): string {
  const hundredths = Math.round(Math.abs(ppm) / 100);
  const whole = Math.floor(hundredths / 100);
  const frac = String(hundredths % 100).padStart(2, '0');
  if (hundredths === 0) {
    return '0.00%';
  }
  return `${ppm > 0 ? '+' : '-'}${whole}.${frac}%`;
}
