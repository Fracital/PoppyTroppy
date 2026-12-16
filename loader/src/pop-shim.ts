import { PopModRegistry, type PopModInfo, type PopRuntimeConfig } from './mod-api';
import { audioResilienceMod } from './mods/audio-resilience';
import { canvasPerfMod } from './mods/canvas-perf';
import { hdTexturesMod } from './mods/hd-textures';
import { iframeSafetyMod } from './mods/iframe-safety';
import { loginUiMod } from './mods/login-ui';
import { membershipUnlockMod } from './mods/membership-unlock';
import { networkRewriteMod } from './mods/network-rewrite';
import { getFpsStats, setFpsOverlay, uncappedFpsMod, type FpsStats } from './mods/uncapped-fps';

export interface PoppyModsAPI {
  registry: PopModRegistry;
  list: () => PopModInfo[];
  isEnabled: (id: string) => boolean;
  enable: (id: string, persist?: boolean) => boolean;
  disable: (id: string, persist?: boolean) => boolean;
  toggle: (id: string, persist?: boolean) => boolean;
  runPostBoot: () => void;
  setFpsOverlay: (visible: boolean) => void;
  getFpsStats: () => FpsStats;
}

declare global {
  interface Window {
    __POP_CONFIG__?: PopRuntimeConfig;
    PoppyMods?: PoppyModsAPI;
    haxeCodeLoaded?: () => void;
    playwireVideo?: (flag?: string) => void;
  }
}

(function initPopShim() {
  const registry = new PopModRegistry();

  registry.register(networkRewriteMod);
  registry.register(uncappedFpsMod);
  registry.register(canvasPerfMod);
  registry.register(hdTexturesMod);
  registry.register(iframeSafetyMod);
  registry.register(audioResilienceMod);
  registry.register(membershipUnlockMod);
  registry.register(loginUiMod);

  const runtime: PopRuntimeConfig = window.__POP_CONFIG__ || {
    apiBase: '/pop/api',
    assetBase: '/pop/',
    root: '',
    config: {},
    fpsOverlay: false,
    isMobile: false,
    modsQuery: '',
  };

  registry.configure(runtime);
  registry.runPhase('pre-boot');

  if (typeof window.haxeCodeLoaded !== 'function') {
    window.haxeCodeLoaded = () => {};
  }

  // SceneManager.loadVideoInterstitial registers #haxeContent.playwireVideoDone and
  // waits for window.playwireVideo() to invoke it before calling createScene().
  // Because ShellApi checks window.location.search for "cmg_iframe=1" rather than
  // lime.embed parameters, non-Firefox desktop browsers trigger a video interstitial
  // on island travel (GenericPage.loadIsland / HomeHub.loadIslandScene) and stall
  // permanently on a black screen unless playwireVideo immediately completes it.
  if (typeof window.playwireVideo !== 'function') {
    window.playwireVideo = () => {
      const host = document.getElementById('haxeContent') as
        | (HTMLElement & { playwireVideoDone?: () => void })
        | null;
      if (host && typeof host.playwireVideoDone === 'function') {
        window.setTimeout(() => {
          host.playwireVideoDone?.();
        }, 0);
      }
    };
  }

  window.PoppyMods = {
    registry,
    list: () => registry.list(),
    isEnabled: (id: string) => registry.isEnabled(id),
    enable: (id: string, persist = true) => registry.enable(id, persist),
    disable: (id: string, persist = true) => registry.disable(id, persist),
    toggle: (id: string, persist = true) => registry.toggle(id, persist),
    runPostBoot: () => registry.runPhase('post-boot'),
    setFpsOverlay,
    getFpsStats,
  };
})();
