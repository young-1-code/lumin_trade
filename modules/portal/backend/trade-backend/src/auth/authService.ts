import { randomBytes, scryptSync, timingSafeEqual } from 'node:crypto';
import { ACCOUNTS } from '../domain/seed.js';
import { ApiError, type Account } from '../domain/types.js';

export interface Session {
  userId: string;
  name: string;
  roles: string[];
  accounts: Account[];
}

interface Issued {
  session: Session;
  /** 所属 HTTP 会话 token，用于注销/过期时回收 WS token。 */
  sessionToken: string;
  /** WS token 短时效，且一个连接用完即失效。 */
  wsExpiresAt: number;
}

export interface AuthUser {
  username: string;
  /** Plaintext is retained only for the explicit in-memory test fixture. */
  password?: string;
  /** Production admin_user.password_hash (salt:digest, same format as admin-backend). */
  passwordHash?: string;
  accounts: Account[];
  userId?: string;
  role?: string;
  status?: string;
  totp?: string;
}

const SESSION_TTL_MS = 8 * 60 * 60 * 1000;
const WS_TTL_MS = 10 * 60 * 1000;

/** 演示账号。生产环境应从用户/账户授权存储加载，并使用密码哈希与 TOTP 校验。 */
const DEMO_USERS: readonly AuthUser[] = [
  { userId: 'U-TRADER', username: 'trader01', password: 'lumin-trade', accounts: ACCOUNTS },
];

export class AuthService {
  private readonly sessions = new Map<string, { session: Session; expiresAt: number }>();
  private readonly wsTokens = new Map<string, Issued>();

  constructor(private readonly users: readonly AuthUser[] = DEMO_USERS) {}

  login(input: { username?: string; password?: string; totp?: string }): {
    token: string;
    wsToken: string;
    user: { userId: string; name: string; roles: string[] };
    accounts: Account[];
  } {
    if (!input.username || !input.password) {
      throw new ApiError(10001, '账号或密码不能为空');
    }
    if (!/^\d{6}$/.test(input.totp ?? '')) {
      throw new ApiError(10001, '动态验证码应为 6 位数字');
    }
    const user = this.users.find((item) => item.username === input.username);
    if (!user || user.status === 'disabled' || !this.verifyPassword(input.password, user)) {
      throw new ApiError(40001, '账号或密码错误', 401);
    }
    if (user.totp && user.totp !== '000000' && user.totp !== input.totp) {
      throw new ApiError(40001, '动态验证码错误', 401);
    }
    const session: Session = {
      userId: user.userId ?? `U-${user.username}`,
      name: input.username,
      roles: [user.role ?? 'trader'],
      accounts: user.accounts.map((item) => ({ ...item })),
    };
    const token = randomBytes(24).toString('hex');
    this.sessions.set(token, { session, expiresAt: Date.now() + SESSION_TTL_MS });
    return { token, wsToken: this.issueWsToken(token, session), user: session, accounts: session.accounts };
  }

  private verifyPassword(password: string | undefined, user: AuthUser): boolean {
    if (!password) return false;
    if (user.password !== undefined) return user.password === password;
    const encoded = String(user.passwordHash ?? '');
    const [salt, digest] = encoded.split(':');
    if (!salt || !digest) return false;
    try {
      const actual = scryptSync(password, salt, 32);
      const expected = Buffer.from(digest, 'hex');
      return expected.length === actual.length && timingSafeEqual(actual, expected);
    } catch {
      return false;
    }
  }

  /** 重连时换发新的 WS token，旧的立即失效。 */
  refreshWsToken(token: string): string {
    const session = this.require(token);
    this.revokeWsTokens(token);
    return this.issueWsToken(token, session);
  }

  logout(token: string | null): void {
    if (token) {
      this.sessions.delete(token);
      this.revokeWsTokens(token);
    }
  }

  require(token: string | null): Session {
    if (!token) {
      throw new ApiError(40002, '未登录', 401);
    }
    const found = this.sessions.get(token);
    if (!found || found.expiresAt < Date.now()) {
      this.sessions.delete(token ?? '');
      this.revokeWsTokens(token);
      throw new ApiError(40002, '会话已失效', 401);
    }
    return found.session;
  }

  /** 校验会话是否被授权访问指定资金账户。 */
  requireAccount(session: Session, acctId: string | undefined): string {
    if (!acctId || !session.accounts.some((account) => account.acctId === acctId)) {
      throw new ApiError(40004, '无权访问该账户', 403);
    }
    return acctId;
  }

  /** Check that a session object still belongs to a live HTTP session. */
  isActive(session: Session): boolean {
    for (const [token, found] of this.sessions) {
      if (found.session === session) {
        if (found.expiresAt >= Date.now()) {
          return true;
        }
        this.sessions.delete(token);
        break;
      }
    }
    return false;
  }

  /**
   * 消费一个 WS token：校验时效后立即删除，保证单连接有效。
   * 返回其所属会话，供订阅鉴权使用。
   */
  consumeWsToken(wsToken: string): Session {
    const found = this.wsTokens.get(wsToken);
    this.wsTokens.delete(wsToken);
    const session = found && this.sessions.get(found.sessionToken);
    if (!found || !session || session.expiresAt < Date.now() || found.wsExpiresAt < Date.now()) {
      if (found && (!session || session.expiresAt < Date.now())) {
        this.sessions.delete(found.sessionToken);
        this.revokeWsTokens(found.sessionToken);
      }
      throw new ApiError(40002, 'WS token 无效或已过期', 401);
    }
    return session.session;
  }

  private issueWsToken(sessionToken: string, session: Session): string {
    const wsToken = randomBytes(24).toString('hex');
    this.wsTokens.set(wsToken, { session, sessionToken, wsExpiresAt: Date.now() + WS_TTL_MS });
    return wsToken;
  }

  private revokeWsTokens(sessionToken: string): void {
    for (const [wsToken, issued] of this.wsTokens) {
      if (issued.sessionToken === sessionToken) {
        this.wsTokens.delete(wsToken);
      }
    }
  }
}

/** 从 `Authorization: Bearer <token>` 取出会话 token。 */
export function bearerToken(header: string | undefined): string | null {
  if (!header) {
    return null;
  }
  const match = /^Bearer\s+(\S+)$/.exec(header);
  return match ? match[1] : null;
}
