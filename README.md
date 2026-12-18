# PoppyTroppy

PoppyTroppy is a clean-room server, native client foundation, headless protocol test suite, and browser mod loader for the HTML5 build of Poptropica.

Live instance: https://pages.eli.gift/pop/

## Install the native CLI

Linux and macOS (`linux-x64`, `linux-arm64`, `macos-arm64`, `macos-x64`):

```sh
curl -fsSL https://fracital.github.io/PoppyTroppy/install.sh | sh
```

Windows (PowerShell 5.1+ or 7+, `windows-x64`):

```powershell
irm https://fracital.github.io/PoppyTroppy/install.ps1 | iex
```

Check the installed version or pull the latest build:

```sh
poppytroppy --version
poppytroppy update
```

Set `POPPYTROPPY_INSTALL_DIR` before running the installer to override the default destination (`$HOME/.local/bin` on Linux/macOS, `%LOCALAPPDATA%\PoppyTroppy\bin` on Windows).

On Linux/macOS, `install.sh` and `poppytroppy update` also install bash completion to `~/.local/share/bash-completion/completions/poppytroppy` (`poppytroppy completion bash|zsh|install` prints or installs it manually).

## Components

- `server/poppytroppy-server`: C11 + SQLite3 backend server (default bind `0.0.0.0:8788`). Implements `game.managers.ServerCallManager` HTTP/1.1 endpoints and an RFC 6455 WebSocket SmartFoxServer 2X (SFS2X) binary multiplayer server on `/BlueBox/websocket`.
- `client-c/poppytroppy-client`: C11 native client foundation with zero external dependencies beyond `libc` and `libm`. Uses arena allocation, flat scene structs, XML scene loading, a fixed 60 Hz simulation step, and interpolated rendering.
- `client-c/headless/poppytroppy-headless`: Standalone C11 protocol test client that runs an end-to-end HTTP/1.1 account/session lifecycle and SFS2X binary WebSocket handshake + room join against `poppytroppy-server`.
- `loader/`: TypeScript + `esbuild` browser loader (`dist/loader.js`, `dist/pop-shim.js`, `dist/index.html`, `dist/pop-config.json`) with an OMORI-style runtime mod pipeline in `loader/src/mods/`:
  - `uncapped-fps.ts`: replaces the 31 FPS cap and modulo frame-skipping loop with uncapped rendering
  - `network-rewrite.ts`: redirects Poptropica API and SFS2X WebSocket traffic to the PoppyTroppy backend
  - `canvas-perf.ts`: canvas and DPR rendering fixes
  - `audio-resilience.ts`: Web Audio autoplay resume and error recovery
  - `iframe-safety.ts`: removes Coolmath iframe lockouts
  - member access mod (`loader/src/mods/`): enables member-gated islands and items locally

## Repository separation

Code and game assets live in two repositories:

- `Fracital/PoppyTroppy` (this repo): clean-room C11 source, TypeScript loader/mods, CI/CD workflows, and reverse-engineering documentation. No proprietary game JS or archived assets are committed here (`.gitignore` excludes `archive/`, `unpacked/`, `assets-repo/`, `Poptropica.js`, `sfs2x-api.js`, and `*.zip`).
- `Fracital/Poptropica`: archived HTML5 game assets and bundles. Local development and CI pull this repo on demand with `scripts/fetch-assets.sh`.

## Quick start

### Prerequisites

- `gcc` (or any C11 compiler), `make`, and `libsqlite3-dev`
- Node.js 22+ and `npm`
- `git`

### Fetch game assets

```bash
./scripts/fetch-assets.sh
```

This shallow-clones `https://github.com/Fracital/Poptropica.git` into `./assets-repo` (pass a custom path as `$1` to clone elsewhere).

### Build everything

```bash
make -C server
make -C client-c
make -C client-c/headless
(cd loader && npm ci && npm run build)
```

### Run the server and headless E2E test

Start the C11 backend on localhost port `8788`:

```bash
./server/poppytroppy-server --listen 127.0.0.1:8788 --db /tmp/poppytroppy.db
```

In another terminal, run the headless C11 protocol client against it (verifies HTTP/1.1 API calls and SFS2X binary WebSocket handshake + room join):

```bash
./client-c/headless/poppytroppy-headless --host 127.0.0.1 --port 8788
```

Use `--http-only` or `--ws-only` to run one half of the protocol suite, or `--help` for all options.

## CI and deployment

- `.github/workflows/ci.yml`: builds `poppytroppy-server`, `poppytroppy-client`, `poppytroppy-headless`, and `loader/dist`, runs `tsc --noEmit --strict`, executes the headless E2E test against a live `poppytroppy-server` process, and uploads all build artifacts.
- `.github/workflows/deploy.yml`: on push to `main` (or manual dispatch), fetches assets from `Fracital/Poptropica`, builds `poppytroppy-server` and `loader/dist`, deploys the server binary + `server/deploy/poppytroppy.service` to `fg`, and rsyncs assets overlaid with `loader/dist/` to `edge:/srv/static/pages.eli.gift/pop/`.

## Documentation

- [Architecture](docs/ARCHITECTURE.md): unpacked Haxe/OpenFL/Lime HTML5 build layout and class inventory
- [API protocol](docs/API_PROTOCOL.md): `ServerCallManager` HTTP/1.1 endpoints, auth fields, and response formats
- [SFS2X and undocumented networking](docs/SFS2X_AND_UNDOCUMENTED_NET.md): SmartFoxServer 2X binary WebSocket wire protocol and multiplayer room extensions
- [Client defects](docs/CLIENT_DEFECTS.md): 31 FPS cap, frame-pacing bugs, rendering issues, and network defects in the archived HTML5 build
- [C11 native client design](docs/C_CLIENT_DESIGN.md): arena allocator, scene data model, and 60 Hz fixed-timestep architecture for `client-c/`
- [Engine decision](docs/ENGINE_DECISION.md): rationale for keeping PoppyTroppy separate from KrunkNative and kewl
- [Security and performance](docs/SECURITY_AND_PERF.md): server hardening, protocol validation, and performance notes
