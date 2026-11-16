import { create } from 'zustand';
import { createJSONStorage, persist } from 'zustand/middleware';
import type { Account, BizType, LoginResult } from '../shared/types';
import { accountBizType } from '../shared/accounts';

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
  syncAccounts(accounts: Account[]): void;
  setAcct(acctId: string): void;
  setBiz(bizType: BizType): void;
}

export const useSessionStore = create<SessionState>()(
  persist(
    (set, get) => ({
      user: null,
      token: null,
      wsToken: null,
      accounts: [],
      acctId: null,
      bizType: 'spot',

      login(result) {
        const firstAccount = result.accounts[0];
        set({
          user: result.user,
          token: result.token,
          wsToken: result.wsToken,
          accounts: result.accounts,
          acctId: firstAccount?.acctId ?? null,
          bizType: accountBizType(firstAccount),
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

      syncAccounts(accounts) {
        const current = get().accounts;
        const merged = new Map(current.map((account) => [account.acctId, account]));
        for (const account of accounts) {
          merged.set(account.acctId, account);
        }
        const nextAccounts = [...merged.values()];
        if (
          nextAccounts.length === current.length &&
          nextAccounts.every((account, index) => account === current[index])
        ) {
          return;
        }
        set({ accounts: nextAccounts });
      },

      setAcct(acctId) {
        const account = get().accounts.find((item) => item.acctId === acctId);
        set(account ? { acctId, bizType: accountBizType(account) } : { acctId });
      },

      setBiz(bizType) {
        const accounts = get().accounts;
        const current = accounts.find((item) => item.acctId === get().acctId);
        const firstForType = accounts.find((item) => accountBizType(item) === bizType);
        // Keep the selected funding account when it already belongs to the requested
        // type; otherwise move to the first account available for that type.
        set(
          current && accountBizType(current) === bizType
            ? { bizType }
            : { bizType, acctId: firstForType?.acctId ?? get().acctId },
        );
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
