#!/bin/sh
set -eu

MANIFEST_URL="${POPPYTROPPY_MANIFEST_URL:-https://github.com/Fracital/PoppyTroppy/releases/download/latest/latest.json}"
INSTALL_DIR="${POPPYTROPPY_INSTALL_DIR:-$HOME/.local/bin}"

fail() {
    printf 'poppytroppy-install: %s\n' "$1" >&2
    exit 1
}

fetch_to_stdout() {
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL "$1"
    elif command -v wget >/dev/null 2>&1; then
        wget -qO- "$1"
    else
        fail "curl or wget is required"
    fi
}

fetch_to_file() {
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL -o "$2" "$1"
    elif command -v wget >/dev/null 2>&1; then
        wget -qO "$2" "$1"
    else
        fail "curl or wget is required"
    fi
}

compute_sha256() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}' | tr 'A-Z' 'a-z'
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{print $1}' | tr 'A-Z' 'a-z'
    else
        fail "sha256sum or shasum is required to verify the download"
    fi
}

parse_manifest() {
    manifest_file="$1"
    target_key="$2"

    if command -v python3 >/dev/null 2>&1; then
        python3 - "$manifest_file" "$target_key" <<'PY'
import json, sys
with open(sys.argv[1], "r", encoding="utf-8") as fh:
    data = json.load(fh)
target = data.get("targets", {}).get(sys.argv[2])
if not target:
    sys.exit(2)
print(data.get("version", ""))
print(target.get("url", ""))
print(target.get("sha256", ""))
PY
        return
    fi

    # Pure POSIX awk fallback when python3 is not installed.
    awk -v target="$target_key" '
        /"version"[[:space:]]*:/ && version == "" {
            line = $0
            sub(/^.*"version"[[:space:]]*:[[:space:]]*"/, "", line)
            sub(/".*$/, "", line)
            version = line
        }
        $0 ~ "\"" target "\"[[:space:]]*:[[:space:]]*\\{" {
            in_target = 1
            next
        }
        in_target && /\}/ {
            in_target = 0
        }
        in_target && /"url"[[:space:]]*:/ {
            line = $0
            sub(/^.*"url"[[:space:]]*:[[:space:]]*"/, "", line)
            sub(/".*$/, "", line)
            url = line
        }
        in_target && /"sha256"[[:space:]]*:/ {
            line = $0
            sub(/^.*"sha256"[[:space:]]*:[[:space:]]*"/, "", line)
            sub(/".*$/, "", line)
            sha256 = line
        }
        END {
            if (url == "" || sha256 == "") {
                exit 2
            }
            printf "%s\n%s\n%s\n", version, url, sha256
        }
    ' "$manifest_file"
}

OS_RAW="$(uname -s)"
case "$OS_RAW" in
    Linux)  OS="linux" ;;
    Darwin) OS="macos" ;;
    *)      fail "unsupported operating system: $OS_RAW" ;;
esac

ARCH_RAW="$(uname -m)"
case "$ARCH_RAW" in
    x86_64|amd64)  ARCH="x64" ;;
    aarch64|arm64) ARCH="arm64" ;;
    *)             fail "unsupported architecture: $ARCH_RAW" ;;
esac

TARGET="${OS}-${ARCH}"

TMPDIR="$(mktemp -d 2>/dev/null || mktemp -d -t poppytroppy)"
trap 'rm -rf "$TMPDIR"' EXIT INT TERM

MANIFEST_FILE="$TMPDIR/latest.json"
printf 'Fetching manifest for %s...\n' "$TARGET"
fetch_to_stdout "$MANIFEST_URL" > "$MANIFEST_FILE"

PARSED_FILE="$TMPDIR/parsed.txt"
if ! parse_manifest "$MANIFEST_FILE" "$TARGET" > "$PARSED_FILE"; then
    fail "target '$TARGET' not found in $MANIFEST_URL"
fi

VERSION="$(sed -n '1p' "$PARSED_FILE")"
DOWNLOAD_URL="$(sed -n '2p' "$PARSED_FILE")"
EXPECTED_SHA256="$(sed -n '3p' "$PARSED_FILE" | tr 'A-Z' 'a-z')"

[ -n "$DOWNLOAD_URL" ] || fail "missing download URL for $TARGET"
[ -n "$EXPECTED_SHA256" ] || fail "missing sha256 checksum for $TARGET"

ARCHIVE="$TMPDIR/poppytroppy-${TARGET}.tar.gz"
printf 'Downloading poppytroppy %s (%s)...\n' "${VERSION:-latest}" "$TARGET"
fetch_to_file "$DOWNLOAD_URL" "$ARCHIVE"

ACTUAL_SHA256="$(compute_sha256 "$ARCHIVE")"
if [ "$ACTUAL_SHA256" != "$EXPECTED_SHA256" ]; then
    fail "checksum mismatch for $ARCHIVE (expected $EXPECTED_SHA256, got $ACTUAL_SHA256)"
fi

tar -xzf "$ARCHIVE" -C "$TMPDIR"
[ -f "$TMPDIR/poppytroppy" ] || fail "archive did not contain expected poppytroppy binary"

mkdir -p "$INSTALL_DIR"
cp "$TMPDIR/poppytroppy" "$INSTALL_DIR/poppytroppy.tmp"
chmod 0755 "$INSTALL_DIR/poppytroppy.tmp"
mv -f "$INSTALL_DIR/poppytroppy.tmp" "$INSTALL_DIR/poppytroppy"

printf 'Installed poppytroppy to %s/poppytroppy\n' "$INSTALL_DIR"

COMP_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/bash-completion/completions"
if mkdir -p "$COMP_DIR" 2>/dev/null && "$INSTALL_DIR/poppytroppy" completion bash > "$COMP_DIR/poppytroppy.tmp" 2>/dev/null; then
    mv -f "$COMP_DIR/poppytroppy.tmp" "$COMP_DIR/poppytroppy"
    printf 'Installed bash completion to %s/poppytroppy\n' "$COMP_DIR"
else
    rm -f "$COMP_DIR/poppytroppy.tmp" 2>/dev/null || true
fi

case ":$PATH:" in
    *":$INSTALL_DIR:"*) ;;
    *)
        printf 'Add it to your PATH:\n  export PATH="%s:$PATH"\n' "$INSTALL_DIR"
        ;;
esac

"$INSTALL_DIR/poppytroppy" --version
