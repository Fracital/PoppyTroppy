import type { PopMod, PopModContext } from '../mod-api';

interface LimeWindowBackend {
  updateSize: () => void;
  setFrameRate: (fps: number) => number;
  getFrameRate?: () => number;
}

interface LimeWindow {
  context: unknown;
  onRender: { dispatch: (ctx: unknown) => void };
  __backend: LimeWindowBackend;
}

interface LimeApplication {
  __window?: LimeWindow;
  __windows: LimeWindow[];
  onUpdate: { dispatch: (dt: number) => void };
}

interface LimeHTML5Backend {
  framePeriod: number;
  currentUpdate: number;
  lastUpdate: number;
  nextUpdate: number;
  deltaTime: number;
  parent: LimeApplication;
  updateGameDevices: () => void;
  handleApplicationEvent: (timestamp?: number) => void;
  hx__closures__?: Record<number, (...args: unknown[]) => unknown>;
}

interface AshFrameTickProvider {
  previousTime: number;
  dispatch: (dtSeconds: number) => void;
  dispatchTick: (e?: unknown) => void;
}

export interface FpsStats {
  fps: number;
  frameTimeMs: number;
  uncapped: boolean;
  hooked: boolean;
}

// Cap frame delta so tab-switch or GC stalls never explode Ash physics.
const MAX_DT_MS = 50;
const MAX_DT_SEC = MAX_DT_MS / 1000;

let uncappedActive = true;
let hookedBackend: LimeHTML5Backend | null = null;
let requestedFrameRate = 31;
let overlayEl: HTMLDivElement | null = null;
let overlayVisible = false;

let sampleFrames = 0;
let sampleStart = 0;
let currentFps = 0;
let currentFrameMs = 0;

function nowMs(): number {
  return typeof performance !== 'undefined' && typeof performance.now === 'function'
    ? performance.now()
    : Date.now();
}

function isLimeHTML5Backend(obj: unknown): obj is LimeHTML5Backend {
  if (!obj || typeof obj !== 'object') return false;
  const o = obj as Partial<LimeHTML5Backend>;
  return (
    typeof o.framePeriod === 'number' &&
    typeof o.handleApplicationEvent === 'function' &&
    typeof o.updateGameDevices === 'function' &&
    !!o.parent &&
    Array.isArray(o.parent.__windows)
  );
}

function isAshTickProvider(obj: unknown): obj is AshFrameTickProvider {
  if (!obj || typeof obj !== 'object') return false;
  const o = obj as Partial<AshFrameTickProvider>;
  return (
    typeof o.dispatchTick === 'function' &&
    typeof o.dispatch === 'function' &&
    'previousTime' in o
  );
}

function ensureOverlay(): void {
  if (overlayEl) {
    overlayEl.style.display = overlayVisible ? 'block' : 'none';
    return;
  }
  if (!overlayVisible) return;

  const mount = () => {
    if (overlayEl || !document.body) return;
    const el = document.createElement('div');
    el.id = 'pop-fps-overlay';
    el.style.cssText = [
      'position:fixed',
      'top:8px',
      'right:8px',
      'z-index:99999',
      'padding:4px 8px',
      'background:rgba(0,0,0,0.72)',
      'color:#7CFC00',
      'font:600 12px/1.3 ui-monospace,SFMono-Regular,Menlo,monospace',
      'border-radius:4px',
      'pointer-events:none',
      'user-select:none',
      'white-space:pre',
    ].join(';');
    el.textContent = 'FPS: --';
    document.body.appendChild(el);
    overlayEl = el;
    overlayEl.style.display = overlayVisible ? 'block' : 'none';
  };

  if (document.body) {
    mount();
  } else {
    document.addEventListener('DOMContentLoaded', mount, { once: true });
  }
}

function recordFrame(ts: number, dtMs: number): void {
  if (sampleStart === 0) {
    sampleStart = ts;
  }
  sampleFrames++;
  currentFrameMs = dtMs;
  const elapsed = ts - sampleStart;
  if (elapsed >= 500) {
    currentFps = Math.round((sampleFrames * 1000) / elapsed);
    sampleFrames = 0;
    sampleStart = ts;
    if (overlayEl && overlayVisible) {
      const mode = uncappedActive ? 'UNCAPPED' : `${requestedFrameRate}fps`;
      overlayEl.textContent = `${currentFps} FPS (${currentFrameMs.toFixed(1)} ms) [${mode}]`;
    }
  }
}

export function setFpsOverlay(visible: boolean): void {
  overlayVisible = visible;
  ensureOverlay();
}

export function getFpsStats(): FpsStats {
  return {
    fps: currentFps,
    frameTimeMs: currentFrameMs,
    uncapped: uncappedActive,
    hooked: hookedBackend !== null,
  };
}

function patchWindowSetFrameRate(backend: LimeHTML5Backend): void {
  const win = backend.parent.__window || backend.parent.__windows[0];
  if (!win || !win.__backend) return;
  const proto = Object.getPrototypeOf(win.__backend) as LimeWindowBackend & {
    __popSetFrameRatePatched?: boolean;
  };
  if (!proto || proto.__popSetFrameRatePatched || typeof proto.setFrameRate !== 'function') {
    return;
  }
  const origSetFrameRate = proto.setFrameRate;
  proto.__popSetFrameRatePatched = true;
  proto.setFrameRate = function (this: LimeWindowBackend, fps: number): number {
    if (typeof fps === 'number' && fps > 0) {
      requestedFrameRate = fps;
    }
    if (uncappedActive) {
      // Setting 60+ tells Lime's HTML5Window.setFrameRate to set framePeriod = -1
      origSetFrameRate.call(this, 1000);
      backend.framePeriod = -1;
      return fps;
    }
    return origSetFrameRate.call(this, fps);
  };
}

function buildPatchedLoop(backend: LimeHTML5Backend): () => void {
  let lastPerf = nowMs();
  let nextPerf = lastPerf;

  const loop = function (): void {
    const windows = backend.parent.__windows;
    for (let i = 0; i < windows.length; i++) {
      windows[i].__backend.updateSize();
    }
    backend.updateGameDevices();

    const now = nowMs();
    if (uncappedActive) {
      backend.framePeriod = -1;
    }

    const shouldRun = uncappedActive || backend.framePeriod < 0 || now >= nextPerf;
    if (shouldRun) {
      const rawDt = now - lastPerf;
      const clampedDt = rawDt < 0 ? 0 : rawDt > MAX_DT_MS ? MAX_DT_MS : rawDt;

      backend.currentUpdate = Date.now();
      backend.deltaTime = clampedDt;

      const dtInt = Math.round(clampedDt);
      for (let i = 0; i < windows.length; i++) {
        const win = windows[i];
        backend.parent.onUpdate.dispatch(dtInt);
        if (win.context != null) {
          win.onRender.dispatch(win.context);
        }
      }

      if (uncappedActive || backend.framePeriod < 0) {
        nextPerf = now;
        backend.nextUpdate = backend.currentUpdate;
      } else {
        nextPerf = now - (now % backend.framePeriod) + backend.framePeriod;
        backend.nextUpdate =
          backend.currentUpdate -
          (backend.currentUpdate % backend.framePeriod) +
          backend.framePeriod;
      }
      backend.lastUpdate = backend.currentUpdate;
      lastPerf = now;
      recordFrame(now, rawDt);
    }

    window.requestAnimationFrame(loop);
  };

  return loop;
}

export const uncappedFpsMod: PopMod = {
  id: 'uncapped-fps',
  name: 'Uncapped FPS',
  description:
    'Uncaps Lime/OpenFL 31fps framePeriod throttle to native display refresh rate with safe delta-time clamping and optional FPS overlay.',
  defaultEnabled: true,
  phase: 'pre-boot',
  apply(ctx: PopModContext) {
    uncappedActive = true;
    if (ctx.fpsOverlay) {
      setFpsOverlay(true);
    }

    // Lime/OpenFL classes live inside the Poptropica.js Haxe IIFE closure.
    // Haxe's closure helper f(a, b) calls b.bind(a) once per method and caches it
    // on a.hx__closures__, so intercepting Function.prototype.bind captures the
    // live HTML5Application backend and Ash FrameTickProvider cleanly.
    const origBind = Function.prototype.bind;
    let tickHooked = false;

    Function.prototype.bind = function (this: Function, thisArg: unknown, ...args: unknown[]) {
      if (args.length === 0 && thisArg && typeof thisArg === 'object') {
        if (!hookedBackend && isLimeHTML5Backend(thisArg) && this === thisArg.handleApplicationEvent) {
          hookedBackend = thisArg;
          thisArg.framePeriod = -1;
          thisArg.nextUpdate = 0;
          patchWindowSetFrameRate(thisArg);
          const patchedLoop = buildPatchedLoop(thisArg);
          thisArg.handleApplicationEvent = patchedLoop;
          return patchedLoop;
        }

        if (!tickHooked && isAshTickProvider(thisArg) && this === thisArg.dispatchTick) {
          tickHooked = true;
          const origDispatch = thisArg.dispatch;
          thisArg.dispatch = function (this: AshFrameTickProvider, dtSeconds: number): void {
            const safeDt = dtSeconds > MAX_DT_SEC ? MAX_DT_SEC : dtSeconds < 0 ? 0 : dtSeconds;
            return origDispatch.call(this, safeDt);
          };
        }
      }

      return origBind.apply(this, [thisArg, ...args]);
    };

    return () => {
      uncappedActive = false;
      Function.prototype.bind = origBind;
      if (hookedBackend) {
        hookedBackend.framePeriod = 1000 / requestedFrameRate;
      }
      setFpsOverlay(false);
    };
  },
  onToggle(enabled: boolean) {
    uncappedActive = enabled;
    if (hookedBackend) {
      hookedBackend.framePeriod = enabled ? -1 : 1000 / requestedFrameRate;
      hookedBackend.nextUpdate = 0;
    }
  },
};
