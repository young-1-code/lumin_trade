import { useQuery } from '@tanstack/react-query';
import { api } from './index';

const DEFAULT_OPTIONS = {
  staleTime: 5_000,
  refetchOnWindowFocus: false,
} as const;

export const queryKeys = {
  boot: ['boot'] as const,
  orders: (date: string, acctId?: string | null) =>
    ['orders', date, acctId ?? 'all'] as const,
  fills: (date: string, acctId?: string | null) => ['fills', date, acctId ?? 'all'] as const,
  positions: (acctId: string | null) => ['positions', acctId ?? 'all'] as const,
  parents: (status?: string) => ['parents', status ?? 'all'] as const,
  parent: (parentId: string | null) => ['parent', parentId ?? 'none'] as const,
  instances: (date?: string) => ['t0', date ?? 'today'] as const,
  instance: (instanceId: string | null) => ['t0', 'instance', instanceId ?? 'none'] as const,
  alerts: (date?: string) => ['alerts', date ?? 'today'] as const,
  auditLogs: ['audit-logs'] as const,
};

export function useBoot() {
  return useQuery({
    queryKey: queryKeys.boot,
    queryFn: () => api.boot(),
    staleTime: Infinity,
  });
}

export function useOrders(acctId: string | null, date = 'today') {
  return useQuery({
    queryKey: queryKeys.orders(date, acctId),
    queryFn: () => api.listOrders({ date, acctId: acctId ?? undefined }),
    enabled: Boolean(acctId),
    ...DEFAULT_OPTIONS,
  });
}

export function useFills(acctId: string | null, date = 'today') {
  return useQuery({
    queryKey: queryKeys.fills(date, acctId),
    queryFn: () => api.listFills(date, acctId ?? undefined),
    enabled: Boolean(acctId),
    ...DEFAULT_OPTIONS,
  });
}

export function usePositions(acctId: string | null) {
  return useQuery({
    queryKey: queryKeys.positions(acctId),
    queryFn: () => api.positions(acctId as string),
    enabled: Boolean(acctId),
    ...DEFAULT_OPTIONS,
  });
}

export function useParents(status?: string) {
  return useQuery({
    queryKey: queryKeys.parents(status),
    queryFn: () => api.listParents({ status: status as never }),
    ...DEFAULT_OPTIONS,
  });
}

export function useParent(parentId: string | null) {
  return useQuery({
    queryKey: queryKeys.parent(parentId),
    queryFn: () => api.getParent(parentId as string),
    enabled: Boolean(parentId),
    ...DEFAULT_OPTIONS,
  });
}

export function useT0Instances(date?: string) {
  return useQuery({
    queryKey: queryKeys.instances(date),
    queryFn: () => api.listInstances(date),
    ...DEFAULT_OPTIONS,
  });
}

export function useT0Instance(instanceId: string | null) {
  return useQuery({
    queryKey: queryKeys.instance(instanceId),
    queryFn: () => api.getInstance(instanceId as string),
    enabled: Boolean(instanceId),
    ...DEFAULT_OPTIONS,
  });
}

export function useRiskAlerts(date?: string) {
  return useQuery({
    queryKey: queryKeys.alerts(date),
    queryFn: () => api.listRiskAlerts(date),
    ...DEFAULT_OPTIONS,
  });
}
