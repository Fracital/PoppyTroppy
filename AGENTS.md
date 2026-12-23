# Agent guide for PoppyTroppy

This file is for AI coding agents and human contributors working in `Fracital/PoppyTroppy`.
Read it before editing any file.

## Ground rules

- **Never commit or push unless the user explicitly asks for it in the current turn.** Approval from an earlier turn does not carry forward. Leave changes in the working tree and report what changed.
- Never rewrite git history, force-push, delete branches, or change git remotes without explicit authorization in the current turn.
- Push and fetch as `e9x` only (`git@github.com:Fracital/PoppyTroppy.git`). Never use `github2`, `haveajew`, or `epsteinjeff`.
- Commits and PR descriptions must never carry AI attribution trailers (`Co-Authored-By:` or "Generated with ..."). The user is the author.
- Keep diffs tight and reviewable. Do not reformat unrelated files or bump dependencies without a reason.
- Never commit `archive/`, `unpacked/`, `assets-repo/`, `Poptropica.js`, SQLite `.db*` files, or compiled binaries to `Fracital/PoppyTroppy`. Game assets belong exclusively in `Fracital/Poptropica`.
- Report exactly what you verified and how. If a check did not run, say so.

## Writing rules (no slop)

These apply to code comments, docs, commit messages, and PR text:

- **No em dashes or en dashes as punctuation, anywhere.** Use commas, periods, colons, or parentheses. Write ranges as `5 to 10` or `5-10`.
- Use plain ASCII quotes and apostrophes only. No curly quotes and no Unicode ellipsis character.
- Use plain verbs (`is`, `has`, `does`). Avoid filler phrases (`serves as`, `stands as`, `functions as`, `boasts`, `leverages`, `seamless`, `robust`, `crucial`, `pivotal`, `delve`, `tapestry`, `vibrant`, `cutting-edge`, `game-changer`, `not just X but Y`, `not only`, `in summary`, `in conclusion`, `worth noting`, `important to note`).
- No chat residue in repo files or commit messages (`Let's`, `Here's how`, `you're all set`).
- Be specific: name the exact file, host, port, flag, default, or command.
- Use absolute ISO dates (`2026-12-09`), never relative dates.
- Use sentence case headings in markdown docs.
- Comments explain why code exists (which failure mode or protocol quirk it handles), not what the next line does.

## Repository layout

```text
server/           C11 + SQLite3 HTTP API and SFS2X binary WebSocket server (fg:8788)
client-c/         C11 native client foundation (arena XML/scene parser + fixed-step loop)
client-c/headless Standalone C11 HTTP + SFS2X binary protocol verification client
loader/           esbuild web loader, PowerMouse-style UI shell, localized pages, and mods
docs/             Architecture, API protocol, SFS2X wire format, defects, security, design
scripts/          Asset fetcher (pulls game assets from Fracital/Poptropica)
.holywisp-ci.json  holywisp-ci pipeline config (https://ci.eli.gift/)
scripts/ci.sh      Parallel devbox CI build, test, WASM, and cross-compile runner
scripts/release.sh 5-platform native release builder and publisher (devbox)
```

## Build and verification commands

```sh
# Pull game assets from Fracital/Poptropica
./scripts/fetch-assets.sh

# Build C11 server (must compile with 0 warnings)
make -C server clean all

# Build C11 native client foundation + headless protocol client
make -C client-c clean all
make -C client-c/headless clean all

# Build esbuild loader
cd loader && npm ci && npm run build

# Run headless E2E check against local C server
./server/poppytroppy-server --listen 127.0.0.1:18789 --db /tmp/test.db --snapshots ./assets-repo/api_snapshots &
./client-c/headless/poppytroppy-headless --host 127.0.0.1 --port 18789

# Run CI and 5-platform release builds on devbox (https://ci.eli.gift/, .holywisp-ci.json)
./scripts/ci.sh build && ./scripts/ci.sh test
./scripts/ci.sh cross
./scripts/release.sh --publish
holywisp ci trigger poppytroppy --branch main
holywisp ci latest poppytroppy
```

All GitHub Actions workflows were removed on 2026-12-23. CI, WASM (`popc`), and 5-platform native release builds run on devbox via `holywisp-ci`, `./scripts/ci.sh`, and `./scripts/release.sh`.

## Security invariants

- `server/src/main.c` must never accept empty `pass_hash` on authenticated endpoints (`db_auth_user` and `login.php`).
- All SQLite queries must use bound parameters (`sqlite3_bind_*`).
- Static file serving (when `--static` is set) must resolve canonical paths with `realpath()` and reject anything outside `--static`.
- Enforce bounded request sizes (`MAX_REQ_BYTES`), bounded WebSocket frame sizes, and a concurrent connection ceiling.

## Deployment topology

- Backend (`poppytroppy-server`): runs on `fg` (CT 206 on `divide`, `172.16.5.206:8788`, 2 cores `23,28`) under `poppytroppy.service` with SQLite DB at `/var/lib/poppytroppy/poppytroppy.db`.
- Frontend + static assets: hosted on `edge` (CT 201, `172.16.5.10`) at `/srv/static/pages.eli.gift/pop/`, served over HTTPS at `https://pages.eli.gift/pop/` with `/pop/api/` and `/pop/BlueBox/websocket` proxied to `172.16.5.206:8788`.
- Infra config lives in `~/src/infra` (`ansible/inventory/host_vars/edge.yml` and `docs/divide-host.md`).
