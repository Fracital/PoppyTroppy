import type { PopMod, PopModContext } from '../mod-api';

type AudioContextCtor = typeof AudioContext;

interface WindowWithAudio extends Window {
  AudioContext?: AudioContextCtor;
  webkitAudioContext?: AudioContextCtor;
  Howler?: { ctx?: AudioContext };
}

const GESTURE_EVENTS = ['pointerdown', 'mousedown', 'keydown', 'touchstart', 'click'] as const;

export const audioResilienceMod: PopMod = {
  id: 'audio-resilience',
  name: 'Audio Resilience',
  description:
    'Tracks Web Audio contexts and auto-resumes suspended contexts on user gestures so game audio never stays muted.',
  defaultEnabled: true,
  phase: 'pre-boot',
  apply(_ctx: PopModContext) {
    const win = window as WindowWithAudio;
    const origAudioContext = win.AudioContext;
    const origWebkitAudioContext = win.webkitAudioContext;
    const contexts = new Set<AudioContext>();

    function resumeAll(): void {
      const howlerCtx = win.Howler && win.Howler.ctx;
      if (howlerCtx) {
        contexts.add(howlerCtx);
      }

      for (const ctx of contexts) {
        const state = ctx.state as string;
        if (state === 'closed') {
          contexts.delete(ctx);
          continue;
        }
        if (state === 'suspended' || state === 'interrupted') {
          ctx.resume().catch(() => {
            // Browser still requires another gesture; retry on next event
          });
        }
      }
    }

    function wrapCtor(Ctor: AudioContextCtor): AudioContextCtor {
      const Wrapped = function (
        this: AudioContext,
        contextOptions?: AudioContextOptions,
      ): AudioContext {
        const instance = new Ctor(contextOptions);
        contexts.add(instance);
        return instance;
      } as unknown as AudioContextCtor;
      Wrapped.prototype = Ctor.prototype;
      Object.setPrototypeOf(Wrapped, Ctor);
      return Wrapped;
    }

    if (origAudioContext) {
      win.AudioContext = wrapCtor(origAudioContext);
    }
    if (origWebkitAudioContext) {
      win.webkitAudioContext =
        origWebkitAudioContext === origAudioContext
          ? win.AudioContext
          : wrapCtor(origWebkitAudioContext);
    }

    for (const evt of GESTURE_EVENTS) {
      window.addEventListener(evt, resumeAll, { capture: true, passive: true });
    }

    return () => {
      if (origAudioContext) win.AudioContext = origAudioContext;
      if (origWebkitAudioContext) win.webkitAudioContext = origWebkitAudioContext;
      for (const evt of GESTURE_EVENTS) {
        window.removeEventListener(evt, resumeAll, { capture: true });
      }
      contexts.clear();
    };
  },
};
