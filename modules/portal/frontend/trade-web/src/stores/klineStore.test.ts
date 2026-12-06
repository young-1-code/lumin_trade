import { describe, expect, test } from 'vitest';
import type { KlineBar } from '../shared/types';
import { createKlineStore } from './klineStore';

const makeBar = (start: string, version = 1): KlineBar => ({
  symbol: '600519', interval: '5m', trading_day: '2026-11-26',
  bucket_start_ns: start, bucket_end_ns: String(BigInt(start) + 300_000_000_000n),
  open_e4: '100000', high_e4: '110000', low_e4: '90000', close_e4: '105000',
  volume: '100', amount_e4: '10000000', source_seq_first: '1', source_seq_last: '1',
  status: 'normal', is_final: version > 1, version, updated_ts_ns: start, quality: 'l1_snapshot',
});

describe('klineStore', () => {
  test('keeps a stable ordered snapshot and replaces only newer versions', () => {
    const store = createKlineStore();
    const first = makeBar('20');
    const old = makeBar('20', 1);
    const newer = makeBar('20', 2);
    store.replace('600519', '5m', [first, makeBar('10')]);
    const snapshot = store.get('600519', '5m');
    expect(snapshot.map((bar) => bar.bucket_start_ns)).toEqual(['10', '20']);
    expect(store.get('600519', '5m')).toBe(snapshot);
    store.apply(old);
    expect(store.get('600519', '5m')).toBe(snapshot);
    store.apply(newer);
    expect(store.get('600519', '5m')).not.toBe(snapshot);
    expect(store.get('600519', '5m')[1].version).toBe(2);
  });

  test('does not let an older REST snapshot overwrite a live correction', () => {
    const store = createKlineStore();
    const newer = makeBar('20', 3);
    store.replace('600519', '5m', [newer]);
    store.replace('600519', '5m', [makeBar('20', 1), makeBar('10', 1)]);
    expect(store.get('600519', '5m').find((bar) => bar.bucket_start_ns === '20')?.version).toBe(3);
    expect(store.get('600519', '5m').map((bar) => bar.bucket_start_ns)).toEqual(['10', '20']);
  });
});
