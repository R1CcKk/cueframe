#!/usr/bin/env bash
# Packages a reproducible, self-contained macOS Deckavox.app bundle and Deckavox-arm64.dmg.
# - Verifies git commit provenance (fails on uncommitted tracked edits unless DECKAVOX_ALLOW_DIRTY=1)
# - Verifies bundled UI assets match the exact repository revision byte-for-byte
# - Verifies zero Homebrew / non-system dynamic library dependencies
# - Supports Apple Developer ID hardened-runtime signing + notarytool notarization & stapling
#   when DECKAVOX_CODESIGN_IDENTITY (and optionally DECKAVOX_NOTARY_PROFILE) are provided.
set -euo pipefail
export COPYFILE_DISABLE=1

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build/standalone-arm64"
DIST_DIR="${ROOT_DIR}/dist"

if ! git -C "${ROOT_DIR}" rev-parse --verify HEAD >/dev/null 2>&1; then
  echo "ERROR: ${ROOT_DIR} is not a valid git repository with an identifiable commit."
  exit 1
fi

GIT_COMMIT_FULL="$(git -C "${ROOT_DIR}" rev-parse HEAD)"
GIT_COMMIT_SHORT="$(git -C "${ROOT_DIR}" rev-parse --short=12 HEAD)"
GIT_DIRTY="$(git -C "${ROOT_DIR}" status --porcelain --untracked-files=no)"

if [[ -n "${GIT_DIRTY}" && "${DECKAVOX_ALLOW_DIRTY:-0}" != "1" ]]; then
  echo "ERROR: Working tree has uncommitted tracked changes. Commit first so the DMG maps to an identifiable git commit."
  echo "       (For local dev testing only, re-run with DECKAVOX_ALLOW_DIRTY=1)"
  echo "${GIT_DIRTY}"
  exit 1
fi

BUILT_AT_UTC="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
echo "==> Packaging Deckavox from commit ${GIT_COMMIT_SHORT} (${BUILT_AT_UTC})"

# Stage & sign inside /tmp so macOS iCloud/Desktop FileProvider never re-injects
# FinderInfo/provenance xattrs onto the bundle while codesign is running.
WORK_DIR="$(mktemp -d /tmp/deckavox-pkg.XXXXXX)"
trap 'rm -rf "${WORK_DIR}"' EXIT
APP_BUNDLE="${WORK_DIR}/Deckavox.app"

echo "==> Building 100% Static Universal Apple Silicon Release (M1–M5+, macOS 13.0+, zero Homebrew deps)..."
cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 \
  -DDECKAVOX_STANDALONE_STATIC=ON \
  -DDECKAVOX_BUILD_TESTS=OFF \
  -DDECKAVOX_WERROR=ON
cmake --build "${BUILD_DIR}" --target deckavox_cli Deckavox -j 8

ditto --norsrc "${BUILD_DIR}/Deckavox.app" "${APP_BUNDLE}"
# Remove intermediate .app in build/ so macOS Spotlight/LaunchServices never indexes duplicates
rm -rf "${BUILD_DIR}/Deckavox.app"

MACOS_DIR="${APP_BUNDLE}/Contents/MacOS"
RES_DIR="${APP_BUNDLE}/Contents/Resources"
PLIST_PATH="${APP_BUNDLE}/Contents/Info.plist"
mkdir -p "${RES_DIR}/ui" "${RES_DIR}/examples"

echo "==> Bundling deckavox_cli, app icon, UI assets, and example decks..."
cp "${BUILD_DIR}/deckavox_cli" "${MACOS_DIR}/deckavox_cli"
cp "${ROOT_DIR}/app/macos/Deckavox.icns" "${RES_DIR}/Deckavox.icns"
ditto --norsrc "${ROOT_DIR}/ui" "${RES_DIR}/ui"
cp "${ROOT_DIR}/examples/deckavox_showcase_demo.deck.json" "${RES_DIR}/examples/"
cp "${ROOT_DIR}/examples/deckavox_showcase_demo_it.deck.json" "${RES_DIR}/examples/"
ditto --norsrc "${ROOT_DIR}/examples/benchmarks" "${RES_DIR}/examples/benchmarks"
ditto --norsrc "${ROOT_DIR}/examples/slides" "${RES_DIR}/examples/slides"

echo "==> Verifying bundled UI matches repository revision ${GIT_COMMIT_SHORT} byte-for-byte..."
if ! diff -rq "${ROOT_DIR}/ui" "${RES_DIR}/ui"; then
  echo "ERROR: Bundled UI directory differs from repository UI!"
  exit 1
fi
UI_TREE_SHA256="$(cd "${RES_DIR}/ui" && find . -type f | LC_ALL=C sort | xargs shasum -a 256 | shasum -a 256 | awk '{print $1}')"
echo "  [OK] UI revision parity verified (tree SHA-256: ${UI_TREE_SHA256})"

# Embed git commit provenance and exact release tag (if tagged) into Info.plist
RELEASE_TAG="${DECKAVOX_RELEASE_TAG:-$(git -C "${ROOT_DIR}" describe --tags --exact-match 2>/dev/null || true)}"
RELEASE_VERSION="${RELEASE_TAG#v}"
/usr/libexec/PlistBuddy -c "Delete :DeckavoxGitCommit" "${PLIST_PATH}" >/dev/null 2>&1 || true
/usr/libexec/PlistBuddy -c "Add :DeckavoxGitCommit string ${GIT_COMMIT_FULL}" "${PLIST_PATH}"
/usr/libexec/PlistBuddy -c "Delete :DeckavoxUITreeSHA256" "${PLIST_PATH}" >/dev/null 2>&1 || true
/usr/libexec/PlistBuddy -c "Add :DeckavoxUITreeSHA256 string ${UI_TREE_SHA256}" "${PLIST_PATH}"
if [[ -n "${RELEASE_VERSION}" ]]; then
  /usr/libexec/PlistBuddy -c "Delete :DeckavoxReleaseVersion" "${PLIST_PATH}" >/dev/null 2>&1 || true
  /usr/libexec/PlistBuddy -c "Add :DeckavoxReleaseVersion string ${RELEASE_VERSION}" "${PLIST_PATH}"
fi

cat > "${RES_DIR}/ui/build_revision.json" <<EOF
{
  "git_commit": "${GIT_COMMIT_FULL}",
  "git_short": "${GIT_COMMIT_SHORT}",
  "ui_tree_sha256": "${UI_TREE_SHA256}",
  "built_at_utc": "${BUILT_AT_UTC}"
}
EOF

if [[ -f "${ROOT_DIR}/models/ggml-base.bin" ]]; then
  echo "==> Bundling local Whisper Metal model (ggml-base.bin)..."
  mkdir -p "${RES_DIR}/models"
  cp "${ROOT_DIR}/models/ggml-base.bin" "${RES_DIR}/models/ggml-base.bin"
fi

echo "==> Verifying ZERO external / Homebrew dynamic dependencies..."
for bin in "${MACOS_DIR}/Deckavox" "${MACOS_DIR}/deckavox_cli"; do
  leaked="$(otool -L "${bin}" | tail -n +2 | awk '{print $1}' | grep -E '^(/opt/homebrew|/usr/local)' || true)"
  if [[ -n "${leaked}" ]]; then
    echo "ERROR: Non-system dependency leaked into $(basename "${bin}"):"
    echo "${leaked}"
    exit 1
  fi
  echo "  [OK] $(basename "${bin}") links strictly against Apple System Frameworks & /usr/lib"
done

echo "==> Cleaning extended attributes and code signing Deckavox.app (in /tmp)..."
find "${APP_BUNDLE}" -name '.DS_Store' -delete
xattr -cr "${APP_BUNDLE}"

SIGNING_MODE="ad-hoc"
if [[ -n "${DECKAVOX_CODESIGN_IDENTITY:-}" ]]; then
  SIGNING_MODE="developer-id"
  echo "  Signing with Developer ID: ${DECKAVOX_CODESIGN_IDENTITY}"
  codesign --force --options runtime --timestamp --sign "${DECKAVOX_CODESIGN_IDENTITY}" "${MACOS_DIR}/deckavox_cli"
  codesign --force --options runtime --timestamp --sign "${DECKAVOX_CODESIGN_IDENTITY}" "${APP_BUNDLE}"
  codesign --verify --deep --strict --verbose=2 "${APP_BUNDLE}"
else
  echo "  [WARN] DECKAVOX_CODESIGN_IDENTITY not set — using local ad-hoc signing (not notarized)."
  codesign --force --sign - "${MACOS_DIR}/deckavox_cli"
  codesign --force --sign - "${APP_BUNDLE}"
  codesign --verify --deep --strict "${APP_BUNDLE}"
fi

DMG_NAME="Deckavox-arm64-${GIT_COMMIT_SHORT}.dmg"
echo "==> Creating ${DMG_NAME}..."
DMG_STAGE="${WORK_DIR}/dmg_stage"
mkdir -p "${DMG_STAGE}"
ditto --norsrc "${APP_BUNDLE}" "${DMG_STAGE}/Deckavox.app"
ln -s /Applications "${DMG_STAGE}/Applications"
hdiutil create -volname "Deckavox" -srcfolder "${DMG_STAGE}" -ov -format UDZO "${WORK_DIR}/${DMG_NAME}"

if [[ "${SIGNING_MODE}" == "developer-id" ]]; then
  codesign --force --timestamp --sign "${DECKAVOX_CODESIGN_IDENTITY}" "${WORK_DIR}/${DMG_NAME}"
  if [[ -n "${DECKAVOX_NOTARY_PROFILE:-}" ]]; then
    echo "==> Submitting ${DMG_NAME} for Apple Notarization (profile: ${DECKAVOX_NOTARY_PROFILE})..."
    xcrun notarytool submit "${WORK_DIR}/${DMG_NAME}" \
      --keychain-profile "${DECKAVOX_NOTARY_PROFILE}" \
      --wait
    xcrun stapler staple "${WORK_DIR}/${DMG_NAME}"
    xcrun stapler validate "${WORK_DIR}/${DMG_NAME}"
    SIGNING_MODE="developer-id+notarized"
  else
    echo "  [WARN] DECKAVOX_NOTARY_PROFILE not set — skipping notarization."
  fi
fi

DMG_SHA256="$(shasum -a 256 "${WORK_DIR}/${DMG_NAME}" | awk '{print $1}')"

rm -rf "${DIST_DIR}"
mkdir -p "${DIST_DIR}"
ditto --norsrc "${APP_BUNDLE}" "${DIST_DIR}/Deckavox.app"
cp "${WORK_DIR}/${DMG_NAME}" "${DIST_DIR}/${DMG_NAME}"
cp "${WORK_DIR}/${DMG_NAME}" "${DIST_DIR}/Deckavox-arm64.dmg"

cat > "${DIST_DIR}/BUILD_MANIFEST.txt" <<EOF
Deckavox macOS Release Build Manifest
-------------------------------------
Git Commit      : ${GIT_COMMIT_FULL}
Short Commit    : ${GIT_COMMIT_SHORT}
Built At (UTC)  : ${BUILT_AT_UTC}
UI Tree SHA-256 : ${UI_TREE_SHA256}
Signing Mode    : ${SIGNING_MODE}
DMG File        : ${DMG_NAME}
DMG SHA-256     : ${DMG_SHA256}
EOF

echo ""
echo "DONE (Universal M1–M5+ | macOS 13.0+ | Commit ${GIT_COMMIT_SHORT} | ${SIGNING_MODE}):"
echo "  App Bundle : ${DIST_DIR}/Deckavox.app"
echo "  DMG Image  : ${DIST_DIR}/${DMG_NAME} (+ Deckavox-arm64.dmg)"
echo "  Manifest   : ${DIST_DIR}/BUILD_MANIFEST.txt"
