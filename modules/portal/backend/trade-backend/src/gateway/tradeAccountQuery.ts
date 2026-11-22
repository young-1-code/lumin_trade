import { ApiError, type PositionsData } from '../domain/types.js';
import type { Ledger } from '../domain/ledger.js';

/** Durable account facts required by the account overview pages. */
export interface TradeAccountQueryClient {
  positions(acctId: string): Promise<PositionsData>;
}

/** Explicit local-only adapter for memory mode and tests. */
export class LedgerAccountQueryClient implements TradeAccountQueryClient {
  constructor(private readonly ledger: Ledger) {}

  async positions(acctId: string): Promise<PositionsData> {
    return this.ledger.positions(acctId);
  }
}

export function unavailableAccountQuery(): never {
  throw new ApiError(50305, '持仓、资金查询服务尚未接入交易事实中心', 503);
}
