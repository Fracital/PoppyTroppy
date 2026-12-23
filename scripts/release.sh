#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

OUT="${ROOT}/dist-release"
VER=""
TAG=""
PUBLISH=0
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
ZIG="${ZIG:-$(command -v zig || echo /home/dev/.local/bin/zig)}"
MINGW="${MINGW:-$(command -v x86_64-w64-mingw32-gcc || echo /usr/bin/x86_64-w64-mingw32-gcc)}"
REPO="${GITHUB_REPOSITORY:-Fracital/PoppyTroppy}"

while [ $# -gt 0 ]; do
  case "$1" in
    --out) OUT="$2"; shift 2 ;;
    --version) VER="$2"; shift 2 ;;
    --tag) TAG="$2"; shift 2 ;;
    --publish) PUBLISH=1; shift ;;
    -h|--help)
      echo "usage: $0 [--out DIR] [--version VER] [--tag TAG] [--publish]"
      exit 0
      ;;
    *)
      echo "unknown option: $1" >&2
      exit 2
      ;;
  esac
done

COMMIT="$(git rev-parse HEAD)"
SHORT="$(git rev-parse --short=7 HEAD)"
if [ -z "$VER" ]; then
  if [ -n "$TAG" ]; then
    VER="${TAG#v}"
  else
    VER="0.1.0+${SHORT}"
  fi
fi

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/pt-rel.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

export ZIG_GLOBAL_CACHE_DIR="${ZIG_GLOBAL_CACHE_DIR:-/tmp/pt-zig-cache}"
export ZIG_LOCAL_CACHE_DIR="${ZIG_LOCAL_CACHE_DIR:-/tmp/pt-zig-local}"
mkdir -p "$ZIG_GLOBAL_CACHE_DIR" "$ZIG_LOCAL_CACHE_DIR"

echo "Building PoppyTroppy ${VER} (${SHORT}) across 5 targets in parallel..."

build_one() {
  local target="$1"
  local dir="$WORK/$target/client-c"
  mkdir -p "$WORK/$target"
  cp -a "$ROOT/client-c" "$dir"
  rm -f "$dir"/src/*.o "$dir/poppytroppy" "$dir/poppytroppy-client" "$dir/poppytroppy.exe" "$dir/poppytroppy-client.exe"

  case "$target" in
    linux-x64)
      make -C "$dir" -j"$JOBS" POP_VERSION="$VER" POP_PLATFORM="linux-x64" all
      "$dir/poppytroppy" --version
      tar -czf "$OUT/poppytroppy-linux-x64.tar.gz" -C "$dir" poppytroppy
      ;;
    linux-arm64)
      make -C "$dir" -j"$JOBS" HAVE_GTK3=0 CC="$ZIG cc -target aarch64-linux-gnu" POP_VERSION="$VER" POP_PLATFORM="linux-arm64" all
      tar -czf "$OUT/poppytroppy-linux-arm64.tar.gz" -C "$dir" poppytroppy
      ;;
    macos-arm64)
      make -C "$dir" -j"$JOBS" HAVE_GTK3=0 CC="$ZIG cc -target aarch64-macos" POP_VERSION="$VER" POP_PLATFORM="macos-arm64" all
      tar -czf "$OUT/poppytroppy-macos-arm64.tar.gz" -C "$dir" poppytroppy
      ;;
    macos-x64)
      make -C "$dir" -j"$JOBS" HAVE_GTK3=0 CC="$ZIG cc -target x86_64-macos" POP_VERSION="$VER" POP_PLATFORM="macos-x64" all
      tar -czf "$OUT/poppytroppy-macos-x64.tar.gz" -C "$dir" poppytroppy
      ;;
    windows-x64)
      make -C "$dir" -j"$JOBS" HAVE_GTK3=0 CC="$MINGW -static" POP_VERSION="$VER" POP_PLATFORM="windows-x64" EXE=.exe all
      (cd "$dir" && zip -q "$OUT/poppytroppy-windows-x64.zip" poppytroppy.exe)
      ;;
  esac
}

TARGETS=(linux-x64 linux-arm64 macos-arm64 macos-x64 windows-x64)
PIDS=()
for t in "${TARGETS[@]}"; do
  (build_one "$t") >"$WORK/${t}.log" 2>&1 &
  PIDS+=("$!")
done

FAILED=0
for i in "${!TARGETS[@]}"; do
  t="${TARGETS[$i]}"
  if wait "${PIDS[$i]}"; then
    echo "[release:${t}] ok"
  else
    echo "[release:${t}] FAILED"
    cat "$WORK/${t}.log"
    FAILED=1
  fi
done

if [ "$FAILED" -ne 0 ]; then
  exit 1
fi

(
  cd "$OUT"
  sha256sum \
    poppytroppy-linux-x64.tar.gz \
    poppytroppy-linux-arm64.tar.gz \
    poppytroppy-macos-arm64.tar.gz \
    poppytroppy-macos-x64.tar.gz \
    poppytroppy-windows-x64.zip \
    > SHA256SUMS.txt
)

python3 - "$VER" "$COMMIT" "$REPO" "$OUT" <<'PY'
import datetime
import hashlib
import json
import pathlib
import sys

version, commit, repo, out_dir = sys.argv[1], sys.argv[2], sys.argv[3], pathlib.Path(sys.argv[4])
files = {
    "linux-x64": "poppytroppy-linux-x64.tar.gz",
    "linux-arm64": "poppytroppy-linux-arm64.tar.gz",
    "macos-arm64": "poppytroppy-macos-arm64.tar.gz",
    "macos-x64": "poppytroppy-macos-x64.tar.gz",
    "windows-x64": "poppytroppy-windows-x64.zip",
}

targets = {}
for key, filename in files.items():
    data = (out_dir / filename).read_bytes()
    targets[key] = {
        "url": f"https://github.com/{repo}/releases/download/latest/{filename}",
        "sha256": hashlib.sha256(data).hexdigest(),
    }

manifest = {
    "version": version,
    "commit": commit,
    "published_at": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    "targets": targets,
}
(out_dir / "latest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
PY

cat "$OUT/SHA256SUMS.txt"

if [ "$PUBLISH" -eq 1 ]; then
  NOTES="Devbox native CLI build for PoppyTroppy (${VER}, commit ${COMMIT})."
  if ! gh release view latest -R "$REPO" >/dev/null 2>&1; then
    gh release create latest -R "$REPO" --title "PoppyTroppy Latest" --notes "$NOTES" --target "$COMMIT"
  else
    gh release edit latest -R "$REPO" --title "PoppyTroppy Latest" --notes "$NOTES" --target "$COMMIT"
  fi
  gh release upload latest -R "$REPO" "$OUT"/* --clobber

  if [ -n "$TAG" ]; then
    TNOTES="PoppyTroppy native CLI release ${TAG} (commit ${COMMIT})."
    if ! gh release view "$TAG" -R "$REPO" >/dev/null 2>&1; then
      gh release create "$TAG" -R "$REPO" --title "PoppyTroppy ${TAG}" --notes "$TNOTES" --target "$COMMIT"
    else
      gh release edit "$TAG" -R "$REPO" --title "PoppyTroppy ${TAG}" --notes "$TNOTES" --target "$COMMIT"
    fi
    gh release upload "$TAG" -R "$REPO" "$OUT"/* --clobber
  fi
  echo "Published release assets to github.com/${REPO} (latest${TAG:+, $TAG})."
fi
