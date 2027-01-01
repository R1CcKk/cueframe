#!/usr/bin/env bash
set -euo pipefail

# Downloads the official MIT-licensed Whisper models and verifies their pinned SHA-256 digests:
#   - Default: ggml-base.bin (~141 MB) into models/ (bundled in Deckavox-arm64.dmg for English)
#   - Optional (--with-it): ggml-small-q5_1.bin (~190 MB) into
#     ~/Library/Application Support/Deckavox/models/ for local Italian testing & live talks.

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODEL_DIR="${ROOT_DIR}/models"
BASE_PATH="${MODEL_DIR}/ggml-base.bin"
BASE_URL="https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-base.bin"
BASE_SHA256="60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe"

IT_MODEL_DIR="${HOME}/Library/Application Support/Deckavox/models"
IT_PATH="${IT_MODEL_DIR}/ggml-small-q5_1.bin"
IT_URL="https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-small-q5_1.bin"
IT_SHA256="ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb"

WITH_IT=0
for arg in "$@"; do
  if [[ "${arg}" == "--with-it" ]]; then
    WITH_IT=1
  fi
done

download_and_verify() {
  local label="$1"
  local url="$2"
  local dest="$3"
  local expected_sha="$4"

  mkdir -p "$(dirname "${dest}")"
  if [[ ! -f "${dest}" ]]; then
    echo "[Deckavox] Downloading ${label}..."
    curl -fL --progress-bar -o "${dest}.tmp" "${url}"
    mv "${dest}.tmp" "${dest}"
  else
    echo "[Deckavox] Model already present at ${dest}"
  fi

  local actual
  actual="$(shasum -a 256 "${dest}" | awk '{print $1}')"
  if [[ "${actual}" != "${expected_sha}" ]]; then
    echo "ERROR: SHA-256 mismatch for ${dest}!"
    echo "  Expected: ${expected_sha}"
    echo "  Actual  : ${actual}"
    rm -f "${dest}"
    exit 1
  fi
  echo "[Deckavox] Verified SHA-256: ${actual}"
}

download_and_verify "Whisper Base (EN default, ~141 MB)" "${BASE_URL}" "${BASE_PATH}" "${BASE_SHA256}"

if [[ "${WITH_IT}" == "1" ]]; then
  download_and_verify "Whisper Small Q5_1 (Italiano, ~190 MB)" "${IT_URL}" "${IT_PATH}" "${IT_SHA256}"
fi

echo "[Deckavox] Done! Package or run Deckavox:"
echo "  bash scripts/package_macos_app.sh"
echo "  ./build/standalone-arm64/deckavox_cli --live examples/deckavox_showcase_demo.deck.json --asr whisper --lang en"
if [[ "${WITH_IT}" == "1" ]]; then
  echo "  ./build/standalone-arm64/deckavox_cli --live examples/deckavox_showcase_demo_it.deck.json --asr whisper --lang it"
else
  echo "  (Tip: pass --with-it to also install the ~190 MB Italian model locally)"
fi
