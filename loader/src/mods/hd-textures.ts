import type { PopMod, PopModContext } from '../mod-api';

type AnyWebGLContext = WebGLRenderingContext | WebGL2RenderingContext;

interface AnisotropicExt {
  readonly TEXTURE_MAX_ANISOTROPY_EXT: number;
  readonly MAX_TEXTURE_MAX_ANISOTROPY_EXT: number;
}

interface ContextCaps {
  maxTexSize: number;
  anisoExt: AnisotropicExt | null;
  maxAniso: number;
}

interface GpuUpscaler {
  canvas: HTMLCanvasElement;
  gl: AnyWebGLContext;
  program: WebGLProgram;
  texture: WebGLTexture;
  vbo: WebGLBuffer;
  uTexSizeLoc: WebGLUniformLocation | null;
  uSharpnessLoc: WebGLUniformLocation | null;
  lost: boolean;
}

const MIN_UPSCALE_DIM = 32;
const MAX_UPSCALE_DIM = 2048;
const MAX_ANISOTROPY = 16;
const CAS_SHARPNESS = 0.65;

const VERTEX_SHADER_SRC = `
attribute vec2 aPos;
varying vec2 vUv;
void main() {
  vUv = aPos * 0.5 + 0.5;
  gl_Position = vec4(aPos, 0.0, 1.0);
}
`;

// 2x Catmull-Rom bicubic upscaler with premultiplied-alpha-safe Contrast Adaptive Sharpening.
// The source texture is uploaded with UNPACK_PREMULTIPLY_ALPHA_WEBGL=1 so RGB channels are
// already weighted by alpha, preventing dark halos from bleeding out of transparent regions.
const FRAGMENT_SHADER_SRC = `
precision highp float;
uniform sampler2D uTex;
uniform vec2 uTexSize;
uniform float uSharpness;
varying vec2 vUv;

vec4 sampleBicubic5(vec2 uv) {
  vec2 texPos = uv * uTexSize - 0.5;
  vec2 f = fract(texPos);
  vec2 base = texPos - f;

  vec2 f2 = f * f;
  vec2 f3 = f2 * f;

  vec2 w0 = -0.5 * f3 + f2 - 0.5 * f;
  vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
  vec2 w2 = -1.5 * f3 + 2.0 * f2 + 0.5 * f;
  vec2 w3 = 0.5 * f3 - 0.5 * f2;

  vec2 w12 = w1 + w2;
  vec2 offset12 = w2 / max(w12, vec2(1e-5));

  vec2 invSize = 1.0 / uTexSize;
  vec2 tc0 = (base - 0.5) * invSize;
  vec2 tc3 = (base + 2.5) * invSize;
  vec2 tc12 = (base + 0.5 + offset12) * invSize;

  vec4 s0 = texture2D(uTex, vec2(tc12.x, tc0.y)) * (w12.x * w0.y);
  vec4 s1 = texture2D(uTex, vec2(tc0.x, tc12.y)) * (w0.x * w12.y);
  vec4 s2 = texture2D(uTex, vec2(tc12.x, tc12.y)) * (w12.x * w12.y);
  vec4 s3 = texture2D(uTex, vec2(tc3.x, tc12.y)) * (w3.x * w12.y);
  vec4 s4 = texture2D(uTex, vec2(tc12.x, tc3.y)) * (w12.x * w3.y);

  float norm = (w12.x * w0.y) + (w0.x * w12.y) + (w12.x * w12.y) + (w3.x * w12.y) + (w12.x * w3.y);
  vec4 result = (s0 + s1 + s2 + s3 + s4) / max(norm, 1e-5);
  result.a = clamp(result.a, 0.0, 1.0);
  result.rgb = clamp(result.rgb, vec3(0.0), vec3(result.a));
  return result;
}

void main() {
  vec4 c = sampleBicubic5(vUv);
  if (c.a <= 1e-4) {
    gl_FragColor = vec4(0.0);
    return;
  }

  vec2 stepUv = 0.5 / uTexSize;
  vec4 n = texture2D(uTex, vUv + vec2(0.0, stepUv.y));
  vec4 s = texture2D(uTex, vUv - vec2(0.0, stepUv.y));
  vec4 e = texture2D(uTex, vUv + vec2(stepUv.x, 0.0));
  vec4 w = texture2D(uTex, vUv - vec2(stepUv.x, 0.0));

  float minA = min(c.a, min(min(n.a, s.a), min(e.a, w.a)));
  float maxA = max(c.a, max(max(n.a, s.a), max(e.a, w.a)));

  // Only apply RGB CAS sharpening where neighbors are opaque enough that transparent
  // texels cannot introduce dark ringing around cartoon silhouettes.
  float interiorMask = smoothstep(0.05, 0.6, minA);

  vec3 minRgb = min(c.rgb, min(min(n.rgb, s.rgb), min(e.rgb, w.rgb)));
  vec3 maxRgb = max(c.rgb, max(max(n.rgb, s.rgb), max(e.rgb, w.rgb)));

  vec3 amp = clamp(min(minRgb, vec3(c.a) - maxRgb) / max(maxRgb, vec3(1e-4)), 0.0, 1.0);
  amp = sqrt(amp);

  float peak = -1.0 / mix(8.0, 5.0, uSharpness);
  vec3 weight = amp * peak * interiorMask;
  vec3 sharpRgb = (c.rgb + (n.rgb + s.rgb + e.rgb + w.rgb) * weight) / (1.0 + 4.0 * weight);
  sharpRgb = clamp(sharpRgb, vec3(0.0), vec3(c.a));

  // Gentle edge-preserving alpha tightening on silhouettes without shifting straight RGB color.
  float avgA = 0.25 * (n.a + s.a + e.a + w.a);
  float sharpA = clamp(c.a + (c.a - avgA) * (0.35 * uSharpness), minA, maxA);
  sharpA = clamp(sharpA, 0.0, 1.0);

  vec3 outRgb = sharpRgb * (sharpA / max(c.a, 1e-4));
  outRgb = clamp(outRgb, vec3(0.0), vec3(sharpA));

  gl_FragColor = vec4(outRgb, sharpA);
}
`;

function compileShader(gl: AnyWebGLContext, type: number, src: string): WebGLShader | null {
  const shader = gl.createShader(type);
  if (!shader) return null;
  gl.shaderSource(shader, src);
  gl.compileShader(shader);
  if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) {
    gl.deleteShader(shader);
    return null;
  }
  return shader;
}

function createGpuUpscaler(): GpuUpscaler | null {
  try {
    const canvas = document.createElement('canvas');
    const attrs: WebGLContextAttributes = {
      alpha: true,
      antialias: false,
      depth: false,
      stencil: false,
      premultipliedAlpha: true,
      preserveDrawingBuffer: true,
      powerPreference: 'high-performance',
    };
    const gl =
      (canvas.getContext('webgl2', attrs) as WebGL2RenderingContext | null) ||
      (canvas.getContext('webgl', attrs) as WebGLRenderingContext | null);
    if (!gl) return null;

    const vs = compileShader(gl, gl.VERTEX_SHADER, VERTEX_SHADER_SRC);
    const fs = compileShader(gl, gl.FRAGMENT_SHADER, FRAGMENT_SHADER_SRC);
    if (!vs || !fs) {
      if (vs) gl.deleteShader(vs);
      if (fs) gl.deleteShader(fs);
      return null;
    }

    const program = gl.createProgram();
    if (!program) {
      gl.deleteShader(vs);
      gl.deleteShader(fs);
      return null;
    }
    gl.attachShader(program, vs);
    gl.attachShader(program, fs);
    gl.linkProgram(program);
    gl.deleteShader(vs);
    gl.deleteShader(fs);

    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) {
      gl.deleteProgram(program);
      return null;
    }

    const texture = gl.createTexture();
    const vbo = gl.createBuffer();
    if (!texture || !vbo) {
      if (texture) gl.deleteTexture(texture);
      if (vbo) gl.deleteBuffer(vbo);
      gl.deleteProgram(program);
      return null;
    }

    gl.bindBuffer(gl.ARRAY_BUFFER, vbo);
    gl.bufferData(
      gl.ARRAY_BUFFER,
      new Float32Array([-1, -1, 1, -1, -1, 1, 1, 1]),
      gl.STATIC_DRAW,
    );

    const aPosLoc = gl.getAttribLocation(program, 'aPos');
    gl.enableVertexAttribArray(aPosLoc);
    gl.vertexAttribPointer(aPosLoc, 2, gl.FLOAT, false, 0, 0);

    gl.useProgram(program);
    const uTexLoc = gl.getUniformLocation(program, 'uTex');
    if (uTexLoc) gl.uniform1i(uTexLoc, 0);

    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, texture);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.disable(gl.BLEND);
    gl.disable(gl.DEPTH_TEST);
    gl.disable(gl.SCISSOR_TEST);

    const upscaler: GpuUpscaler = {
      canvas,
      gl,
      program,
      texture,
      vbo,
      uTexSizeLoc: gl.getUniformLocation(program, 'uTexSize'),
      uSharpnessLoc: gl.getUniformLocation(program, 'uSharpness'),
      lost: false,
    };

    canvas.addEventListener(
      'webglcontextlost',
      (e) => {
        e.preventDefault();
        upscaler.lost = true;
      },
      false,
    );

    return upscaler;
  } catch {
    return null;
  }
}

function disposeGpuUpscaler(upscaler: GpuUpscaler): void {
  try {
    const { gl } = upscaler;
    gl.deleteTexture(upscaler.texture);
    gl.deleteBuffer(upscaler.vbo);
    gl.deleteProgram(upscaler.program);
    upscaler.canvas.width = 0;
    upscaler.canvas.height = 0;
  } catch {
    // Ignore teardown errors on lost contexts
  }
}

function getSourceDimensions(
  source: unknown,
): { el: HTMLImageElement | HTMLCanvasElement; w: number; h: number } | null {
  if (typeof HTMLImageElement !== 'undefined' && source instanceof HTMLImageElement) {
    if (!source.complete || source.naturalWidth <= 0 || source.naturalHeight <= 0) {
      return null;
    }
    return { el: source, w: source.naturalWidth, h: source.naturalHeight };
  }
  if (typeof HTMLCanvasElement !== 'undefined' && source instanceof HTMLCanvasElement) {
    if (source.width <= 0 || source.height <= 0) {
      return null;
    }
    return { el: source, w: source.width, h: source.height };
  }
  return null;
}

export const hdTexturesMod: PopMod = {
  id: 'hd-textures',
  name: 'Super HD Graphics',
  description:
    'Supersamples the WebGL framebuffer (2x-3x HiDPI) and applies GPU 2x edge-preserving bicubic + alpha-safe CAS sharpening with anisotropic filtering.',
  defaultEnabled: true,
  phase: 'pre-boot',
  apply(_ctx: PopModContext) {
    // 1. Supersample HiDPI framebuffer by presenting an effective DPR of 2x-3x to Lime.
    // Lime HTML5 scales canvas.width/height by window.devicePixelRatio while keeping
    // mouse hit coordinates mapped to logical rect.width/height.
    const nativeDpr =
      typeof window.devicePixelRatio === 'number' && window.devicePixelRatio > 0
        ? window.devicePixelRatio
        : 1;
    const effectiveDpr = Math.min(3, Math.max(nativeDpr, 2));
    const origDprDesc = Object.getOwnPropertyDescriptor(window, 'devicePixelRatio');
    let dprPatched = false;

    if (effectiveDpr !== nativeDpr) {
      try {
        Object.defineProperty(window, 'devicePixelRatio', {
          configurable: true,
          enumerable: true,
          get: () => effectiveDpr,
        });
        dprPatched = true;
      } catch {
        // Leave native DPR intact if the host marks devicePixelRatio non-configurable
      }
    }

    // 2. Wrap WebGL1 + WebGL2 texImage2D with a 2x GPU upscaler + Canvas2D fallback.
    const capsCache = new WeakMap<AnyWebGLContext, ContextCaps>();
    let gpuUpscaler: GpuUpscaler | null = null;
    let gpuInitAttempted = false;
    let fallbackCanvas: HTMLCanvasElement | null = null;
    let fallbackCtx: CanvasRenderingContext2D | null = null;
    let inUpscaler = false;

    function getCaps(gl: AnyWebGLContext): ContextCaps {
      const cached = capsCache.get(gl);
      if (cached) return cached;

      let maxTexSize = 4096;
      try {
        const param = gl.getParameter(gl.MAX_TEXTURE_SIZE);
        if (typeof param === 'number' && param > 0) {
          maxTexSize = param;
        }
      } catch {
        // Use conservative fallback
      }

      let anisoExt: AnisotropicExt | null = null;
      let maxAniso = 1;
      try {
        anisoExt = (gl.getExtension('EXT_texture_filter_anisotropic') ||
          gl.getExtension('MOZ_EXT_texture_filter_anisotropic') ||
          gl.getExtension('WEBKIT_EXT_texture_filter_anisotropic')) as AnisotropicExt | null;
        if (anisoExt) {
          const val = gl.getParameter(anisoExt.MAX_TEXTURE_MAX_ANISOTROPY_EXT);
          if (typeof val === 'number' && val > 1) {
            maxAniso = Math.min(MAX_ANISOTROPY, val);
          }
        }
      } catch {
        anisoExt = null;
      }

      const caps: ContextCaps = { maxTexSize, anisoExt, maxAniso };
      capsCache.set(gl, caps);
      return caps;
    }

    function upscaleWithGpu(
      source: HTMLImageElement | HTMLCanvasElement,
      w: number,
      h: number,
    ): HTMLCanvasElement | null {
      if (gpuUpscaler && gpuUpscaler.lost) {
        disposeGpuUpscaler(gpuUpscaler);
        gpuUpscaler = null;
        gpuInitAttempted = false;
      }
      if (!gpuUpscaler && !gpuInitAttempted) {
        gpuInitAttempted = true;
        gpuUpscaler = createGpuUpscaler();
      }
      if (!gpuUpscaler) return null;

      const { canvas, gl, texture, uTexSizeLoc, uSharpnessLoc } = gpuUpscaler;
      const outW = w * 2;
      const outH = h * 2;

      if (canvas.width !== outW || canvas.height !== outH) {
        canvas.width = outW;
        canvas.height = outH;
      }

      gl.viewport(0, 0, outW, outH);
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(gl.TEXTURE_2D, texture);
      gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, 1);
      gl.pixelStorei(gl.UNPACK_PREMULTIPLY_ALPHA_WEBGL, 1);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, source);

      if (uTexSizeLoc) gl.uniform2f(uTexSizeLoc, w, h);
      if (uSharpnessLoc) gl.uniform1f(uSharpnessLoc, CAS_SHARPNESS);

      gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
      return canvas;
    }

    function upscaleWithCanvas2D(
      source: HTMLImageElement | HTMLCanvasElement,
      w: number,
      h: number,
    ): HTMLCanvasElement | null {
      try {
        if (!fallbackCanvas) {
          fallbackCanvas = document.createElement('canvas');
          fallbackCtx = fallbackCanvas.getContext('2d');
        }
        if (!fallbackCtx) return null;

        const outW = w * 2;
        const outH = h * 2;
        if (fallbackCanvas.width !== outW || fallbackCanvas.height !== outH) {
          fallbackCanvas.width = outW;
          fallbackCanvas.height = outH;
        } else {
          fallbackCtx.clearRect(0, 0, outW, outH);
        }

        fallbackCtx.imageSmoothingEnabled = true;
        fallbackCtx.imageSmoothingQuality = 'high';
        fallbackCtx.drawImage(source, 0, 0, outW, outH);
        return fallbackCanvas;
      } catch {
        return null;
      }
    }

    function applyTextureFiltering(gl: AnyWebGLContext, target: number, caps: ContextCaps): void {
      try {
        gl.texParameteri(target, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
        gl.texParameteri(target, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
        if (caps.anisoExt && caps.maxAniso > 1) {
          gl.texParameterf(target, caps.anisoExt.TEXTURE_MAX_ANISOTROPY_EXT, caps.maxAniso);
        }
      } catch {
        // Ignore driver rejections on unsupported formats
      }
    }

    function wrapTexImage2D<T extends AnyWebGLContext>(
      proto: T,
    ): (() => void) | null {
      const origTexImage2D = proto.texImage2D as (...args: unknown[]) => void;
      if (typeof origTexImage2D !== 'function') return null;

      proto.texImage2D = function (this: T, ...args: unknown[]) {
        if (inUpscaler || args.length !== 6) {
          return origTexImage2D.apply(this, args);
        }

        const target = args[0] as number;
        const level = args[1] as number;
        const internalformat = args[2] as number;
        const format = args[3] as number;
        const type = args[4] as number;
        const source = args[5];

        if (
          target !== this.TEXTURE_2D ||
          level !== 0 ||
          type !== this.UNSIGNED_BYTE ||
          (format !== this.RGBA && format !== this.RGB)
        ) {
          return origTexImage2D.apply(this, args);
        }

        const dims = getSourceDimensions(source);
        if (
          !dims ||
          (gpuUpscaler && dims.el === gpuUpscaler.canvas) ||
          dims.el === fallbackCanvas
        ) {
          return origTexImage2D.apply(this, args);
        }

        const { el, w, h } = dims;
        if (
          w < MIN_UPSCALE_DIM ||
          h < MIN_UPSCALE_DIM ||
          w > MAX_UPSCALE_DIM ||
          h > MAX_UPSCALE_DIM
        ) {
          return origTexImage2D.apply(this, args);
        }

        const caps = getCaps(this);
        if (w * 2 > caps.maxTexSize || h * 2 > caps.maxTexSize) {
          return origTexImage2D.apply(this, args);
        }

        let upscaled: HTMLCanvasElement | null = null;
        inUpscaler = true;
        try {
          upscaled = upscaleWithGpu(el, w, h) || upscaleWithCanvas2D(el, w, h);
        } catch {
          upscaled = null;
        } finally {
          inUpscaler = false;
        }

        if (upscaled) {
          try {
            origTexImage2D.call(this, target, 0, internalformat, format, type, upscaled);
            applyTextureFiltering(this, target, caps);
            return;
          } catch {
            // Fall through to original upload if the host GL context rejects the upscaled canvas
          }
        }

        return origTexImage2D.apply(this, args);
      } as T['texImage2D'];

      return () => {
        proto.texImage2D = origTexImage2D as T['texImage2D'];
      };
    }

    const restores: Array<() => void> = [];
    if (typeof WebGLRenderingContext !== 'undefined' && WebGLRenderingContext.prototype) {
      const r = wrapTexImage2D(WebGLRenderingContext.prototype);
      if (r) restores.push(r);
    }
    if (typeof WebGL2RenderingContext !== 'undefined' && WebGL2RenderingContext.prototype) {
      const r = wrapTexImage2D(WebGL2RenderingContext.prototype);
      if (r) restores.push(r);
    }

    return () => {
      for (const restore of restores) {
        restore();
      }
      if (gpuUpscaler) {
        disposeGpuUpscaler(gpuUpscaler);
        gpuUpscaler = null;
      }
      fallbackCanvas = null;
      fallbackCtx = null;

      if (dprPatched) {
        try {
          if (origDprDesc) {
            Object.defineProperty(window, 'devicePixelRatio', origDprDesc);
          } else {
            delete (window as unknown as Record<string, unknown>).devicePixelRatio;
          }
        } catch {
          // Ignore restore failure
        }
      }
    };
  },
};
