#!/usr/bin/env bash
set -euo pipefail

# Installs whisper-cpp (MIT license, Apple Silicon Metal GPU accelerated) via Homebrew
# and downloads the official multilingual ggml-base.bin model (EN + IT, ~141 MB) into models/.

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODEL_DIR="${ROOT_DIR}/models"
MODEL_PATH="${MODEL_DIR}/ggml-base.bin"
MODEL_URL="https://huggingface.co/ggerganov/whisper.cpp/resolve/main/ggml-base.bin"

echo "[Cueframe] Checking Homebrew whisper-cpp..."
if ! brew list whisper-cpp >/dev/null 2>&1; then
  brew install whisper-cpp
else
  echo "[Cueframe] whisper-cpp already installed."
fi

mkdir -p "${MODEL_DIR}"
if [[ ! -f "${MODEL_PATH}" ]]; then
  echo "[Cueframe] Downloading multilingual Whisper base model (EN + IT, ~141 MB)..."
  curl -fL --progress-bar -o "${MODEL_PATH}" "${MODEL_URL}"
else
  echo "[Cueframe] Model already present at ${MODEL_PATH}"
fi

echo "[Cueframe] Done! Rebuild Cueframe to enable --asr whisper:"
echo "  cmake --preset release-m2 && cmake --build --preset release-m2 -j 8"
echo "  ./build/release-m2/cueframe_cli --live examples/hpc_strong_scaling.deck.json --asr whisper --lang en"
