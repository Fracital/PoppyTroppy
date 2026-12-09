# Security and performance audit

Audit date: 2026-12-09.
Scope: `server/src/main.c`, `server/src/sfs2x.c`, and `server/Makefile`.

## Exploits fixed

### 1. Empty password hash authentication bypass (critical)

- **Root cause**: `db_auth_user()` in `server/src/main.c` matched users with `WHERE login=?1 AND (pass_hash=?2 OR ?2='')` (and the same for `id=?1`), allowing any caller who omitted `pass_hash` or sent `pass_hash=` to authenticate as any account. `login.php` checked `stored_hash[0] && strcmp(stored_hash, pass_hash) != 0`, which allowed any password if an account had an empty `pass_hash`. Unauthenticated requests to auth-gated endpoints also returned `answer=ok` instead of an error.
- **Fix**:
  - `db_auth_user()` rejects empty or oversized (> 128 bytes) `pass_hash` immediately, validates `login` or `dbid`, fetches the stored hash, requires a non-empty stored hash, and compares with `consttime_eq()`.
  - `reguser.php` requires a valid `login` and a non-empty `pass_hash` (max 128 bytes).
  - `login.php` requires a non-empty `pass_hash`, a non-empty `stored_hash`, and a constant-time match via `consttime_eq()`.
  - All auth-gated endpoints (`status.php`, `get_credits.php`, `save_event.php`, `delete_user_events.php`, `add_item.php`, `redeem_credits.php`, `remove_item.php`, `list_items.php`, `change_look.php`, `updateuser.php`, `change_password.php`, `visit_scene.php`, `started_islands.php`, `finished_islands.php`, `reset_island.php`, `set_user_field.php`, `interface/PopUserField/getFields`, `interface/PopScene/getLastVisitedScenes`, `lookCloset/save_user_look.php`, `lookCloset/delete_user_look.php`, `lookCloset/get_look_closet.php`, `interface/Decorations/save`, `interface/Decorations/get`, `games/interface/submit_game.php`, `friends/add_friend.php`, `friends/remove_friend.php`) reject `uid <= 0` with HTTP `401 Unauthorized` and `answer=wrongpass`.
  - `change_password.php` requires a non-empty `pass_hash_new` (max 128 bytes).

### 2. Credit and item exploits (high)

- **Root cause**:
  - `add_item.php`, `redeem_credits.php`, and `remove_item.php` accepted arbitrary `item_id` strings with no length or character checks.
  - `redeem_credits.php` shared the `add_item.php` handler, never validated or deducted credits, and had no guard against negative costs or integer overflow.
  - `games/interface/submit_game.php` parsed `score` with `atoi()` (allowing negative values and overflow) and unconditionally executed `UPDATE users SET credits = credits + 25`, allowing infinite credit farming and 32-bit integer overflow.
  - `reguser.php` and friend endpoints accepted arbitrary `login` strings.
  - `reset_island.php` interpolated `island` directly into a SQL `LIKE` pattern (`%s_%%`), allowing `%` or `_` wildcard injection to delete unrelated events.
- **Fix**:
  - `is_valid_item_id()` restricts `item_id` to `[A-Za-z0-9_]`, 1 to 64 characters. Invalid values return HTTP `400 Bad Request` (`answer=error&message=Invalid+item_id`).
  - `is_valid_login()` restricts `login` and `friend_login` to `[A-Za-z0-9_.-]`, 1 to 64 characters.
  - `is_valid_ident()` restricts `gamename` and `island` (in `reset_island.php`) to `[A-Za-z0-9_-]`, 1 to 64 characters.
  - `games/interface/submit_game.php` parses `score` with `parse_i64_strict()`, rejects values outside `0..1000000` (`MAX_GAME_SCORE`) with HTTP `400`, enforces a 30-second per-user credit cooldown (`GAME_REWARD_COOLDOWN_SEC`) using `highscores(user_id, created_at DESC)`, and caps total user credits at `1000000` (`MAX_USER_CREDITS`).
  - `redeem_credits.php` is separated from `add_item.php`. It parses optional `cost`/`price`/`credits` with `parse_i64_strict()`, rejects negative values or values above `MAX_USER_CREDITS` with HTTP `400`, rejects insufficient balances with `answer=nocredits`, and deducts atomically with `UPDATE users SET credits = credits - ?1 WHERE id=?2 AND credits >= ?1`.
  - Field lengths are bounded on `reguser.php`, `change_look.php`, `updateuser.php`, `save_event.php`, `set_user_field.php`, `lookCloset/save_user_look.php`, and `interface/Decorations/save`.

### 3. Connection, memory, and parser DoS hardening (high)

- **Unbounded thread spawning**: `main()` spawned a detached pthread for every accepted socket with no cap. Added `atomic_int g_active_conns` capped at `MAX_CONCURRENT_CONNS` (256); excess connections receive `HTTP/1.1 503 Service Unavailable` and close immediately.
- **Content-Length overflow and smuggling**: `client_thread()` previously parsed `Content-Length` with `(size_t)atoll()`, turning negative values into huge unsigned lengths and ignoring duplicate headers or payloads exceeding `MAX_REQ_BYTES` (256 KB). Replaced with strict `parse_i64_strict()` parsing across all headers: negative, non-numeric, or conflicting `Content-Length` headers return `400 Bad Request`; values where `content_length > MAX_REQ_BYTES` or `header_end + content_length > MAX_REQ_BYTES` return `413 Payload Too Large`.
- **Header injection**: `Origin:` values containing `\r` or `\n` are rejected.
- **Heap overflow on OOM**: `buf_reserve()` previously returned `void` and let callers `memcpy` on `realloc()` failure. Changed `buf_reserve()` to return `bool` with integer overflow checks; `buf_append_n()` and `buf_appendf()` skip writes on allocation failure.
- **WebSocket payload and decoder limits (`server/src/sfs2x.c`)**:
  - Reduced `SFS_MAX_FRAME_LEN` from 512 KB to 64 KB (`64 * 1024`) and advertised `ms=65536` in `handle_handshake()`.
  - Made fragmentation length check overflow-safe (`plen > max_len || plen > max_len - acc_len`) and enforced RFC 6455 control frame rules (`fin == true` and `plen <= 125` for opcodes `>= 0x8`).
  - Added a per-packet node budget (`SFS_MAX_DECODE_NODES = 4096`) in `sfs_decode_val_depth()` alongside the depth limit (32) to prevent small crafted packets from amplifying allocations.
  - Set `SO_RCVTIMEO` to 300 seconds and `SO_SNDTIMEO` to 5 seconds on upgraded WebSocket sockets so idle peers expire and a slow reader cannot stall room broadcasts.

### 4. Static file symlink and path traversal (high)

- **Root cause**: Static file serving in `client_thread()` only checked `strstr(path, "..") == NULL`, which did not block symlinks inside `--static` pointing outside the web root.
- **Fix**:
  - `main()` canonicalizes `--static` once at startup via `realpath()` into `g_static_real` (with `-D_XOPEN_SOURCE=700` in `server/Makefile`).
  - Each static GET request resolves the candidate path with `realpath()` and verifies that the resolved path starts with `g_static_real` followed by `/` or `\0`. Any resolved path outside `g_static_real` returns `403 Forbidden`.

## Performance optimizations

### 1. SQLite tuning and indexes

Added PRAGMAs in `db_init()`:
- `PRAGMA journal_mode=WAL;`
- `PRAGMA synchronous=NORMAL;`
- `PRAGMA temp_store=MEMORY;`
- `PRAGMA cache_size=-4000;` (4 MB page cache)
- `PRAGMA mmap_size=33554432;` (32 MB memory-mapped I/O)

Added indexes in `db_init()`:
- `idx_highscores_game_score ON highscores(gamename, score DESC)` for `get_highscores.php` top-20 queries without full table sorts.
- `idx_highscores_user_time ON highscores(user_id, created_at DESC)` for O(log N) cooldown checks in `submit_game.php`.
- `idx_closet_looks_user ON closet_looks(user_id)` for `get_look_closet.php` lookups.

### 2. In-memory catalog snapshot cache

`snap_cache_init()` loads `get_avatar_parts.php` (2,448 bytes), `list_redeemable_items.php` (154,149 bytes), and `npcs.php` (203 bytes) from `--snapshots` once at startup into immutable heap buffers (falling back to minimal valid payloads if a file is absent). `handle_api()` writes directly from those buffers with zero disk I/O and zero per-request file allocations. `snap_cache_free()` releases them on shutdown.

## Verification

- Build command: `make -C /home/dev/src/poppytroppy/server clean all`
  - Compiler flags: `-std=c11 -O2 -Wall -Wextra -Wpedantic -D_XOPEN_SOURCE=700 -pthread`
  - Result: 0 errors, 0 warnings.
- Headless client: `/home/dev/src/poppytroppy/client-c/headless/poppytroppy-headless --host 127.0.0.1 --port 18788`
  - Result: Phase 1 (HTTP/1.1 API lifecycle) and Phase 2 (SFS2X binary protocol over `/BlueBox/websocket`) passed all checks.
- Auth bypass regression test: empty `pass_hash` on `login.php` returned `answer=wrongpass&message=Incorrect+password.`, and empty or omitted `pass_hash` on `status.php`, `get_credits.php`, `add_item.php`, `redeem_credits.php`, `save_event.php`, `visit_scene.php`, `change_look.php`, `games/interface/submit_game.php`, and `interface/PopUserField/getFields` returned HTTP `401` with `answer=wrongpass`.
- Exploit regression tests: invalid `item_id`, invalid `login`, negative/oversized `score`, back-to-back `submit_game.php` cooldown (`credits=0`), negative `redeem_credits.php` cost, over-budget `redeem_credits.php`, oversized/negative `Content-Length` (`413`/`400`), and symlink escape under `--static` (`403`) all behaved as expected.

## Remaining bottlenecks and known limitations

1. **Global SQLite mutex (`g_db_mu`)**: All database endpoints serialize through one `sqlite3 *g_db` handle protected by a single mutex. Under high concurrent write load, threads queue on `g_db_mu`. Moving to a small pool of read-only WAL connections (plus prepared statement caching per connection) would remove read contention and per-request `sqlite3_prepare_v2()` overhead.
2. **Thread-per-connection HTTP and WebSocket model**: Each connection allocates a pthread stack and a 256 KB request buffer (`malloc(MAX_REQ_BYTES + 1)`). With `MAX_CONCURRENT_CONNS=256`, worst-case transient HTTP buffer memory is 64 MB plus thread stacks. Switching HTTP/WebSocket I/O to an `epoll` event loop with lazy request buffer growth (starting at 4 KB) would cut memory use and support thousands of concurrent WebSocket peers.
3. **No HTTP keep-alive**: Every HTTP response sends `Connection: close`, so clients pay a full TCP handshake per API call.
4. **SFS2X authentication and room broadcasts**: `handle_login()` in `server/src/sfs2x.c` does not verify `pw` against SQLite `users.pass_hash`, and `broadcast_packet()` iterates peers synchronously under each peer's `send_mu` (bounded by the 5-second `SO_SNDTIMEO`, which prevents infinite stalls but can still delay a broadcast if a peer stalls).
5. **Legacy MD5 password hashes**: Poptropica's client sends unsalted MD5 (`pass_hash`). For stronger storage security, the server should store `HMAC` or `scrypt`/`argon2` of the client-supplied `pass_hash` with a per-user salt, and deploy behind TLS.
6. **Server-side item price catalog**: `redeem_credits.php` validates and deducts a caller-supplied cost rather than looking up authoritative item prices from the parsed `list_redeemable_items.php` catalog. Parsing the catalog at startup into a price table would prevent clients from redeeming paid items with `cost=0`.
