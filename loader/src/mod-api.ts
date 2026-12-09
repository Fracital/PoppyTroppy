export type PopModPhase = 'pre-boot' | 'post-boot';

export interface PopConfig {
  api_base?: string;
  asset_base?: string;
  mods?: Record<string, boolean>;
}

export interface PopRuntimeConfig {
  apiBase: string;
  assetBase: string;
  root: string;
  config: PopConfig;
  fpsOverlay: boolean;
  isMobile: boolean;
  modsQuery: string;
}

export interface PopModContext {
  apiBase: string;
  assetBase: string;
  root: string;
  config: PopConfig;
  fpsOverlay: boolean;
  isMobile: boolean;
  isEnabled: (id: string) => boolean;
}

export interface PopMod {
  id: string;
  name: string;
  description: string;
  defaultEnabled: boolean;
  phase: PopModPhase;
  apply: (ctx: PopModContext) => void | (() => void);
  onToggle?: (enabled: boolean) => void;
}

export interface PopModInfo {
  id: string;
  name: string;
  description: string;
  phase: PopModPhase;
  enabled: boolean;
  applied: boolean;
}

const STORAGE_KEY = 'pop-mods';

function readStoredOverrides(): Record<string, boolean> {
  try {
    const raw = window.localStorage.getItem(STORAGE_KEY);
    if (!raw) return {};
    const parsed = JSON.parse(raw);
    if (parsed && typeof parsed === 'object') {
      const out: Record<string, boolean> = {};
      for (const [k, v] of Object.entries(parsed)) {
        if (typeof v === 'boolean') out[k] = v;
      }
      return out;
    }
  } catch {
    // localStorage may be unavailable in sandboxed iframes
  }
  return {};
}

function writeStoredOverrides(overrides: Record<string, boolean>): void {
  try {
    window.localStorage.setItem(STORAGE_KEY, JSON.stringify(overrides));
  } catch {
    // Ignore storage errors in restricted contexts
  }
}

export class PopModRegistry {
  private mods = new Map<string, PopMod>();
  private enabledMap = new Map<string, boolean>();
  private appliedSet = new Set<string>();
  private cleanups = new Map<string, () => void>();
  private ctx: PopModContext | null = null;

  register(mod: PopMod): void {
    this.mods.set(mod.id, mod);
    if (!this.enabledMap.has(mod.id)) {
      this.enabledMap.set(mod.id, mod.defaultEnabled);
    }
  }

  get(id: string): PopMod | undefined {
    return this.mods.get(id);
  }

  isEnabled(id: string): boolean {
    const val = this.enabledMap.get(id);
    if (typeof val === 'boolean') return val;
    const mod = this.mods.get(id);
    return mod ? mod.defaultEnabled : false;
  }

  configure(runtime: PopRuntimeConfig): PopModContext {
    // Layer precedence: mod.defaultEnabled < pop-config.json < localStorage < ?mods=
    for (const mod of this.mods.values()) {
      this.enabledMap.set(mod.id, mod.defaultEnabled);
    }

    const cfgMods = runtime.config && runtime.config.mods;
    if (cfgMods && typeof cfgMods === 'object') {
      for (const [id, enabled] of Object.entries(cfgMods)) {
        if (typeof enabled === 'boolean') {
          this.enabledMap.set(id, enabled);
        }
      }
    }

    const stored = readStoredOverrides();
    for (const [id, enabled] of Object.entries(stored)) {
      this.enabledMap.set(id, enabled);
    }

    if (runtime.modsQuery) {
      this.applyQueryOverrides(runtime.modsQuery);
    }

    this.ctx = {
      apiBase: runtime.apiBase,
      assetBase: runtime.assetBase,
      root: runtime.root,
      config: runtime.config,
      fpsOverlay: runtime.fpsOverlay,
      isMobile: runtime.isMobile,
      isEnabled: (id: string) => this.isEnabled(id),
    };

    return this.ctx;
  }

  private applyQueryOverrides(query: string): void {
    const tokens = query
      .split(',')
      .map((s) => s.trim())
      .filter(Boolean);

    for (const token of tokens) {
      if (token === 'all') {
        for (const id of this.mods.keys()) this.enabledMap.set(id, true);
        continue;
      }
      if (token === 'none') {
        for (const id of this.mods.keys()) this.enabledMap.set(id, false);
        continue;
      }
      if (token.startsWith('-') || token.startsWith('!')) {
        this.enabledMap.set(token.slice(1), false);
      } else if (token.startsWith('+')) {
        this.enabledMap.set(token.slice(1), true);
      } else {
        this.enabledMap.set(token, true);
      }
    }
  }

  runPhase(phase: PopModPhase): void {
    if (!this.ctx) {
      throw new Error('PopModRegistry.configure() must run before runPhase()');
    }
    for (const mod of this.mods.values()) {
      if (mod.phase !== phase) continue;
      if (!this.isEnabled(mod.id)) continue;
      if (this.appliedSet.has(mod.id)) continue;
      try {
        const cleanup = mod.apply(this.ctx);
        this.appliedSet.add(mod.id);
        if (typeof cleanup === 'function') {
          this.cleanups.set(mod.id, cleanup);
        }
      } catch (err) {
        console.error(`[PoppyMods] Failed to apply mod "${mod.id}":`, err);
      }
    }
  }

  setEnabled(id: string, enabled: boolean, persist = true): boolean {
    const mod = this.mods.get(id);
    if (!mod) return false;
    this.enabledMap.set(id, enabled);

    if (persist) {
      const stored = readStoredOverrides();
      stored[id] = enabled;
      writeStoredOverrides(stored);
    }

    if (mod.onToggle) {
      try {
        mod.onToggle(enabled);
      } catch (err) {
        console.error(`[PoppyMods] Toggle handler error for "${id}":`, err);
      }
    } else if (!enabled) {
      const cleanup = this.cleanups.get(id);
      if (cleanup) {
        try {
          cleanup();
        } catch (err) {
          console.error(`[PoppyMods] Cleanup error for "${id}":`, err);
        }
        this.cleanups.delete(id);
        this.appliedSet.delete(id);
      }
    } else if (enabled && !this.appliedSet.has(id) && this.ctx) {
      try {
        const cleanup = mod.apply(this.ctx);
        this.appliedSet.add(id);
        if (typeof cleanup === 'function') {
          this.cleanups.set(id, cleanup);
        }
      } catch (err) {
        console.error(`[PoppyMods] Failed to apply mod "${id}":`, err);
      }
    }

    return enabled;
  }

  enable(id: string, persist = true): boolean {
    return this.setEnabled(id, true, persist);
  }

  disable(id: string, persist = true): boolean {
    return this.setEnabled(id, false, persist);
  }

  toggle(id: string, persist = true): boolean {
    return this.setEnabled(id, !this.isEnabled(id), persist);
  }

  list(): PopModInfo[] {
    const out: PopModInfo[] = [];
    for (const mod of this.mods.values()) {
      out.push({
        id: mod.id,
        name: mod.name,
        description: mod.description,
        phase: mod.phase,
        enabled: this.isEnabled(mod.id),
        applied: this.appliedSet.has(mod.id),
      });
    }
    return out;
  }
}
