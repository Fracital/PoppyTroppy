import type { PopMod, PopModContext } from '../mod-api';

const POPTROPICA_HOST_RE = /^https?:\/\/(?:www\.)?poptropica\.com(\/.*)?$/i;
const SFS2_WS_RE = /^wss?:\/\/sfs2\.poptropica\.com(?::\d+)?(?:\/.*)?$/i;
const TERMS_PAGE_RE =
  /^(?:https?:)?\/\/(?:www\.)?poptropica\.com\/privacy\/terms-of-use\.html(?:[?#].*)?$/i;
const PRIVACY_PAGE_RE =
  /^(?:https?:)?\/\/(?:www\.)?poptropica\.com\/privacy(?:\/(?:index\.html)?)?(?:[?#].*)?$/i;
const HELP_PAGE_RE =
  /^(?:https?:)?\/\/(?:www\.)?poptropica\.com\/about\/help(?:\.html)?(?:[?#].*)?$/i;
const ASSET_PREFIX_RE = /^(?:cmg\/play\/)?(resources|manifest|island_zips|fonts|images|js)\//i;
const API_PATH_RE =
  /^(?:\/?(?:interface|brain|friends|lookCloset|games\/interface|store)\/|\/?[A-Za-z0-9_/-]+\.php(?:$|[?#]))/i;

export function rewriteWebSocketUrl(rawUrl: string): string {
  if (!rawUrl || typeof rawUrl !== 'string') return rawUrl;
  const trimmed = rawUrl.trim();
  if (!SFS2_WS_RE.test(trimmed)) return rawUrl;
  const proto =
    typeof location !== 'undefined' && location.protocol === 'https:' ? 'wss:' : 'ws:';
  const host =
    typeof location !== 'undefined' && location.host ? location.host : 'localhost';
  return `${proto}//${host}/pop/BlueBox/websocket`;
}

export function rewritePageLink(rawUrl: string): string {
  if (!rawUrl || typeof rawUrl !== 'string') return rawUrl;
  const trimmed = rawUrl.trim();
  if (TERMS_PAGE_RE.test(trimmed)) return '/pop/pages/terms.html';
  if (PRIVACY_PAGE_RE.test(trimmed)) return '/pop/pages/privacy.html';
  if (HELP_PAGE_RE.test(trimmed)) return '/pop/pages/help.html';
  return rawUrl;
}

function trimTrailingSlash(base: string): string {
  return base.replace(/\/+$/, '');
}

function ensureTrailingSlash(base: string): string {
  if (!base) return '';
  return base.endsWith('/') ? base : base + '/';
}

function joinApi(apiBase: string, path: string): string {
  const cleanBase = trimTrailingSlash(apiBase);
  const cleanPath = path.replace(/^\/+/, '');
  if (!cleanBase) return '/' + cleanPath;
  return cleanBase + '/' + cleanPath;
}

function joinAsset(assetBase: string, path: string): string {
  const cleanPath = path.replace(/^\/+/, '').replace(/^cmg\/play\//i, '');
  if (!assetBase) return cleanPath;
  return ensureTrailingSlash(assetBase) + cleanPath;
}

export function rewriteUrl(rawUrl: string, apiBase: string, assetBase: string): string {
  if (!rawUrl || typeof rawUrl !== 'string') return rawUrl;
  const trimmed = rawUrl.trim();
  if (!trimmed || trimmed.startsWith('data:') || trimmed.startsWith('blob:')) {
    return rawUrl;
  }

  // Avoid double-rewriting URLs already pointing at the configured API base
  const cleanApi = trimTrailingSlash(apiBase);
  if (cleanApi && (trimmed === cleanApi || trimmed.startsWith(cleanApi + '/'))) {
    return rawUrl;
  }

  // Full poptropica.com URLs
  const hostMatch = POPTROPICA_HOST_RE.exec(trimmed);
  if (hostMatch) {
    const rest = (hostMatch[1] || '/').replace(/^\/+/, '');
    if (!rest) {
      return joinApi(apiBase, 'status.php');
    }
    if (ASSET_PREFIX_RE.test(rest)) {
      return joinAsset(assetBase, rest);
    }
    return joinApi(apiBase, rest);
  }

  // Strip same-origin prefix so https://<this-host>/login.php rewrites to apiBase
  let pathCandidate = trimmed;
  if (typeof location !== 'undefined' && location.origin && pathCandidate.startsWith(location.origin + '/')) {
    pathCandidate = pathCandidate.slice(location.origin.length);
  } else if (/^https?:\/\//i.test(pathCandidate) || pathCandidate.startsWith('//')) {
    // Leave other external origins untouched
    return rawUrl;
  }

  // Avoid double-rewriting URLs already pointing at the configured API base
  if (cleanApi && (pathCandidate === cleanApi || pathCandidate.startsWith(cleanApi + '/'))) {
    return rawUrl;
  }

  // Root-relative or relative PHP / interface / brain / friends API calls
  if (API_PATH_RE.test(pathCandidate)) {
    return joinApi(apiBase, pathCandidate);
  }

  // Static game assets
  const cleanAsset = ensureTrailingSlash(assetBase);
  if (cleanAsset && !pathCandidate.startsWith(cleanAsset)) {
    const noLead = pathCandidate.replace(/^\/+/, '');
    if (ASSET_PREFIX_RE.test(noLead)) {
      return joinAsset(assetBase, noLead);
    }
  }

  return rawUrl;
}

export const networkRewriteMod: PopMod = {
  id: 'network-rewrite',
  name: 'Network Rewrite',
  description: 'Routes Poptropica PHP/interface API calls to api_base and game assets to asset_base.',
  defaultEnabled: true,
  phase: 'pre-boot',
  apply(ctx: PopModContext) {
    const origXhrOpen = XMLHttpRequest.prototype.open;
    const origFetch = typeof window.fetch === 'function' ? window.fetch.bind(window) : null;
    const OrigWebSocket = typeof window.WebSocket === 'function' ? window.WebSocket : null;
    const origWindowOpen = typeof window.open === 'function' ? window.open.bind(window) : null;

    XMLHttpRequest.prototype.open = function (
      this: XMLHttpRequest,
      method: string,
      url: string | URL,
      async?: boolean,
      username?: string | null,
      password?: string | null,
    ): void {
      const nextUrl =
        typeof url === 'string'
          ? rewriteUrl(url, ctx.apiBase, ctx.assetBase)
          : rewriteUrl(url.toString(), ctx.apiBase, ctx.assetBase);
      return origXhrOpen.call(
        this,
        method,
        nextUrl,
        async !== undefined ? async : true,
        username ?? null,
        password ?? null,
      );
    };

    if (origFetch) {
      window.fetch = function (input: RequestInfo | URL, init?: RequestInit): Promise<Response> {
        if (typeof input === 'string') {
          return origFetch(rewriteUrl(input, ctx.apiBase, ctx.assetBase), init);
        }
        if (input instanceof URL) {
          return origFetch(rewriteUrl(input.toString(), ctx.apiBase, ctx.assetBase), init);
        }
        if (typeof Request !== 'undefined' && input instanceof Request) {
          const rewritten = rewriteUrl(input.url, ctx.apiBase, ctx.assetBase);
          if (rewritten !== input.url) {
            return origFetch(new Request(rewritten, input), init);
          }
        }
        return origFetch(input, init);
      };
    }

    if (OrigWebSocket) {
      class PatchedWebSocket extends OrigWebSocket {
        constructor(url: string | URL, protocols?: string | string[]) {
          const raw = typeof url === 'string' ? url : url.toString();
          const nextUrl = rewriteWebSocketUrl(raw);
          if (protocols !== undefined) {
            super(nextUrl, protocols);
          } else {
            super(nextUrl);
          }
        }
      }
      window.WebSocket = PatchedWebSocket as typeof WebSocket;
    }

    if (origWindowOpen) {
      window.open = function (
        url?: string | URL,
        target?: string,
        features?: string,
      ): Window | null {
        const nextUrl =
          typeof url === 'string'
            ? rewritePageLink(url)
            : url instanceof URL
              ? rewritePageLink(url.toString())
              : url;
        return origWindowOpen(nextUrl, target, features);
      };
    }

    const onDocumentClick = (ev: MouseEvent) => {
      const target = ev.target;
      if (!(target instanceof Element)) return;
      const anchor = target.closest('a[href]');
      if (!(anchor instanceof HTMLAnchorElement)) return;
      const href = anchor.getAttribute('href');
      if (!href) return;
      const rewritten = rewritePageLink(href);
      if (rewritten !== href) {
        anchor.setAttribute('href', rewritten);
      }
    };
    document.addEventListener('click', onDocumentClick, true);

    return () => {
      XMLHttpRequest.prototype.open = origXhrOpen;
      if (origFetch) {
        window.fetch = origFetch;
      }
      if (OrigWebSocket) {
        window.WebSocket = OrigWebSocket;
      }
      if (origWindowOpen) {
        window.open = origWindowOpen;
      }
      document.removeEventListener('click', onDocumentClick, true);
    };
  },
};
