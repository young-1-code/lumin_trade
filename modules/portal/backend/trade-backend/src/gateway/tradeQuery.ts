import {
  ApiError,
  type Fill,
  type Order,
  type ParentDetail,
  type ParentOrder,
  type ParentStatus,
} from '../domain/types.js';
import type { Ledger } from '../domain/ledger.js';
import type { TradeHistorySnapshot, TradeHistorySource } from './tradeHistoryGrpc.js';

export interface TradeOrderQuery {
  acctId?: string;
  status?: string;
  accountIds: readonly string[];
}

export interface TradeFillQuery {
  acctId?: string;
  date?: string;
  accountIds: readonly string[];
}

export interface TradeParentQuery {
  status?: ParentStatus;
  accountIds: readonly string[];
}

/**
 * Northbound read contract used by the BFF. Implementations must read durable
 * trade facts from trade-manager or its query service; they must not depend on
 * a process-local Ledger projection.
 */
export interface TradeQueryClient {
  getOrder(orderId: string, accountIds: readonly string[]): Promise<Order>;
  listOrders(query: TradeOrderQuery): Promise<Order[]>;
  listFills(query: TradeFillQuery): Promise<Fill[]>;
  listParents(query: TradeParentQuery): Promise<ParentOrder[]>;
  getParent(parentId: string, accountIds: readonly string[]): Promise<ParentDetail>;
}

function dayRange(date: string | undefined): { start: number; end: number } | undefined {
  if (!date) return undefined;
  const start = date === 'today'
    ? new Date(new Date().getFullYear(), new Date().getMonth(), new Date().getDate()).getTime()
    : Date.parse(`${date}T00:00:00`);
  if (!Number.isFinite(start)) return undefined;
  return { start, end: start + 86_400_000 };
}

function sortOrders(orders: Order[]): Order[] {
  return orders
    .map((order) => ({ ...order }))
    .sort((a, b) => b.createdAt - a.createdAt);
}

function sortFills(fills: Fill[]): Fill[] {
  return fills
    .map((fill) => ({ ...fill }))
    .sort((a, b) => b.tradedAt - a.tradedAt);
}

function copyParent(parent: ParentOrder): ParentOrder {
  return { ...parent, signalParams: { ...parent.signalParams } };
}

function copySnapshot(snapshot: TradeHistorySnapshot): TradeHistorySnapshot {
  return {
    orders: snapshot.orders.map((order) => ({ ...order })),
    fills: snapshot.fills.map((fill) => ({ ...fill })),
    parents: snapshot.parents.map(copyParent),
  };
}

/**
 * Adapter around the existing streaming TradeHistoryService. It deliberately
 * exposes request-scoped filtering so callers never need to hydrate Ledger.
 * The source can later be replaced with a dedicated TradeQueryService without
 * changing HTTP routes or the frontend contract.
 */
export class TradeHistoryQueryClient implements TradeQueryClient {
  constructor(private readonly source: TradeHistorySource) {}

  private async snapshot(accountIds: readonly string[]): Promise<TradeHistorySnapshot> {
    try {
      return copySnapshot(await this.source.snapshot(accountIds));
    } catch (error) {
      if (error instanceof ApiError) throw error;
      throw new ApiError(50201, `交易事实查询服务不可用: ${error instanceof Error ? error.message : String(error)}`, 502);
    }
  }

  async getOrder(orderId: string, accountIds: readonly string[]): Promise<Order> {
    const snapshot = await this.snapshot(accountIds);
    const order = snapshot.orders.find((item) => item.orderId === orderId);
    if (!order) throw new ApiError(20002, '委托不存在', 404);
    return { ...order };
  }

  async listOrders(query: TradeOrderQuery): Promise<Order[]> {
    const snapshot = await this.snapshot(query.accountIds);
    return sortOrders(snapshot.orders
      .filter((order) => !query.acctId || order.acctId === query.acctId)
      .filter((order) => !query.status || order.status === query.status));
  }

  async listFills(query: TradeFillQuery): Promise<Fill[]> {
    const range = dayRange(query.date);
    const snapshot = await this.snapshot(query.accountIds);
    return sortFills(snapshot.fills
      .filter((fill) => !query.acctId || fill.acctId === query.acctId)
      .filter((fill) => !range || (fill.tradedAt >= range.start && fill.tradedAt < range.end)));
  }

  async listParents(query: TradeParentQuery): Promise<ParentOrder[]> {
    const snapshot = await this.snapshot(query.accountIds);
    return snapshot.parents
      .filter((parent) => !query.status || parent.status === query.status)
      .map(copyParent);
  }

  async getParent(parentId: string, accountIds: readonly string[]): Promise<ParentDetail> {
    const snapshot = await this.snapshot(accountIds);
    const parent = snapshot.parents.find((item) => item.parentId === parentId);
    if (!parent) {
      throw new ApiError(20002, '母单不存在', 404);
    }
    const children = snapshot.orders
      .filter((order) => order.parentId === parent.parentId)
      .map((order) => ({ ...order, parentId: parent.parentId }));
    const progressSeries = children.length > 0
      ? children.map((child) => ({
          ts: child.updatedAt,
          filled: child.filledQty,
          benchmark: parent.benchmarkPrice,
        }))
      : [{ ts: parent.updatedAt, filled: parent.filledQty, benchmark: parent.benchmarkPrice }];
    return {
      parent: copyParent(parent),
      children,
      progressSeries,
    };
  }
}

/**
 * In-memory adapter for embedded tests and local demo mode only. Production
 * starts with storage_mode=mysql and an external TradeHistoryQueryClient, so
 * this adapter is never used as a runtime fallback for missing trade data.
 */
export class LedgerQueryClient implements TradeQueryClient {
  constructor(private readonly ledger: Ledger) {}

  async getOrder(orderId: string, _accountIds: readonly string[]): Promise<Order> {
    return this.ledger.getOrder(orderId);
  }

  async listOrders(query: TradeOrderQuery): Promise<Order[]> {
    return this.ledger.listOrders(query);
  }

  async listFills(query: TradeFillQuery): Promise<Fill[]> {
    return this.ledger.listFills(query);
  }

  async listParents(query: TradeParentQuery): Promise<ParentOrder[]> {
    return this.ledger.listParents(query.status, query.accountIds);
  }

  async getParent(parentId: string, _accountIds: readonly string[]): Promise<ParentDetail> {
    return this.ledger.getParent(parentId);
  }
}
