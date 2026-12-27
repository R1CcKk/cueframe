#!/usr/bin/env bash
set -euo pipefail

# Downloads the official MIT-licensed multilingual ggml-base.bin model (EN + IT, ~141 MB)
# into models/ and verifies its pinned SHA-256 digest.

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODEL_DIR="${ROOT_DIR}/models"
MODEL_PATH="${MODEL_DIR}/ggml-base.bin"
MODEL_URL="https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-base.bin"
EXPECTED_SHA256="60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe"

verify_sha256() {
  local actual
  actual="$(shasum -a 256 "${MODEL_PATH}" | awk '{print $1}')"
  if [[ "${actual}" != "${EXPECTED_SHA256}" ]]; then
    echo "ERROR: SHA-256 mismatch for ${MODEL_PATH}!"
    echo "  Expected: ${EXPECTED_SHA256}"
    echo "  Actual  : ${actual}"
    rm -f "${MODEL_PATH}"
    exit 1
  fi
  echo "[Deckavox] Verified SHA-256: ${actual}"
}

mkdir -p "${MODEL_DIR}"
if [[ ! -f "${MODEL_PATH}" ]]; then
  echo "[Deckavox] Downloading multilingual Whisper base model (EN + IT, ~141 MB)..."
  curl -fL --progress-bar -o "${MODEL_PATH}" "${MODEL_URL}"
else
  echo "[Deckavox] Model already present at ${MODEL_PATH}"
fi
verify_sha256

echo "[Deckavox] Done! Package or run Deckavox:"
echo "  bash scripts/package_macos_app.sh"
echo "  ./build/standalone-arm64/deckavox_cli --live examples/deckavox_showcase_demo.deck.json --asr whisper --lang en"
