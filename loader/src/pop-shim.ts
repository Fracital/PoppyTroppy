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
