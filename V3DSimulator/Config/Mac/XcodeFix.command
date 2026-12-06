#!/bin/bash
set -euo pipefail

XCODE_DEV_DIR="/Applications/Xcode.app/Contents/Developer"

if [[ ! -d "$XCODE_DEV_DIR" ]]; then
  echo "Error: Xcode developer directory not found at $XCODE_DEV_DIR" >&2
  exit 1
fi

CURRENT_DIR="$(xcode-select -p 2>/dev/null || true)"
if [[ "$CURRENT_DIR" == "$XCODE_DEV_DIR" ]]; then
  echo "Already configured: $CURRENT_DIR"
  exit 0
fi

sudo xcode-select --switch "$XCODE_DEV_DIR"
echo "Active developer directory: $(xcode-select -p)"
