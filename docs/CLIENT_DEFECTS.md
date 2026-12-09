# Poptropica HTML5 client defects and performance audit

Date: 2026-12-09

This audit documents concrete runtime defects, frame-pacing bugs, rendering flaws, and networking issues found in the archived Coolmath Games Haxe/OpenFL/Lime HTML5 build (`archive/www.poptropica.com/cmg/play/Poptropica.js`, 7,385,753 bytes, and `archive/www.poptropica.com/cmg/play/coolmath.html`, 156 lines), cross-referenced against the unpacked class dumps in `unpacked/packages/` and `unpacked/key_classes/`.

## 1. Hardcoded 31 FPS cap and modulo frame-skipping judder

### Evidence

- `Poptropica.js` (offset 21856, `ApplicationMain` window config):
  ```js
  {allowHighDPI:!0, ..., frameRate:31, height:540, ..., width:960,
   context:{antialiasing:4, background:0, colorDepth:32, depth:!0, hardware:!0, stencil:!0}}
  ```
- `unpacked/packages/lime._internal.js` (`lime._internal.backend.html5.HTML5Window.setFrameRate`, offset 31955):
  ```js
  60 <= a ? (framePeriod = -1) : 0 < a ? (framePeriod = 1E3 / a) : (framePeriod = 1E3)
  ```
- `unpacked/packages/lime._internal.js` (`lime._internal.backend.html5.HTML5Application.handleApplicationEvent`, offset 4947):
  ```js
  this.currentUpdate = (new Date).getTime();
  if (this.currentUpdate >= this.nextUpdate) {
      this.deltaTime = this.currentUpdate - this.lastUpdate;
      ...
      this.nextUpdate = 0 > this.framePeriod
          ? this.currentUpdate
          : this.currentUpdate - this.currentUpdate % this.framePeriod + this.framePeriod;
      this.lastUpdate = this.currentUpdate;
  }
  window.requestAnimationFrame(f(this, this.handleApplicationEvent));
  ```
- `unpacked/packages/ash.tick.js` (`ash.tick.FrameTickProvider`, class `pE`):
  ```js
  this.frame = .03225806451612903; // 1 / 31
  // on mobile:
  31 != this.stage.get_frameRate() && this.stage.set_frameRate(31);
  ```

### Impact

1. The game ships locked to 31 FPS (`framePeriod = 32.258 ms`), a carryover from legacy Flash. On 60 Hz, 120 Hz, and 144 Hz monitors, `currentUpdate - currentUpdate % 32.258 + 32.258` does not align with display vsync (16.667 ms or 6.944 ms), producing uneven 2:1 and 3:2 frame-skipping judder.
2. `handleApplicationEvent` ignores the monotonic `DOMHighResTimeStamp` argument supplied by `requestAnimationFrame` and allocates `new Date().getTime()` on every vsync callback (1 ms integer resolution, vulnerable to wall-clock jumps).
3. On mobile (`ta.get_isMobileOS()`), `FrameTickProvider` bypasses `enterFrame` and drives simulation off a coarse `haxe.Timer` (`setInterval` at `Math.round(1000 / 31) = 32 ms`), desynchronizing simulation from rendering entirely.

### Mitigation

- **Browser mod (`pop-shim.js` / loader)**: Raise `stage.frameRate` to 60+ (so Lime sets `framePeriod = -1` and renders every vsync) or patch `HTML5Application` to use `performance.now()`.
- **C11 client (`client-c/`)**: Decouple simulation from rendering with a monotonic 60 Hz fixed timestep (`dt = 1/60 s`) and uncapped interpolated rendering (`alpha = accumulator / dt`).

## 2. Ash ECS fixed-timestep accumulator bug and O(N^2) per-frame churn

### Evidence

- `unpacked/packages/ash.core.js` (`ash.core.Engine.update`, offset 7795):
  ```js
  for (this.__system = this.systemList.head; null != this.__system; ) {
      if (null != this.__system.fixedTimestep) {
          if (-1 == this._linkedSystems.indexOf(this.__system.linkedUpdate)) {
              this._linkedSystems.push(this.__system.linkedUpdate);
              ...
              for (this.__s = this.systemList.head; null != this.__s; ) {
                  ...
                  this.__dt = a + this.__remainder;
                  this.__nSteps = Math.floor(this.__dt / b);
                  this.__nStepsClamped = Math.min(this.__nSteps, 1) | 0;
                  this.__remainder = this.__dt - this.__nStepsClamped * b;
                  ...
                  r && this.__remainder > b / 2 && this.__remainder < b
                      && (g.update(this.__remainder), this.__remainder = 0);
              }
          }
      }
  }
  this._linkedSystems = [];
  ```

### Impact

1. **Unbounded remainder accumulation**: `__nStepsClamped` caps execution to 1 step per frame, yet `__remainder` subtracts only `1 * b` from `__dt`. After a tab switch or GC pause (up to `a = 1.0 s`, clamped in `FrameTickProvider.dispatchTick`), `__remainder` retains up to ~0.97 s of debt and forces phantom catch-up steps over the next ~30 frames instead of clamping the incoming frame delta.
2. **Broken determinism**: When `UPDATE_MOTION_EVERY_FRAME` is set, the engine injects a variable-timestep sub-step `g.update(this.__remainder)` whenever `b/2 < __remainder < b`, mixing fixed and variable step sizes in physics.
3. **O(N^2) traversal and GC churn**: Every fixed-timestep system triggers a full inner walk of `this.systemList.head`, and `this._linkedSystems = []` allocates a fresh array every frame. Combined with OpenFL display-list transform updates and event dispatches across 246 ECS systems, this drives steady minor-GC pressure.

### Mitigation

- **C11 client (`client-c/src/pop_engine.c`)**: Clamp raw frame delta to `0.10 s` (6 sim ticks max per frame), step flat contiguous arrays of systems in O(N) with zero heap allocations per frame, and interpolate previous/current transforms at render time instead of running fractional physics steps.

## 3. Cross-origin `window.top.addEventListener` crash in `coolmath.html`

### Evidence

- `archive/www.poptropica.com/cmg/play/coolmath.html`, line 90:
  ```js
  window.addEventListener("orientationchange", reorient);
  // need for android as the orientation change isn't triggered for the embedded iframe on android chrome
  window.top.addEventListener("orientationchange", reorient);
  ```

### Impact

Whenever `coolmath.html` is embedded inside a cross-origin `<iframe>` (such as Coolmath Games or any wrapper domain), accessing `window.top.addEventListener` throws a synchronous `DOMException: Blocked a frame with origin "..." from accessing a cross-origin frame`. Because it is unguarded by `try/catch` in the `<head>` inline `<script>`, execution of the script block aborts immediately.

### Mitigation

- **Loader**: Never embed `coolmath.html` directly; our custom HTML shell replaces it and registers resize/orientation listeners only on `window` (or inside a `try/catch`).

## 4. Layout thrashing, broken HiDPI scaling, and viewport meta mismatch

### Evidence

- `archive/www.poptropica.com/cmg/play/coolmath.html`, lines 12 and 26-31:
  ```html
  <meta name="viewport" id="mvp" content="width=960">
  ```
  ```js
  var meta = document.getElementById("viewport"); // always null; id is "mvp"
  ```
- `archive/www.poptropica.com/cmg/play/coolmath.html`, lines 54-83 (`resizeToFit`) and 147 (`lime.embed`):
  - `resizeToFit()` reads `document.body.clientWidth` and `document.body.clientHeight`, then writes 8 separate `.style.top`/`.width`/`.height`/`.left` properties across `#haxeContent` and `#videoOverlay`.
  - Line 147 embeds Lime with fixed logical dimensions `960, 540`.
- `unpacked/packages/lime._internal.js` (`HTML5Window.updateSize`, offset 36584):
  - Called unconditionally on **every `requestAnimationFrame` tick** from `handleApplicationEvent`.
  - Reads `this.parent.element.clientWidth` and `clientHeight` every frame, forcing a synchronous layout check if any DOM style changed.
  - Because `setWidth = 960` and `setHeight = 540` are non-zero, `updateSize()` takes the `else` branch: it never resizes the backing `canvas.width` / `canvas.height` and only stretches `canvas.style.width` and `canvas.style.height` via CSS.

### Impact

1. The HiDPI viewport adjustment in `coolmath.html` is dead code because `getElementById("viewport")` never matches `id="mvp"`.
2. On 1080p, 1440p, and 4K displays, the WebGL backing buffer stays locked at `960 * dpr x 540 * dpr` (or `960x540` at 1x) and is bilinearly stretched by CSS to fill the viewport, causing visible blur on vector art and UI text.
3. Calling `element.clientWidth` / `clientHeight` inside every rAF tick couples DOM layout to the render loop.

### Mitigation

- **Loader**: Use a `ResizeObserver` on the game container and size the canvas cleanly without polling `clientWidth` per frame.
- **C11 client (`client-c/`)**: Render directly at native framebuffer pixel resolution using an orthographic camera scaled to the viewport, keeping vector/UI edges sharp at any DPI.

## 5. Suboptimal WebGL context defaults

### Evidence

- `unpacked/packages/lime._internal.js` (`HTML5Window.createContext`, offset 22700):
  ```js
  b = {
      alpha: d || 16 < g,
      antialias: h,
      depth: k,
      premultipliedAlpha: !0,
      stencil: b,
      preserveDrawingBuffer: !1,
      failIfMajorPerformanceCaveat: !1
  };
  ```
- Combined with `ApplicationMain` defaults (`colorDepth: 32`, `antialiasing: 4`, `depth: true`, `stencil: true`):
  - `16 < 32` evaluates to `true`, forcing `alpha: true` on an opaque `#000000` game canvas.
  - `depth: true` allocates a depth buffer for a purely 2D painter's-order display list.
  - `antialias: true` enables full-screen MSAA on top of already rasterized SWF-lite bitmap atlases.
  - `powerPreference` is omitted (defaults to `"default"`, allowing integrated GPU selection on dual-GPU laptops).

### Impact

Unnecessary alpha compositing between the WebGL backbuffer and the HTML compositor, wasted VRAM and fill-rate bandwidth for 4x MSAA + depth attachment on a 2D sprite renderer, and no `powerPreference: "high-performance"` hint.

### Mitigation

- **Browser mod**: Intercept `HTMLCanvasElement.prototype.getContext` in `pop-shim.js` to set `alpha: false` and `powerPreference: "high-performance"` when safe.
- **C11 client**: Use an opaque RGB swapchain with no depth buffer and batched 2D textured quads.

## 6. Synchronous XML parsing and redundant bundle unpacking

### Evidence

- `unpacked/packages/engine.managers.js` (`FileManager.loadXmlBundle`, offset 2573):
  - Fetches `<prefix>.bundle.xml` and calls `A.parse(q.data)` (`Xml.parse`) synchronously on the main thread, constructing a full Haxe `Xml` DOM tree.
- `unpacked/key_classes/game.managers.SceneDataManager.js` (`gotBundle`, offset 830):
  ```js
  for (a = a.firstElement().elements(); a.hasNext(); ) {
      var H = a.next(), h = A.createDocument();
      h.addChild(H.firstElement());
      H = H.get("path");
      H = this.getFullUrl(M.substr(H, 1, null), c);
      this._scene.shellApi.get_fileManager().setCache(H, h);
  }
  ```
  - Reparents every `<file>` child into a new `Xml` document and caches it under the full URL. If a bundle request fails (404), it falls back to `loadFiles` and issues separate HTTP requests for every XML file (`scene.xml`, `hits.xml`, `doors.xml`, `npcs.xml`, `dialog.xml`, `sounds.xml`).

### Impact

Large scene bundles (for example `hub/homeHub.bundle.xml` at 29,378 bytes, 750 lines) block the main thread during synchronous recursive-descent Haxe XML parsing and allocate thousands of short-lived `Xml` node objects, causing scene-transition hitches.

### Mitigation

- **C11 client (`client-c/src/pop_xml.c`, `pop_scene.c`)**: Parse `.bundle.xml` in a single linear pass directly into a scratch arena with zero-copy string slices (`pop_str_t`), extracting scene layers, hits, doors, NPCs, and bounds in microseconds with zero `malloc`/`free` calls.

## 7. Un-resumed WebAudio `AudioContext` at boot

### Evidence

- `unpacked/packages/lime.media.js` (`lime.media.AudioContext`, class `Z$`, offset 2282):
  ```js
  window.AudioContext = window.AudioContext || window.webkitAudioContext;
  this.web = new window.AudioContext;
  this.type = "web";
  ```
- Searching all 7.38 MB of `Poptropica.js` for `.resume()` finds zero calls on `lime.media.AudioContext.web` (only particle counter `.resume()` calls and Howler.js's separate internal `N.ctx` at offset 7305707).

### Impact

1. Two separate `AudioContext` instances are created eagerly at page load before any user gesture (`lime.media.AudioContext` and Howler's `N.ctx`).
2. Modern browsers start both contexts in `"suspended"` state under autoplay policy. While Howler attempts `_autoResume()` on pointer/key events, Lime's own `AudioContext` is never resumed, silently dropping audio routed through Lime/OpenFL `Sound` until unlocked externally.

### Mitigation

- **Loader (`pop-shim.js`)**: Track constructed `AudioContext` instances and call `.resume()` on the first `pointerdown` / `keydown` user gesture.
- **C11 client**: Initialize audio explicitly on an OS audio backend (SDL3 / miniaudio) with no browser autoplay gate.

## 8. `isLocalServer()` hardcodes `https://www.poptropica.com` and has two URL bugs

### Evidence

- `unpacked/packages/com.poptropica.js` (`com.poptropica.shellSteps.shared.ConfigureGame` / `hP`, offset 18431):
  ```js
  var a = Jb.getBrowserHostFromLoaderUrl(cc.applicationUrl);
  this.get_shellApi().get_siteProxy().secureHost = "https://" + a;
  this.get_shellApi().get_siteProxy().isLocalServer()
      && (this.get_shellApi().get_siteProxy().secureHost = "https://www.poptropica.com");
  ```
- `unpacked/packages/game.proxy.js` (`isLocalServer`, class `mt`):
  ```js
  return 0 == a.indexOf("127.0.0.1") || 0 == a.indexOf("10.") || 0 == a.indexOf("192.168.")
      || 0 == a.indexOf("172.") && (a = a.substring(4, a.indexOf(".", 4)), a = B.parseInt(a), 16 <= a && 32 >= a)
      ? !0
      : 0 == this.secureHost.indexOf("localhost");
  ```

### Impact

1. Any local or LAN deployment (`127.0.0.1`, `10.*`, `192.168.*`, `172.16-31.*`) is forced to send all API requests to `https://www.poptropica.com`, breaking self-hosted and offline play.
2. `0 == this.secureHost.indexOf("localhost")` is always `false` because `secureHost` was just prefixed with `"https://"`.
3. The RFC 1918 check uses `32 >= a` instead of `31 >= a`, misclassifying `172.32.x.x` (public IP space) as local.

### Mitigation

- **Loader (`pop-shim.js`)**: Rewrite `XMLHttpRequest` and `fetch` URLs targeting `https://www.poptropica.com` to the configured `pop-api-base` from `pop-config.json`.
- **C11 client**: Read the API base URL directly from CLI flags or config with no hardcoded domain fallback.

## 9. SmartFox2X connection hang and hardcoded domain lock when offline

### Evidence

- `unpacked/key_classes/game.managers.SmartFoxManager.js` (class `Vd`):
  - `construct()` immediately calls `getFeatureStatus("smartfox_test", onTestStatus)`.
  - `connect()` starts a 6,000 ms timer (`new Qk(6E3, 1)`) and calls `getFeatureStatus("smartfox", onLiveStatus)`.
  - `connectSmartFox()` contains a dead expression (`ta.get_isMobileOS() || isLocalServer() || isXpopServer();`) and then unconditionally connects to `wss://sfs2.poptropica.com:8443`:
    ```js
    var a = "sfs2.poptropica.com";
    0 < this.overrideHost.length && (a = this.overrideHost);
    this.smartFox.connect(a, 8443, !0);
    ```
  - `set_OverrideHost(a)` rejects any host that does not end in `".poptropica.com"` (`".poptropica.com" == M.substr(a, a.length - 15, 15)`).

### Impact

When offline or self-hosted, entering any common room or triggering `smartfox_test` stalls for 6 seconds waiting on `sfs2.poptropica.com:8443`, then surfaces a timeout/disconnect popup (`"Your connection timed out, please try again later."`). Even `overrideHost` cannot point at a self-hosted domain unless it ends in `.poptropica.com`.

### Mitigation

- **Backend (`server/`)**: Return `{"feature_status":"off"}` for `getFeatureStatus("smartfox")` and `getFeatureStatus("smartfox_test")` so the client skips WebSocket dials cleanly.
- **C11 client**: Treat multiplayer as an optional, non-blocking transport that never gates single-player scene entry.
