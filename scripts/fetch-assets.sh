#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

TARGET_DIR="${1:-${REPO_ROOT}/assets-repo}"
ASSETS_REPO="${POPPYTROPPY_ASSETS_REPO:-https://github.com/Fracital/Poptropica.git}"
ASSETS_BRANCH="${POPPYTROPPY_ASSETS_BRANCH:-}"

if [ -d "${TARGET_DIR}/.git" ]; then
  echo "[fetch-assets] Updating existing checkout in ${TARGET_DIR}"
  if [ -n "${ASSETS_BRANCH}" ]; then
    git -C "${TARGET_DIR}" fetch --depth 1 origin "${ASSETS_BRANCH}"
  else
    git -C "${TARGET_DIR}" fetch --depth 1 origin
  fi
  git -C "${TARGET_DIR}" reset --hard FETCH_HEAD
else
  echo "[fetch-assets] Shallow-cloning ${ASSETS_REPO} into ${TARGET_DIR}"
  mkdir -p "$(dirname "${TARGET_DIR}")"
  if [ -n "${ASSETS_BRANCH}" ]; then
    git clone --depth 1 --branch "${ASSETS_BRANCH}" "${ASSETS_REPO}" "${TARGET_DIR}"
  else
    git clone --depth 1 "${ASSETS_REPO}" "${TARGET_DIR}"
  fi
fi

REV="$(git -C "${TARGET_DIR}" rev-parse --short HEAD)"
echo "[fetch-assets] Ready at ${TARGET_DIR} (commit ${REV})"
