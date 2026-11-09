import { create } from 'zustand';
import { createJSONStorage, persist } from 'zustand/middleware';
import type { BizType } from '../shared/types';
import type { ConnectionState } from '../ws/types';

export const PREFS_STORAGE_KEY = 'lumin.prefs';

export interface UiPrefs {
  defaultBiz: BizType;
  quoteFlushMs: number;
  confirmOrder: boolean;
}

const DEFAULT_PREFS: UiPrefs = {
  defaultBiz: 'spot',
  quoteFlushMs: 100,
  confirmOrder: true,
};

export interface UiState {
  leftCollapsed: boolean;
  connState: ConnectionState;
  unreadAlerts: number;
  holes: number;
  activeCode: string;
  prefs: UiPrefs;
  lastTickTs: number | null;
  reconnectCount: number;
  toggleLeft(): void;
  setConnState(state: ConnectionState): void;
  bumpAlerts(): void;
  clearAlerts(): void;
  setUnreadAlerts(count: number): void;
  setHoles(holes: number): void;
  setActiveCode(code: string): void;
  setPrefs(prefs: Partial<UiPrefs>): void;
  setLastTick(ts: number): void;
  bumpReconnect(): void;
}

export const useUiStore = create<UiState>()(
  persist(
    (set) => ({
      leftCollapsed: false,
      connState: 'idle',
      unreadAlerts: 0,
      holes: 0,
      activeCode: '600519',
      prefs: { ...DEFAULT_PREFS },
      lastTickTs: null,
      reconnectCount: 0,

      toggleLeft() {
        set((state) => ({ leftCollapsed: !state.leftCollapsed }));
      },
      setConnState(connState) {
        set({ connState });
      },
      bumpAlerts() {
        set((state) => ({ unreadAlerts: state.unreadAlerts + 1 }));
      },
      clearAlerts() {
        set({ unreadAlerts: 0 });
      },
      setUnreadAlerts(unreadAlerts) {
        set({ unreadAlerts });
      },
      setHoles(holes) {
        set({ holes });
      },
      setActiveCode(activeCode) {
        set({ activeCode });
      },
      setPrefs(prefs) {
        set((state) => ({ prefs: { ...state.prefs, ...prefs } }));
      },
      setLastTick(lastTickTs) {
        set({ lastTickTs });
      },
      bumpReconnect() {
        set((state) => ({ reconnectCount: state.reconnectCount + 1 }));
      },
    }),
    {
      name: PREFS_STORAGE_KEY,
      storage: createJSONStorage(() => localStorage),
      partialize: (state) => ({ prefs: state.prefs }),
    },
  ),
);
