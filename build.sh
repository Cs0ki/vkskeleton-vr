#!/usr/bin/env bash
# Build the 64-bit OpenXR bridge: build/vkvr-bridge
#
# Needs: gcc, Vulkan headers/loader (libvulkan-dev), OpenXR headers/loader
# (libopenxr-dev, libopenxr-loader1).
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build
gcc -O2 -Wall -Wextra -Wno-missing-field-initializers -std=gnu11 \
    bridge/vkvr_bridge.c -o build/vkvr-bridge \
    -lopenxr_loader -lvulkan -lm
echo "built: $(pwd)/build/vkvr-bridge"
