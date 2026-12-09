import type { PopMod, PopModContext } from '../mod-api';
import { scheduleResizeToFit } from './canvas-perf';

const SCROLL_KEY_CODES = new Set([32, 37, 38, 39, 40]);

function isEditableTarget(target: EventTarget | null): boolean {
  if (!target || !(target instanceof HTMLElement)) return false;
  const tag = target.tagName;
  if (tag === 'INPUT' || tag === 'TEXTAREA' || tag === 'SELECT') return true;
  return target.isContentEditable;
}

export const iframeSafetyMod: PopMod = {
  id: 'iframe-safety',
  name: 'Iframe Safety',
  description:
    'Guards window.top orientation listeners against cross-origin SecurityError and prevents accidental page scrolling on game keys.',
  defaultEnabled: true,
  phase: 'pre-boot',
  apply(_ctx: PopModContext) {
    const onOrientation = () => scheduleResizeToFit();

    // Cross-origin iframes throw SecurityError when touching window.top.addEventListener
    let topAttached = false;
    try {
      if (window.top && window.top !== window) {
        window.top.addEventListener('orientationchange', onOrientation, { passive: true });
        topAttached = true;
      }
    } catch {
      // Fall back to local window only (already handled by canvas-perf / window)
    }

    const onKeyDown = (e: KeyboardEvent) => {
      if (isEditableTarget(e.target) || isEditableTarget(document.activeElement)) return;
      const code = e.keyCode || e.which;
      if (code === 8) return;
      if (code === 9) {
        e.preventDefault();
        return;
      }
      if (
        SCROLL_KEY_CODES.has(code) &&
        (e.target === document.body ||
          e.target === document.documentElement ||
          (e.target instanceof HTMLElement && e.target.tagName === 'CANVAS'))
      ) {
        e.preventDefault();
      }
    };

    const onTouchMove = (e: TouchEvent) => {
      if (e.cancelable) {
        e.preventDefault();
      }
    };

    window.addEventListener('keydown', onKeyDown, false);
    window.addEventListener('touchmove', onTouchMove, { capture: false, passive: false });

    return () => {
      if (topAttached) {
        try {
          window.top?.removeEventListener('orientationchange', onOrientation);
        } catch {
          // Ignore cross-origin error on teardown
        }
      }
      window.removeEventListener('keydown', onKeyDown, false);
      window.removeEventListener('touchmove', onTouchMove);
    };
  },
};
