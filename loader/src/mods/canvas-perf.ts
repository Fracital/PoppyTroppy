import type { PopMod, PopModContext } from '../mod-api';

const GAME_WIDTH = 960;
const GAME_HEIGHT = 540;

let resizeScheduled = false;

function getStageContainer(): HTMLElement | null {
  return (
    document.getElementById('middle') ||
    document.querySelector<HTMLElement>('.game-card')
  );
}

export function resizeToFit(): void {
  const container = getStageContainer();
  const rect = container ? container.getBoundingClientRect() : null;

  const fallbackWidth =
    (document.documentElement && document.documentElement.clientWidth) ||
    window.innerWidth ||
    (window.screen ? window.screen.availWidth : GAME_WIDTH);
  const fallbackHeight =
    (document.documentElement && document.documentElement.clientHeight) ||
    window.innerHeight ||
    (window.screen ? window.screen.availHeight : GAME_HEIGHT);

  const stageWidth =
    container && container.clientWidth > 0
      ? container.clientWidth
      : rect && rect.width > 0
        ? rect.width
        : fallbackWidth;
  const stageHeight =
    container && container.clientHeight > 0
      ? container.clientHeight
      : rect && rect.height > 0
        ? rect.height
        : fallbackHeight;

  const scale = Math.min(stageWidth / GAME_WIDTH, stageHeight / GAME_HEIGHT);
  const newWidth = Math.max(1, Math.floor(GAME_WIDTH * scale));
  const newHeight = Math.max(1, Math.floor(GAME_HEIGHT * scale));
  const left = Math.floor((stageWidth - newWidth) / 2);
  const top = Math.floor((stageHeight - newHeight) / 2);

  const targets = [
    document.getElementById('haxeContent'),
    document.getElementById('videoOverlay'),
  ];

  for (const el of targets) {
    if (!el) continue;
    el.style.left = `${left}px`;
    el.style.top = `${top}px`;
    el.style.width = `${newWidth}px`;
    el.style.height = `${newHeight}px`;
  }
}

export function scheduleResizeToFit(): void {
  if (resizeScheduled) return;
  resizeScheduled = true;
  window.requestAnimationFrame(() => {
    resizeScheduled = false;
    resizeToFit();
  });
}

export const canvasPerfMod: PopMod = {
  id: 'canvas-perf',
  name: 'Canvas Performance',
  description:
    'Hints WebGL high-performance powerPreference, improves HiDPI scaling, and rAF-debounces resizeToFit.',
  defaultEnabled: true,
  phase: 'pre-boot',
  apply(_ctx: PopModContext) {
    const origGetContext = HTMLCanvasElement.prototype.getContext;

    HTMLCanvasElement.prototype.getContext = function (
      this: HTMLCanvasElement,
      contextId: string,
      options?: Record<string, unknown>,
    ) {
      if (
        contextId === 'webgl' ||
        contextId === 'webgl2' ||
        contextId === 'experimental-webgl'
      ) {
        const merged = Object.assign(
          {
            powerPreference: 'high-performance',
            antialias: true,
          },
          options || {},
        );
        return origGetContext.call(this, contextId, merged);
      }
      return origGetContext.call(this, contextId, options);
    } as typeof HTMLCanvasElement.prototype.getContext;

    // Expose debounced resizeToFit globally for compatibility with archive scripts
    (window as unknown as { resizeToFit?: () => void }).resizeToFit = scheduleResizeToFit;

    const onResize = () => scheduleResizeToFit();
    window.addEventListener('resize', onResize, { passive: true });
    window.addEventListener('orientationchange', onResize, { passive: true });

    let resizeObserver: ResizeObserver | null = null;
    const observeContainer = () => {
      resizeToFit();
      if (typeof ResizeObserver === 'function' && !resizeObserver) {
        const container = getStageContainer();
        if (container) {
          resizeObserver = new ResizeObserver(() => scheduleResizeToFit());
          resizeObserver.observe(container);
        }
      }
    };

    if (document.readyState === 'loading') {
      document.addEventListener('DOMContentLoaded', observeContainer, { once: true });
    } else {
      observeContainer();
    }

    return () => {
      HTMLCanvasElement.prototype.getContext = origGetContext;
      window.removeEventListener('resize', onResize);
      window.removeEventListener('orientationchange', onResize);
      if (resizeObserver) {
        resizeObserver.disconnect();
        resizeObserver = null;
      }
    };
  },
};
