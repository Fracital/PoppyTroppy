#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
if command -v ccache >/dev/null 2>&1; then
  CC_BIN="${CC_BIN:-ccache cc}"
else
  CC_BIN="${CC_BIN:-cc}"
fi

cmd="${1:-all}"

build_all() {
  local tmpdir
  tmpdir="$(mktemp -d "${TMPDIR:-/tmp}/pt-ci-build.XXXXXX")"
  trap 'rm -rf "$tmpdir"' RETURN

  local pids=()
  local names=()

  (
    make -C server -j"$JOBS" CC="$CC_BIN" all test_hw_poppytroppy
  ) >"$tmpdir/server.log" 2>&1 &
  pids+=("$!"); names+=("server")

  (
    make -C client-c -j"$JOBS" CC="$CC_BIN" HAVE_GTK3=0
  ) >"$tmpdir/client-c.log" 2>&1 &
  pids+=("$!"); names+=("client-c")

  (
    make -C client-c/headless -j"$JOBS" CC="$CC_BIN"
  ) >"$tmpdir/client-c-headless.log" 2>&1 &
  pids+=("$!"); names+=("client-c/headless")

  (
    cd loader
    if [ ! -d node_modules ] && [ -d /home/dev/src/poppytroppy/loader/node_modules ]; then
      ln -s /home/dev/src/poppytroppy/loader/node_modules node_modules
    fi
    node build.mjs
  ) >"$tmpdir/loader.log" 2>&1 &
  pids+=("$!"); names+=("loader")

  local emcc_bin=""
  if command -v emcc >/dev/null 2>&1; then
    emcc_bin="$(command -v emcc)"
  elif [ -x /home/dev/emsdk/upstream/emscripten/emcc ]; then
    emcc_bin="/home/dev/emsdk/upstream/emscripten/emcc"
  fi
  if [ -n "$emcc_bin" ]; then
    (
      EM_CACHE="${TMPDIR:-/tmp}/pt-emcache" make -C client-c/wasm EMCC="$emcc_bin"
    ) >"$tmpdir/wasm.log" 2>&1 &
    pids+=("$!"); names+=("wasm")
  fi

  local failed=0
  for i in "${!pids[@]}"; do
    local pid="${pids[$i]}"
    local name="${names[$i]}"
    if wait "$pid"; then
      echo "[build:${name}] ok"
    else
      echo "[build:${name}] FAILED"
      cat "$tmpdir/${name//\//-}.log"
      failed=1
      continue
    fi
    cat "$tmpdir/${name//\//-}.log"
  done

  return "$failed"
}

run_e2e() {
  local db="/tmp/pt-ci-$$.db"
  local log="/tmp/pt-ci-$$.log"
  local port=$((18800 + ($$ % 1000)))
  rm -f "$db" "$db-wal" "$db-shm" "$log"

  ./server/poppytroppy-server --listen "127.0.0.1:${port}" --db "$db" >"$log" 2>&1 &
  local spid=$!
  trap 'kill "$spid" 2>/dev/null || true; wait "$spid" 2>/dev/null || true; rm -f "$db" "$db-wal" "$db-shm" "$log"' RETURN

  local ready=0
  for _ in $(seq 1 100); do
    if ! kill -0 "$spid" 2>/dev/null; then
      echo "poppytroppy-server exited early:"
      cat "$log"
      return 1
    fi
    if bash -c "exec 3<>/dev/tcp/127.0.0.1/${port}" 2>/dev/null; then
      ready=1
      break
    fi
    sleep 0.01
  done

  if [ "$ready" -ne 1 ]; then
    echo "poppytroppy-server failed to listen on 127.0.0.1:${port}"
    cat "$log"
    return 1
  fi

  ./client-c/headless/poppytroppy-headless --host 127.0.0.1 --port "$port"
}

test_all() {
  if [ ! -x server/test_hw_poppytroppy ] || [ ! -x server/poppytroppy-server ]; then
    make -C server -j"$JOBS" CC="$CC_BIN" all test_hw_poppytroppy
  fi
  if [ ! -x client-c/headless/poppytroppy-headless ]; then
    make -C client-c/headless -j"$JOBS" CC="$CC_BIN"
  fi

  local tmpdir
  tmpdir="$(mktemp -d "${TMPDIR:-/tmp}/pt-ci-test.XXXXXX")"
  trap 'rm -rf "$tmpdir"' RETURN

  (
    cd server && ./test_hw_poppytroppy
  ) >"$tmpdir/unit.log" 2>&1 &
  local pid_unit=$!

  (
    run_e2e
  ) >"$tmpdir/e2e.log" 2>&1 &
  local pid_e2e=$!

  local failed=0
  if ! wait "$pid_unit"; then
    echo "[test:unit] FAILED"
    failed=1
  else
    echo "[test:unit] ok"
  fi
  cat "$tmpdir/unit.log"

  if ! wait "$pid_e2e"; then
    echo "[test:e2e] FAILED"
    failed=1
  else
    echo "[test:e2e] ok"
  fi
  cat "$tmpdir/e2e.log"

  return "$failed"
}

cross_all() {
  local tmpdir
  tmpdir="$(mktemp -d "${TMPDIR:-/tmp}/pt-ci-cross.XXXXXX")"
  trap 'rm -rf "$tmpdir"' RETURN
  ./scripts/release.sh --out "$tmpdir/release"
}

case "$cmd" in
  build)
    build_all
    ;;
  test)
    test_all
    ;;
  cross)
    cross_all
    ;;
  all)
    build_all
    test_all
    ;;
  *)
    echo "usage: $0 [build|test|cross|all]" >&2
    exit 2
    ;;
esac
