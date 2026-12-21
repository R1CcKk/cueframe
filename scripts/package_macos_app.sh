#!/usr/bin/env bash
# Packages a self-contained macOS Cueframe.app bundle and Cueframe-arm64.dmg installer.
# Copies cueframe_cli, UI assets, demo deck, and Homebrew dylibs inside Cueframe.app so
# other Mac users can double-click Cueframe.app without installing Homebrew or using Terminal.
set -euo pipefail
export COPYFILE_DISABLE=1

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build/release-m2"
DIST_DIR="${ROOT_DIR}/dist"

# Stage & sign inside /tmp so macOS iCloud/Desktop FileProvider never re-injects
# FinderInfo/provenance xattrs onto the bundle while codesign is running.
WORK_DIR="$(mktemp -d /tmp/cueframe-pkg.XXXXXX)"
trap 'rm -rf "${WORK_DIR}"' EXIT
APP_BUNDLE="${WORK_DIR}/Cueframe.app"

echo "==> Building Universal Apple Silicon Release (M1–M5+, macOS 13.0+)..."
cmake --preset release-m2 -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0
cmake --build --preset release-m2 --target cueframe_cli Cueframe -j 8

ditto --norsrc "${BUILD_DIR}/Cueframe.app" "${APP_BUNDLE}"

MACOS_DIR="${APP_BUNDLE}/Contents/MacOS"
FW_DIR="${APP_BUNDLE}/Contents/Frameworks"
RES_DIR="${APP_BUNDLE}/Contents/Resources"
mkdir -p "${FW_DIR}" "${RES_DIR}/ui" "${RES_DIR}/examples"

echo "==> Bundling cueframe_cli, UI assets, and example decks..."
cp "${BUILD_DIR}/cueframe_cli" "${MACOS_DIR}/cueframe_cli"
ditto --norsrc "${ROOT_DIR}/ui" "${RES_DIR}/ui"
cp "${ROOT_DIR}/examples/hpc_strong_scaling.deck.json" "${RES_DIR}/examples/"
ditto --norsrc "${ROOT_DIR}/examples/benchmarks" "${RES_DIR}/examples/benchmarks"
ditto --norsrc "${ROOT_DIR}/examples/slides" "${RES_DIR}/examples/slides"

if [[ -f "${ROOT_DIR}/models/ggml-base.bin" ]]; then
  echo "==> Bundling local Whisper Metal model (ggml-base.bin)..."
  mkdir -p "${RES_DIR}/models"
  cp "${ROOT_DIR}/models/ggml-base.bin" "${RES_DIR}/models/ggml-base.bin"
fi

echo "==> Relocating non-system dynamic libraries into Contents/Frameworks..."
ensure_rpath() {
  local bin="$1"
  local rp="$2"
  if ! otool -l "${bin}" | grep -q "${rp}"; then
    install_name_tool -add_rpath "${rp}" "${bin}" 2>/dev/null || true
  fi
}

bundle_dylibs_for() {
  local target_bin="$1"
  local deps=""
  local dep=""
  deps="$(otool -L "${target_bin}" | tail -n +2 | awk '{print $1}' | grep -E '^(/opt/homebrew|/usr/local)' || true)"
  for dep in ${deps}; do
    local base=""
    base="$(basename "${dep}")"
    if [[ ! -f "${FW_DIR}/${base}" ]]; then
      cp -L "${dep}" "${FW_DIR}/${base}"
      chmod u+w "${FW_DIR}/${base}"
      install_name_tool -id "@executable_path/../Frameworks/${base}" "${FW_DIR}/${base}" 2>/dev/null
      ensure_rpath "${FW_DIR}/${base}" "@executable_path/../Frameworks"
      bundle_dylibs_for "${FW_DIR}/${base}"
    fi
    install_name_tool -change "${dep}" "@executable_path/../Frameworks/${base}" "${target_bin}" 2>/dev/null
  done
}

chmod u+w "${MACOS_DIR}/cueframe_cli"
ensure_rpath "${MACOS_DIR}/cueframe_cli" "@executable_path/../Frameworks"
bundle_dylibs_for "${MACOS_DIR}/cueframe_cli"

# Also bundle ggml dynamic Metal/CPU plugin backends and relocate their deps (e.g. libomp)
if [[ -d "/opt/homebrew/opt/ggml/libexec" ]]; then
  for plug in /opt/homebrew/opt/ggml/libexec/libggml-*.so /opt/homebrew/opt/ggml/libexec/libggml-*.dylib; do
    if [[ -f "${plug}" ]]; then
      plug_dst="${FW_DIR}/$(basename "${plug}")"
      cp -L "${plug}" "${plug_dst}"
      chmod u+w "${plug_dst}"
      ensure_rpath "${plug_dst}" "@executable_path/../Frameworks"
      bundle_dylibs_for "${plug_dst}"
    fi
  done
fi

echo "==> Setting macOS 13.0+ minos compatibility & ad-hoc code signing (in /tmp)..."
find "${APP_BUNDLE}" -name '.DS_Store' -delete
xattr -cr "${APP_BUNDLE}"

# Lower Homebrew dylib/plugin minos to 13.0 so Macs on macOS 13..26 can load them too,
# then sign inside-out: Frameworks first, then helper CLI, then outer app bundle.
for lib in "${FW_DIR}"/*.dylib "${FW_DIR}"/*.so; do
  if [[ -f "${lib}" ]]; then
    chmod u+w "${lib}"
    vtool -set-build-version macos 13.0 27.0 -replace -output "${lib}" "${lib}" 2>/dev/null || true
    codesign --force --sign - "${lib}"
  fi
done
codesign --force --sign - "${MACOS_DIR}/cueframe_cli"
codesign --force --sign - "${APP_BUNDLE}"
codesign --verify --deep --strict "${APP_BUNDLE}"

echo "==> Creating Cueframe-arm64.dmg..."
DMG_STAGE="${WORK_DIR}/dmg_stage"
mkdir -p "${DMG_STAGE}"
ditto --norsrc "${APP_BUNDLE}" "${DMG_STAGE}/Cueframe.app"
ln -s /Applications "${DMG_STAGE}/Applications"
hdiutil create -volname "Cueframe" -srcfolder "${DMG_STAGE}" -ov -format UDZO "${WORK_DIR}/Cueframe-arm64.dmg"

rm -rf "${DIST_DIR}"
mkdir -p "${DIST_DIR}"
ditto --norsrc "${APP_BUNDLE}" "${DIST_DIR}/Cueframe.app"
cp "${WORK_DIR}/Cueframe-arm64.dmg" "${DIST_DIR}/Cueframe-arm64.dmg"

echo ""
echo "DONE:"
echo "  App Bundle : ${DIST_DIR}/Cueframe.app"
echo "  DMG Image  : ${DIST_DIR}/Cueframe-arm64.dmg"
