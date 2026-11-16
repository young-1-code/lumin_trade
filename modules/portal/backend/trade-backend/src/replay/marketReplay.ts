import type { Quote, QuoteTick, Side } from '../domain/types.js';
import type { ReplayBar, ReplaySeries } from './marketReplayData.js';

/** The wire format stores prices as integer ten-thousandths. */
export const PRICE_SCALE = 10_000n;

/** Convert a decimal sample price to the fixed-point string used by the APIs. */
export function decimalToFixed(value: string): string {
  const match = value.trim().match(/^(\d+)(?:\.(\d{0,4}))?$/);
  if (!match) {
    throw new Error(`Invalid replay price: ${value}`);
  }
  const whole = BigInt(match[1]);
  const fraction = (match[2] ?? '').padEnd(4, '0');
  return (whole * PRICE_SCALE + BigInt(fraction || '0')).toString();
}

function changePpm(last: string, prevClose: string): number {
  const previous = BigInt(prevClose);
  if (previous === 0n) {
    return 0;
  }
  return Number(((BigInt(last) - previous) * 1_000_000n) / previous);
}

function levelPrices(last: string): { bids: Quote['bids']; asks: Quote['asks'] } {
  const base = BigInt(last);
  return {
    bids: Array.from({ length: 5 }, (_, index) => ({
      price: (base - BigInt(index + 1) * 1000n).toString(),
      qty: 100 * (index + 1),
    })),
    asks: Array.from({ length: 5 }, (_, index) => ({
      price: (base + BigInt(index + 1) * 1000n).toString(),
      qty: 100 * (index + 1),
    })),
  };
}

function barPrice(bar: ReplayBar): string {
  return decimalToFixed(bar.close);
}

/**
 * In-memory cursor over captured daily bars. The cursor is deliberately
 * deterministic and loops at the end so a local terminal can run overnight.
 */
export class MarketReplay {
  private readonly cursors = new Map<string, number>();

  constructor(private readonly series: Record<string, ReplaySeries>) {}

  has(code: string): boolean {
    return Boolean(this.series[code]?.bars.length);
  }

  private getSeries(code: string): ReplaySeries | undefined {
    const item = this.series[code];
    return item?.bars.length ? item : undefined;
  }

  private index(code: string, item: ReplaySeries): number {
    const current = this.cursors.get(code) ?? 0;
    return current % item.bars.length;
  }

  currentBar(code: string): ReplayBar | undefined {
    const item = this.getSeries(code);
    return item?.bars[this.index(code, item)];
  }

  /** Move one bar forward, wrapping to the first bar after the last one. */
  advance(code: string): ReplayBar | undefined {
    const item = this.getSeries(code);
    if (!item) {
      return undefined;
    }
    const next = (this.index(code, item) + 1) % item.bars.length;
    this.cursors.set(code, next);
    return item.bars[next];
  }

  cursor(code: string): number {
    const item = this.getSeries(code);
    return item ? this.index(code, item) : -1;
  }

  reset(code?: string): void {
    if (code) {
      this.cursors.delete(code);
    } else {
      this.cursors.clear();
    }
  }

  quote(code: string, now = Date.now()): Quote | undefined {
    const item = this.getSeries(code);
    const bar = this.currentBar(code);
    if (!item || !bar) {
      return undefined;
    }
    const last = barPrice(bar);
    const index = this.index(code, item);
    const previous = index === 0 ? last : barPrice(item.bars[index - 1]);
    return {
      code,
      last,
      prevClose: previous,
      changePpm: changePpm(last, previous),
      ...levelPrices(last),
      ts: now,
    };
  }

  tick(code: string, previous: Quote | undefined, now = Date.now()): { quote: Quote; tick: QuoteTick | null } | undefined {
    const bar = this.advance(code);
    const quote = this.quote(code, now);
    if (!bar || !quote) {
      return undefined;
    }
    const delta = previous ? BigInt(quote.last) - BigInt(previous.last) : 0n;
    const side: Side = delta >= 0n ? 'buy' : 'sell';
    return {
      quote,
      tick:
        delta === 0n
          ? null
          : {
              ts: quote.ts,
              price: quote.last,
              qty: 100,
              side,
              synthetic: true,
            },
    };
  }
}
