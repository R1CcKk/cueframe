#!/usr/bin/env bash
# Packages a self-contained macOS Cueframe.app bundle and Cueframe-arm64.dmg installer.
# Copies cueframe_cli, UI assets, demo deck, and Homebrew dylibs inside Cueframe.app so
# other Mac users can double-click Cueframe.app without installing Homebrew or using Terminal.
set -euo pipefail
export COPYFILE_DISABLE=1

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build/standalone-arm64"
DIST_DIR="${ROOT_DIR}/dist"

# Stage & sign inside /tmp so macOS iCloud/Desktop FileProvider never re-injects
# FinderInfo/provenance xattrs onto the bundle while codesign is running.
WORK_DIR="$(mktemp -d /tmp/cueframe-pkg.XXXXXX)"
trap 'rm -rf "${WORK_DIR}"' EXIT
APP_BUNDLE="${WORK_DIR}/Cueframe.app"

echo "==> Building 100% Static Universal Apple Silicon Release (M1–M5+, macOS 13.0+, zero Homebrew deps)..."
cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 \
  -DCUEFRAME_STANDALONE_STATIC=ON \
  -DCUEFRAME_BUILD_TESTS=OFF \
  -DCUEFRAME_WERROR=ON
cmake --build "${BUILD_DIR}" --target cueframe_cli Cueframe -j 8

ditto --norsrc "${BUILD_DIR}/Cueframe.app" "${APP_BUNDLE}"
# Remove intermediate .app in build/ so macOS Spotlight/LaunchServices never indexes duplicates
rm -rf "${BUILD_DIR}/Cueframe.app"

MACOS_DIR="${APP_BUNDLE}/Contents/MacOS"
RES_DIR="${APP_BUNDLE}/Contents/Resources"
mkdir -p "${RES_DIR}/ui" "${RES_DIR}/examples"

echo "==> Bundling cueframe_cli, app icon, UI assets, and example decks..."
cp "${BUILD_DIR}/cueframe_cli" "${MACOS_DIR}/cueframe_cli"
cp "${ROOT_DIR}/app/macos/Cueframe.icns" "${RES_DIR}/Cueframe.icns"
ditto --norsrc "${ROOT_DIR}/ui" "${RES_DIR}/ui"
cp "${ROOT_DIR}/examples/hpc_strong_scaling.deck.json" "${RES_DIR}/examples/"
ditto --norsrc "${ROOT_DIR}/examples/benchmarks" "${RES_DIR}/examples/benchmarks"
ditto --norsrc "${ROOT_DIR}/examples/slides" "${RES_DIR}/examples/slides"

if [[ -f "${ROOT_DIR}/models/ggml-base.bin" ]]; then
  echo "==> Bundling local Whisper Metal model (ggml-base.bin)..."
  mkdir -p "${RES_DIR}/models"
  cp "${ROOT_DIR}/models/ggml-base.bin" "${RES_DIR}/models/ggml-base.bin"
fi

echo "==> Verifying ZERO external / Homebrew dynamic dependencies..."
for bin in "${MACOS_DIR}/Cueframe" "${MACOS_DIR}/cueframe_cli"; do
  leaked="$(otool -L "${bin}" | tail -n +2 | awk '{print $1}' | grep -E '^(/opt/homebrew|/usr/local)' || true)"
  if [[ -n "${leaked}" ]]; then
    echo "ERROR: Non-system dependency leaked into $(basename "${bin}"):"
    echo "${leaked}"
    exit 1
  fi
  echo "  [OK] $(basename "${bin}") links strictly against Apple System Frameworks & /usr/lib"
done

echo "==> Cleaning extended attributes and ad-hoc code signing Cueframe.app (in /tmp)..."
find "${APP_BUNDLE}" -name '.DS_Store' -delete
xattr -cr "${APP_BUNDLE}"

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
echo "DONE (Universal M1–M5+ | macOS 13.0+ | Zero External Dependencies):"
echo "  App Bundle : ${DIST_DIR}/Cueframe.app"
echo "  DMG Image  : ${DIST_DIR}/Cueframe-arm64.dmg"
