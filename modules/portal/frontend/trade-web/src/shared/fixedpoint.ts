const SCALE = 4;
const SCALE_UNIT = 10n ** BigInt(SCALE);

function parseRaw(raw: string): bigint | null {
  if (!/^-?\d+$/.test(raw)) {
    return null;
  }
  return BigInt(raw);
}

function trimFraction(frac: string, minDecimals: number): string {
  const trimmed = frac.replace(/0+$/, '');
  return trimmed.length < minDecimals ? frac.slice(0, minDecimals) : trimmed;
}

function groupThousands(value: string): string {
  return value.replace(/\B(?=(\d{3})+(?!\d))/g, ',');
}

/** 1e-4 定点价格 → 展示串（至少 2 位、最多 4 位小数，无千分位）。 */
export function formatPrice(raw: string): string {
  const value = parseRaw(raw);
  if (value === null) {
    return '—';
  }
  const negative = value < 0n;
  const abs = negative ? -value : value;
  const intPart = abs / SCALE_UNIT;
  const frac = (abs % SCALE_UNIT).toString().padStart(SCALE, '0');
  return `${negative ? '-' : ''}${intPart.toString()}.${trimFraction(frac, 2)}`;
}

/** 1e-4 定点金额 → 两位小数 + 千分位（四舍五入到分）。 */
export function formatMoney(raw: string): string {
  const value = parseRaw(raw);
  if (value === null) {
    return '—';
  }
  const negative = value < 0n;
  const abs = negative ? -value : value;
  const cents = (abs + 50n) / 100n;
  const intPart = groupThousands((cents / 100n).toString());
  const frac = (cents % 100n).toString().padStart(2, '0');
  return `${negative ? '-' : ''}${intPart}.${frac}`;
}

/** 用户输入 → 1e-4 定点串；非法输入返回 null。 */
export function parseUserPrice(input: string): string | null {
  const text = input.trim();
  const match = /^(\d+)(?:\.(\d{1,4}))?$/.exec(text);
  if (!match) {
    return null;
  }
  const whole = match[1];
  const frac = (match[2] ?? '').padEnd(SCALE, '0');
  return (BigInt(whole) * SCALE_UNIT + BigInt(frac || '0')).toString();
}

/** 价格（1e-4）× 数量 → 金额（1e-4）；非法返回 null。 */
export function estimateAmount(priceRaw: string, quantity: number): string | null {
  const price = parseRaw(priceRaw);
  if (price === null || price <= 0n || !Number.isInteger(quantity) || quantity <= 0) {
    return null;
  }
  return (price * BigInt(quantity)).toString();
}

/** ppm → 带符号百分比（1.2345%）。 */
export function formatPpm(ppm: number): string {
  const value = Math.trunc(ppm);
  const abs = Math.abs(value);
  const intPart = Math.floor(abs / 10_000);
  const frac = String(abs % 10_000).padStart(4, '0');
  const sign = value > 0 ? '+' : value < 0 ? '-' : '';
  return `${sign}${intPart}.${trimFraction(frac, 2)}%`;
}

export function formatQty(quantity: number): string {
  if (!Number.isFinite(quantity)) {
    return '—';
  }
  return groupThousands(Math.trunc(quantity).toString());
}
