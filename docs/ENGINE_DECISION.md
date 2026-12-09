# Architecture decision: no shared central game engine with KrunkNative or kewl

Date: 2026-12-09

## Decision

Do **not** build a unified central game engine between `~/src/KrunkNative` and `~/src/poppytroppy`, and do **not** integrate either engine into `~/src/kewl`.

Instead, reuse only the lightweight **web loader pattern** from `~/src/KrunkNative/ui/js/loader.js` (`<meta>` tags + runtime JSON config + thin browser shim), bundled with `esbuild` (matching `~/src/powermouse`).

## Why a central engine is the wrong abstraction

1. **Zero shared runtime surface between KrunkNative and Poptropica**:
   - `~/src/KrunkNative` is a 500k+ line C11 3D FPS compiled to native OpenGL 4.5 / ANGLE GLES 3.0 and WebAssembly/WebGL2 via Emscripten, with custom triangle collision, KrunkScript VM, Lexbor+FreeType HTML engine, and a custom UDP state-machine protocol (`knet`) over WebRTC/WebTransport/WebSocket.
   - `~/src/poppytroppy` archives a 2D Haxe/OpenFL/Lime HTML5 build (`Poptropica.js`, 7.3 MB) that renders 2D SWF-lite `.zip` vector/bitmap atlases, loads `.bundle.xml` scene graphs, and persists state over stateless form-encoded HTTP `POST` calls to PHP-style endpoints.
   - Rendering, physics, asset formats, input models, scripting, and networking have zero overlap. Forcing both behind one engine abstraction would add translation overhead without sharing any real code.
2. **Precedent in `~/src/kewl` already closed this path**:
   - `~/src/kewl/docs/krunknative-engine-vendoring.md` evaluated splitting KrunkNative into an embeddable WASM engine for `kewl` and was explicitly cancelled on 2026-11-28.
   - `~/src/kewl/docs/engine/engine-split-plan.md` (2026-12-01) benchmarked `kewl`'s existing Three.js + Rapier simulation at 0.4-0.7 ms/frame and concluded WASM/C engine unification is not justified.
   - `~/src/kewl` is a 3D casino monorepo (`Astro` + `Three.js` + `Fastify` + `Prisma`) where games are pure TypeScript packages (`packages/games/*`) settled against a real-money ledger. Embedding a standalone 2D OpenFL quest game or a 500k-line C11 FPS engine into `kewl` does not fit its architecture.

## What we do reuse

- **KrunkNative loader pattern** (`~/src/KrunkNative/ui/js/loader.js`):
  - Declarative `<meta name="pop-*">` deployment knobs (`pop-config`, `pop-api-base`, `pop-asset-base`, `pop-root`).
  - Runtime `pop-config.json` fetched before boot so moving assets or the API origin is a config edit, not a rebuild.
  - Separate `pop-shim.js` loaded before the game bundle to intercept `XMLHttpRequest` and `fetch` calls targeting `https://www.poptropica.com` and rewrite them cleanly to our custom C server on `fg`.
- **powermouse bundler choice**:
  - `esbuild` (`^0.28.0`) via a fast Node build script (`loader/build.mjs`), producing minified `dist/loader.js` and `dist/pop-shim.js` in milliseconds.
- **Standalone C11 backend on `fg`**:
  - Small, zero-framework C11 + SQLite3 HTTP server (`server/src/main.c`) running alongside `fg-api` on `fg` (CT 206, port `8788`), fronted by `edge` OpenResty on `pages.eli.gift/pop/`.
