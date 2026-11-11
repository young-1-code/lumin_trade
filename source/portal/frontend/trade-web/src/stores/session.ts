import { create } from 'zustand';
import { createJSONStorage, persist } from 'zustand/middleware';
import type { Account, BizType, LoginResult } from '../shared/types';

export const SESSION_STORAGE_KEY = 'lumin.session';

export interface SessionState {
  user: LoginResult['user'] | null;
  token: string | null;
  wsToken: string | null;
  accounts: Account[];
  acctId: string | null;
  bizType: BizType;
  login(result: LoginResult): void;
  logout(): void;
  setAcct(acctId: string): void;
  setBiz(bizType: BizType): void;
}

export const useSessionStore = create<SessionState>()(
  persist(
    (set) => ({
      user: null,
      token: null,
      wsToken: null,
      accounts: [],
      acctId: null,
      bizType: 'spot',

      login(result) {
        set({
          user: result.user,
          token: result.token,
          wsToken: result.wsToken,
          accounts: result.accounts,
          acctId: result.accounts[0]?.acctId ?? null,
        });
      },

      logout() {
        set({
          user: null,
          token: null,
          wsToken: null,
          accounts: [],
          acctId: null,
          bizType: 'spot',
        });
        if (typeof sessionStorage !== 'undefined') {
          sessionStorage.removeItem(SESSION_STORAGE_KEY);
        }
      },

      setAcct(acctId) {
        set({ acctId });
      },

      setBiz(bizType) {
        set({ bizType });
      },
    }),
    {
      name: SESSION_STORAGE_KEY,
      storage: createJSONStorage(() => sessionStorage),
      partialize: (state) => ({
        user: state.user,
        token: state.token,
        wsToken: state.wsToken,
        accounts: state.accounts,
        acctId: state.acctId,
        bizType: state.bizType,
      }),
    },
  ),
);
