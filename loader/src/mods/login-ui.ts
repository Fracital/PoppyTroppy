import type { PopMod, PopModContext } from '../mod-api';

export type LoginMode = 'login' | 'register';

export interface PoppyLoginResult {
  login: string;
  pass_hash: string;
  dbid: string;
  profile: Record<string, unknown> | null;
}

export interface PoppyLoginAPI {
  open: (mode?: LoginMode) => void;
  close: () => void;
  isOpen: () => boolean;
  md5: (input: string) => string;
}

declare global {
  interface Window {
    PoppyLogin?: PoppyLoginAPI;
  }
}

const INTERCEPT_URL_RE = /(?:coolmathgames\.com|poptropica\.com\/login|login-page\.html|\/haxe\/?$)/i;
const STYLE_ID = 'pop-login-ui-styles';
const ROOT_ID = 'pop-login-overlay';

// Pure TypeScript RFC 1321 MD5 implementation (UTF-8 aware, lowercase hex).
const MD5_S = [
  7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
  5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
  4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
  6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
];

const MD5_K = new Uint32Array(64);
for (let i = 0; i < 64; i++) {
  MD5_K[i] = Math.floor(Math.abs(Math.sin(i + 1)) * 0x100000000) >>> 0;
}

function utf8Bytes(str: string): Uint8Array {
  if (typeof TextEncoder !== 'undefined') {
    return new TextEncoder().encode(str);
  }
  const out: number[] = [];
  for (let i = 0; i < str.length; i++) {
    let c = str.charCodeAt(i);
    if (c < 0x80) {
      out.push(c);
    } else if (c < 0x800) {
      out.push(0xc0 | (c >> 6), 0x80 | (c & 0x3f));
    } else if (c >= 0xd800 && c <= 0xdbff && i + 1 < str.length) {
      const next = str.charCodeAt(++i);
      const cp = 0x10000 + (((c & 0x3ff) << 10) | (next & 0x3ff));
      out.push(
        0xf0 | (cp >> 18),
        0x80 | ((cp >> 12) & 0x3f),
        0x80 | ((cp >> 6) & 0x3f),
        0x80 | (cp & 0x3f),
      );
    } else {
      out.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 0x3f), 0x80 | (c & 0x3f));
    }
  }
  return new Uint8Array(out);
}

export function md5Hex(input: string): string {
  const bytes = utf8Bytes(input);
  const bitLen = bytes.length * 8;
  const paddedLen = ((bytes.length + 9 + 63) >> 6) << 6;
  const buf = new Uint8Array(paddedLen);
  buf.set(bytes);
  buf[bytes.length] = 0x80;

  const view = new DataView(buf.buffer);
  view.setUint32(paddedLen - 8, bitLen >>> 0, true);
  view.setUint32(paddedLen - 4, Math.floor(bitLen / 0x100000000) >>> 0, true);

  let a0 = 0x67452301;
  let b0 = 0xefcdab89;
  let c0 = 0x98badcfe;
  let d0 = 0x10325476;

  const m = new Uint32Array(16);
  for (let offset = 0; offset < paddedLen; offset += 64) {
    for (let j = 0; j < 16; j++) {
      m[j] = view.getUint32(offset + j * 4, true);
    }

    let a = a0;
    let b = b0;
    let c = c0;
    let d = d0;

    for (let i = 0; i < 64; i++) {
      let f = 0;
      let g = 0;
      if (i < 16) {
        f = (b & c) | (~b & d);
        g = i;
      } else if (i < 32) {
        f = (d & b) | (~d & c);
        g = (5 * i + 1) & 15;
      } else if (i < 48) {
        f = b ^ c ^ d;
        g = (3 * i + 5) & 15;
      } else {
        f = c ^ (b | ~d);
        g = (7 * i) & 15;
      }

      const sum = (a + f + MD5_K[i] + m[g]) >>> 0;
      const rot = ((sum << MD5_S[i]) | (sum >>> (32 - MD5_S[i]))) >>> 0;
      a = d;
      d = c;
      c = b;
      b = (b + rot) >>> 0;
    }

    a0 = (a0 + a) >>> 0;
    b0 = (b0 + b) >>> 0;
    c0 = (c0 + c) >>> 0;
    d0 = (d0 + d) >>> 0;
  }

  const out = new Uint8Array(16);
  const outView = new DataView(out.buffer);
  outView.setUint32(0, a0, true);
  outView.setUint32(4, b0, true);
  outView.setUint32(8, c0, true);
  outView.setUint32(12, d0, true);

  let hex = '';
  for (let i = 0; i < 16; i++) {
    hex += out[i].toString(16).padStart(2, '0');
  }
  return hex;
}

function shouldInterceptUrl(raw: unknown): boolean {
  if (raw == null) return false;
  const url = String(raw);
  return INTERCEPT_URL_RE.test(url);
}

function normalizeApiBase(apiBase: string): string {
  const trimmed = (apiBase || '/pop/api').replace(/\/+$/, '');
  return trimmed || '/pop/api';
}

function ensureStyles(): void {
  if (document.getElementById(STYLE_ID)) return;
  const style = document.createElement('style');
  style.id = STYLE_ID;
  style.textContent = `
#${ROOT_ID} {
  position: absolute;
  inset: 0;
  z-index: 50;
  display: flex;
  align-items: center;
  justify-content: center;
  padding: 16px;
  background: rgba(9, 34, 72, 0.62);
  box-sizing: border-box;
  font-family: 'CreativeBlock BB', 'Billy Bold', 'Montserrat', sans-serif;
}
#${ROOT_ID}[hidden] {
  display: none;
}
#${ROOT_ID} * {
  box-sizing: border-box;
}
.pop-login-card {
  width: 100%;
  max-width: 390px;
  background: #F2F9FF;
  border: 3px solid #2B70B8;
  border-radius: 18px;
  box-shadow: 0 12px 28px rgba(0, 20, 56, 0.5), inset 0 2px 0 rgba(255, 255, 255, 0.9);
  overflow: hidden;
  color: #163B66;
}
.pop-login-ribbon {
  position: relative;
  display: flex;
  align-items: center;
  justify-content: center;
  padding: 12px 42px;
  background: linear-gradient(180deg, #9356E3 0%, #6E30BF 100%);
  border-bottom: 3px solid #4F1D91;
  color: #FFFFFF;
  text-shadow: 0 2px 0 rgba(40, 10, 82, 0.65);
}
.pop-login-title {
  margin: 0;
  font-size: 22px;
  font-weight: 700;
  letter-spacing: 0.03em;
  text-transform: uppercase;
}
.pop-login-close {
  position: absolute;
  top: 50%;
  right: 10px;
  transform: translateY(-50%);
  width: 28px;
  height: 28px;
  border: 2px solid #FFFFFF;
  border-radius: 50%;
  background: #D9415A;
  color: #FFFFFF;
  font-family: inherit;
  font-size: 17px;
  font-weight: 700;
  line-height: 1;
  cursor: pointer;
  display: flex;
  align-items: center;
  justify-content: center;
  padding: 0;
}
.pop-login-close:hover {
  background: #EE526C;
}
.pop-login-body {
  padding: 18px 22px 20px;
}
.pop-login-field {
  margin-bottom: 12px;
}
.pop-login-label {
  display: block;
  margin-bottom: 4px;
  font-size: 13px;
  font-weight: 700;
  color: #1E4E86;
  letter-spacing: 0.02em;
}
.pop-login-input {
  width: 100%;
  padding: 9px 11px;
  border: 2px solid #7CB7E8;
  border-radius: 10px;
  background: #FFFFFF;
  color: #102B4C;
  font-family: 'Montserrat', sans-serif;
  font-size: 14px;
  font-weight: 600;
  outline: none;
}
.pop-login-input:focus {
  border-color: #2B70B8;
  box-shadow: 0 0 0 3px rgba(43, 112, 184, 0.2);
}
.pop-login-row {
  display: flex;
  gap: 10px;
}
.pop-login-row .pop-login-field {
  flex: 1 1 0;
}
.pop-login-error {
  margin: 0 0 12px;
  padding: 8px 10px;
  border: 2px solid #D9415A;
  border-radius: 10px;
  background: #FFE8EC;
  color: #9A1C32;
  font-family: 'Montserrat', sans-serif;
  font-size: 12px;
  font-weight: 600;
  line-height: 1.35;
}
.pop-login-error[hidden] {
  display: none;
}
.pop-login-actions {
  display: flex;
  flex-direction: column;
  gap: 9px;
  margin-top: 6px;
}
.pop-login-btn {
  width: 100%;
  padding: 10px 14px;
  border-radius: 12px;
  font-family: inherit;
  font-size: 16px;
  font-weight: 700;
  letter-spacing: 0.03em;
  text-transform: uppercase;
  color: #FFFFFF;
  cursor: pointer;
  text-shadow: 0 1px 0 rgba(0, 0, 0, 0.35);
}
.pop-login-btn:disabled {
  opacity: 0.65;
  cursor: wait;
}
.pop-login-btn-primary {
  border: 2px solid #598F0B;
  background: linear-gradient(180deg, #9BE22F 0%, #8AD022 55%, #73B815 100%);
  box-shadow: 0 3px 0 #598F0B;
}
.pop-login-btn-primary:hover:not(:disabled) {
  background: linear-gradient(180deg, #A9EB44 0%, #95DC2B 55%, #7EC61B 100%);
}
.pop-login-btn-primary:active:not(:disabled) {
  transform: translateY(2px);
  box-shadow: 0 1px 0 #598F0B;
}
.pop-login-btn-secondary {
  border: 2px solid #1C5FA6;
  background: linear-gradient(180deg, #4AA7F5 0%, #2D8CE0 55%, #2074C4 100%);
  box-shadow: 0 3px 0 #1C5FA6;
  font-size: 14px;
}
.pop-login-btn-secondary:hover:not(:disabled) {
  background: linear-gradient(180deg, #5EB4FA 0%, #3C98EA 55%, #2A81D4 100%);
}
.pop-login-btn-secondary:active:not(:disabled) {
  transform: translateY(2px);
  box-shadow: 0 1px 0 #1C5FA6;
}
`;
  (document.head || document.documentElement).appendChild(style);
}

function saveCredentials(result: PoppyLoginResult): void {
  try {
    window.localStorage.setItem('pop_login', result.login);
    window.localStorage.setItem('pop_pass_hash', result.pass_hash);
    if (result.dbid) {
      window.localStorage.setItem('pop_dbid', result.dbid);
    }
    window.localStorage.setItem('pop_auth', JSON.stringify(result));
  } catch {
    // Ignore storage errors in restricted contexts
  }
}

export const loginUiMod: PopMod = {
  id: 'login-ui',
  name: 'In-Game Login UI',
  description:
    'Renders a Poptropica-styled HTML Login/Register dialog inside #haxeContent and intercepts external login redirects.',
  defaultEnabled: true,
  phase: 'pre-boot',
  apply(ctx: PopModContext) {
    const apiBase = normalizeApiBase(ctx.apiBase);

    let rootEl: HTMLDivElement | null = null;
    let titleEl: HTMLHeadingElement | null = null;
    let formEl: HTMLFormElement | null = null;
    let userInput: HTMLInputElement | null = null;
    let passInput: HTMLInputElement | null = null;
    let nameRowEl: HTMLDivElement | null = null;
    let fnameInput: HTMLInputElement | null = null;
    let lnameInput: HTMLInputElement | null = null;
    let errorEl: HTMLParagraphElement | null = null;
    let submitBtn: HTMLButtonElement | null = null;
    let switchBtn: HTMLButtonElement | null = null;

    let currentMode: LoginMode = 'login';
    let submitting = false;

    function setError(message: string): void {
      if (!errorEl) return;
      if (message) {
        errorEl.textContent = message;
        errorEl.hidden = false;
      } else {
        errorEl.textContent = '';
        errorEl.hidden = true;
      }
    }

    function applyMode(mode: LoginMode): void {
      currentMode = mode;
      setError('');
      if (titleEl) {
        titleEl.textContent = mode === 'login' ? 'Log In' : 'Create Account';
      }
      if (nameRowEl) {
        nameRowEl.style.display = mode === 'register' ? 'flex' : 'none';
      }
      if (submitBtn) {
        submitBtn.textContent = mode === 'login' ? 'Log In' : 'Create Account';
      }
      if (switchBtn) {
        switchBtn.textContent = mode === 'login' ? 'Create Account' : 'Back to Log In';
      }
      if (passInput) {
        passInput.autocomplete = mode === 'login' ? 'current-password' : 'new-password';
      }
    }

    function mountModal(): HTMLDivElement | null {
      const host =
        document.getElementById('haxeContent') ||
        document.getElementById('middle') ||
        document.body;
      if (!host) return null;

      ensureStyles();

      if (rootEl) {
        if (rootEl.parentElement !== host) {
          host.appendChild(rootEl);
        }
        return rootEl;
      }

      const overlay = document.createElement('div');
      overlay.id = ROOT_ID;
      overlay.hidden = true;
      overlay.setAttribute('role', 'dialog');
      overlay.setAttribute('aria-modal', 'true');
      overlay.setAttribute('aria-labelledby', 'pop-login-title');

      overlay.innerHTML = `
        <div class="pop-login-card">
          <div class="pop-login-ribbon">
            <h2 class="pop-login-title" id="pop-login-title">Log In</h2>
            <button type="button" class="pop-login-close" aria-label="Close">&times;</button>
          </div>
          <form class="pop-login-body" novalidate>
            <p class="pop-login-error" hidden></p>
            <div class="pop-login-field">
              <label class="pop-login-label" for="pop-login-user">Username</label>
              <input id="pop-login-user" class="pop-login-input" type="text" name="login" autocomplete="username" maxlength="64" required />
            </div>
            <div class="pop-login-field">
              <label class="pop-login-label" for="pop-login-pass">Password</label>
              <input id="pop-login-pass" class="pop-login-input" type="password" name="password" autocomplete="current-password" maxlength="128" required />
            </div>
            <div class="pop-login-row" data-pop-register-only="1" style="display:none">
              <div class="pop-login-field">
                <label class="pop-login-label" for="pop-login-fname">First Name</label>
                <input id="pop-login-fname" class="pop-login-input" type="text" name="fname" placeholder="Poptropican" maxlength="64" />
              </div>
              <div class="pop-login-field">
                <label class="pop-login-label" for="pop-login-lname">Last Name</label>
                <input id="pop-login-lname" class="pop-login-input" type="text" name="lname" placeholder="Hero" maxlength="64" />
              </div>
            </div>
            <div class="pop-login-actions">
              <button type="submit" class="pop-login-btn pop-login-btn-primary">Log In</button>
              <button type="button" class="pop-login-btn pop-login-btn-secondary">Create Account</button>
            </div>
          </form>
        </div>
      `;

      // Prevent Lime/OpenFL window keyboard listeners from hijacking typing inside the dialog.
      const stopKeyBubble = (e: KeyboardEvent) => {
        if (e.key === 'Escape') {
          e.preventDefault();
          e.stopPropagation();
          closeModal();
          return;
        }
        e.stopPropagation();
      };
      overlay.addEventListener('keydown', stopKeyBubble);
      overlay.addEventListener('keyup', stopKeyBubble);
      overlay.addEventListener('keypress', stopKeyBubble);

      overlay.addEventListener('click', (e) => {
        if (e.target === overlay) {
          closeModal();
        }
      });

      const closeBtn = overlay.querySelector<HTMLButtonElement>('.pop-login-close');
      closeBtn?.addEventListener('click', () => closeModal());

      titleEl = overlay.querySelector<HTMLHeadingElement>('#pop-login-title');
      formEl = overlay.querySelector<HTMLFormElement>('form');
      userInput = overlay.querySelector<HTMLInputElement>('#pop-login-user');
      passInput = overlay.querySelector<HTMLInputElement>('#pop-login-pass');
      nameRowEl = overlay.querySelector<HTMLDivElement>('[data-pop-register-only="1"]');
      fnameInput = overlay.querySelector<HTMLInputElement>('#pop-login-fname');
      lnameInput = overlay.querySelector<HTMLInputElement>('#pop-login-lname');
      errorEl = overlay.querySelector<HTMLParagraphElement>('.pop-login-error');
      submitBtn = overlay.querySelector<HTMLButtonElement>('.pop-login-btn-primary');
      switchBtn = overlay.querySelector<HTMLButtonElement>('.pop-login-btn-secondary');

      switchBtn?.addEventListener('click', () => {
        if (submitting) return;
        applyMode(currentMode === 'login' ? 'register' : 'login');
        userInput?.focus();
      });

      formEl?.addEventListener('submit', async (e) => {
        e.preventDefault();
        if (submitting) return;

        const login = (userInput?.value || '').trim();
        const password = passInput?.value || '';

        if (!login) {
          setError('Please enter a username.');
          userInput?.focus();
          return;
        }
        if (!password) {
          setError('Please enter a password.');
          passInput?.focus();
          return;
        }

        const passHash = md5Hex(password.toLowerCase());
        const endpoint = currentMode === 'login' ? 'login.php' : 'reguser.php';
        const body = new URLSearchParams();
        body.set('login', login);
        body.set('pass_hash', passHash);

        if (currentMode === 'register') {
          const fname = (fnameInput?.value || '').trim() || 'Poptropican';
          const lname = (lnameInput?.value || '').trim() || 'Hero';
          body.set('fname', fname);
          body.set('lname', lname);
          body.set('age', '12');
          body.set('gender', '1');
        }

        submitting = true;
        setError('');
        if (submitBtn) submitBtn.disabled = true;
        if (switchBtn) switchBtn.disabled = true;

        try {
          const res = await fetch(`${apiBase}/${endpoint}`, {
            method: 'POST',
            headers: {
              'Content-Type': 'application/x-www-form-urlencoded',
            },
            body: body.toString(),
          });
          const text = await res.text();
          const parsed = new URLSearchParams(text);
          const answer = parsed.get('answer') || '';

          if (answer !== 'ok') {
            setError(parsed.get('message') || 'Authentication failed.');
            return;
          }

          let profile: Record<string, unknown> | null = null;
          const rawJson = parsed.get('json');
          if (rawJson) {
            try {
              const obj = JSON.parse(rawJson);
              if (obj && typeof obj === 'object') {
                profile = obj as Record<string, unknown>;
              }
            } catch {
              // Keep profile null if JSON payload is malformed
            }
          }

          const result: PoppyLoginResult = {
            login,
            pass_hash: passHash,
            dbid: parsed.get('dbid') || '',
            profile,
          };

          saveCredentials(result);
          window.dispatchEvent(new CustomEvent('poppy-login-success', { detail: result }));
          closeModal();
        } catch {
          setError('Could not reach the PoppyTroppy server. Please try again.');
        } finally {
          submitting = false;
          if (submitBtn) submitBtn.disabled = false;
          if (switchBtn) switchBtn.disabled = false;
        }
      });

      host.appendChild(overlay);
      rootEl = overlay;
      return rootEl;
    }

    function openModal(mode: LoginMode = 'login'): void {
      const mountAndShow = () => {
        const el = mountModal();
        if (!el) return;
        applyMode(mode);
        el.hidden = false;
        window.setTimeout(() => userInput?.focus(), 0);
      };
      if (document.readyState === 'loading') {
        document.addEventListener('DOMContentLoaded', mountAndShow, { once: true });
      } else {
        mountAndShow();
      }
    }

    function closeModal(): void {
      if (rootEl) {
        rootEl.hidden = true;
      }
      setError('');
    }

    function isOpen(): boolean {
      return !!rootEl && !rootEl.hidden;
    }

    window.PoppyLogin = {
      open: openModal,
      close: closeModal,
      isOpen,
      md5: md5Hex,
    };

    // Hook window.open for external login redirects
    const origOpen = window.open;
    window.open = function (
      this: Window,
      url?: string | URL,
      target?: string,
      features?: string,
    ): Window | null {
      if (shouldInterceptUrl(url)) {
        openModal('login');
        return null;
      }
      return origOpen.call(this, url, target, features);
    };

    // Hook Location.prototype.assign / replace where permitted by the browser
    let origAssign: ((url: string | URL) => void) | null = null;
    let origReplace: ((url: string | URL) => void) | null = null;
    try {
      const locProto = Object.getPrototypeOf(window.location) as Location;
      if (locProto && typeof locProto.assign === 'function') {
        origAssign = locProto.assign;
        Object.defineProperty(locProto, 'assign', {
          configurable: true,
          writable: true,
          value(this: Location, url: string | URL) {
            if (shouldInterceptUrl(url)) {
              openModal('login');
              return;
            }
            origAssign!.call(this, url);
          },
        });
      }
      if (locProto && typeof locProto.replace === 'function') {
        origReplace = locProto.replace;
        Object.defineProperty(locProto, 'replace', {
          configurable: true,
          writable: true,
          value(this: Location, url: string | URL) {
            if (shouldInterceptUrl(url)) {
              openModal('login');
              return;
            }
            origReplace!.call(this, url);
          },
        });
      }
    } catch {
      // Some browsers freeze Location.prototype; window.open and anchor hooks still cover redirects
    }

    // Hook programmatic anchor clicks and user clicks on intercepted links
    const origAnchorClick = HTMLAnchorElement.prototype.click;
    HTMLAnchorElement.prototype.click = function (this: HTMLAnchorElement) {
      if (shouldInterceptUrl(this.href || this.getAttribute('href'))) {
        openModal('login');
        return;
      }
      return origAnchorClick.call(this);
    };

    const onDocClick = (e: MouseEvent) => {
      const target = e.target;
      if (!(target instanceof Element)) return;
      const anchor = target.closest('a[href]') as HTMLAnchorElement | null;
      if (!anchor) return;
      if (shouldInterceptUrl(anchor.href || anchor.getAttribute('href'))) {
        e.preventDefault();
        e.stopImmediatePropagation();
        openModal('login');
      }
    };
    document.addEventListener('click', onDocClick, true);

    return () => {
      window.open = origOpen;
      HTMLAnchorElement.prototype.click = origAnchorClick;
      document.removeEventListener('click', onDocClick, true);
      try {
        const locProto = Object.getPrototypeOf(window.location) as Location;
        if (locProto && origAssign) {
          Object.defineProperty(locProto, 'assign', {
            configurable: true,
            writable: true,
            value: origAssign,
          });
        }
        if (locProto && origReplace) {
          Object.defineProperty(locProto, 'replace', {
            configurable: true,
            writable: true,
            value: origReplace,
          });
        }
      } catch {
        // Ignore non-configurable Location.prototype on teardown
      }
      if (rootEl && rootEl.parentElement) {
        rootEl.parentElement.removeChild(rootEl);
      }
      rootEl = null;
      delete window.PoppyLogin;
    };
  },
};
