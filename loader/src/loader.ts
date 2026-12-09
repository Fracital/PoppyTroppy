import type { PopConfig, PopRuntimeConfig } from './mod-api';

interface LimeGlobal {
  embed: (
    projectName: string,
    element: string | HTMLElement,
    width: number,
    height: number,
    options?: Record<string, unknown>,
  ) => unknown;
}

declare global {
  interface Window {
    lime?: LimeGlobal;
    resizeToFit?: () => void;
    dbug?: (msg: unknown) => void;
    __POP_CONFIG__?: PopRuntimeConfig;
  }
}

(function bootPoppytroppy() {
  if (location.protocol !== 'http:' && location.protocol !== 'https:') return;

  function meta(name: string): string {
    const tag = document.querySelector(`meta[name="${name}"]`);
    return tag ? tag.getAttribute('content') || '' : '';
  }

  function detectMobile(): boolean {
    let mobile =
      /Mobi|Android|webOS|iPhone|iPad|iPod|BlackBerry|BB|PlayBook|IEMobile|Windows Phone|Kindle|Silk|Opera Mini/i.test(
        navigator.userAgent,
      );
    if (navigator.platform === 'MacIntel' && navigator.maxTouchPoints > 1) {
      mobile = true;
    }
    return mobile;
  }

  function ensureTrailingSlash(base: string): string {
    if (!base) return '';
    return base.endsWith('/') ? base : base + '/';
  }

  function loadScript(src: string, required: boolean): Promise<void> {
    return new Promise((resolve, reject) => {
      const script = document.createElement('script');
      script.src = src;
      script.async = false;
      script.onload = () => resolve();
      script.onerror = () => {
        if (required) {
          reject(new Error(`Failed to load script: ${src}`));
        } else {
          console.warn(`[PoppyLoader] Optional script failed to load: ${src}`);
          resolve();
        }
      };
      (document.body || document.head || document.documentElement).appendChild(script);
    });
  }

  function whenDomReady(): Promise<void> {
    if (document.readyState !== 'loading') return Promise.resolve();
    return new Promise((resolve) => {
      document.addEventListener('DOMContentLoaded', () => resolve(), { once: true });
    });
  }

  const configPath = meta('pop-config');
  const metaApiBase = meta('pop-api-base');
  const metaAssetBase = meta('pop-asset-base');
  const metaRoot = ensureTrailingSlash(meta('pop-root'));

  const params = new URLSearchParams(location.search);
  const queryApi = params.get('api') || '';
  const queryAssets = params.get('assets') || '';
  const queryMods = params.get('mods') || '';
  const fpsFlag = params.get('fps');
  const fpsOverlay = fpsFlag === '1' || fpsFlag === 'true';

  if (typeof window.dbug !== 'function') {
    window.dbug = (msg: unknown) => {
      if (window.console) console.log(msg);
    };
  }

  function fetchConfig(): Promise<PopConfig> {
    if (!configPath || typeof fetch !== 'function') {
      return Promise.resolve({});
    }
    return new Promise((resolve) => {
      let settled = false;
      const done = (cfg: PopConfig) => {
        if (settled) return;
        settled = true;
        resolve(cfg);
      };
      window.setTimeout(() => done({}), 2000);
      fetch(metaRoot + configPath, { cache: 'no-cache' })
        .then((r) => (r.ok ? r.json() : {}))
        .then((json) => done(json && typeof json === 'object' ? (json as PopConfig) : {}))
        .catch(() => done({}));
    });
  }

  async function start(cfg: PopConfig): Promise<void> {
    const apiBase = queryApi || cfg.api_base || metaApiBase || '/pop/api';
    const assetBase = ensureTrailingSlash(queryAssets || cfg.asset_base || metaAssetBase || '');
    const isMobile = detectMobile();

    const runtime: PopRuntimeConfig = {
      apiBase,
      assetBase,
      root: metaRoot,
      config: cfg,
      fpsOverlay,
      isMobile,
      modsQuery: queryMods,
    };

    window.__POP_CONFIG__ = runtime;

    // 1. Load pop-shim.js first so all pre-boot mods run before Poptropica.js executes
    await loadScript(metaRoot + 'pop-shim.js', true);

    const gameBase = assetBase || metaRoot;

    // 2. Load campaign helper, SmartFox2X client, and the OpenFL/Lime game bundle
    await loadScript(gameBase + 'js/campaigncmg.js', false);
    await loadScript(gameBase + 'sfs2x-api.js', false);
    await loadScript(gameBase + 'Poptropica.js', true);

    // 3. Embed Poptropica once DOM is ready and run post-boot mods
    await whenDomReady();
    if (typeof window.resizeToFit === 'function') {
      window.resizeToFit();
    }

    if (!window.lime || typeof window.lime.embed !== 'function') {
      throw new Error('window.lime.embed is unavailable after loading Poptropica.js');
    }

    window.lime.embed('Poptropica', 'haxeContent', 960, 540, {
      parameters: { isMobile, cmg_iframe: '1' },
    });

    if (window.PoppyMods && typeof window.PoppyMods.runPostBoot === 'function') {
      window.PoppyMods.runPostBoot();
    }
  }

  fetchConfig()
    .then(start)
    .catch((err) => {
      console.error('[PoppyLoader] Boot failed:', err);
    });
})();
