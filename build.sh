#!/usr/bin/env bash
# Build both halves of vkskeleton-vr:
#   build/vkvr-bridge       64-bit OpenXR process
#   build/vkskeleton-vr.so  32-bit renderer (submodule) + VR game module
#
# Needs: gcc with -m32, libvulkan-dev, libopenxr-dev, libx11-dev, python3 and
# the 32-bit runtime libraries the renderer needs (see vkskeleton/README.md).
set -euo pipefail
cd "$(dirname "$0")"
[[ -f vkskeleton/src/vkskeleton.c ]] || {
    echo "renderer submodule missing: git submodule update --init" >&2
    exit 1
}
mkdir -p build

gcc -O2 -Wall -Wextra -Wno-missing-field-initializers -std=gnu11 \
    bridge/vkvr_bridge.c -o build/vkvr-bridge \
    -lopenxr_loader -lvulkan -lm
echo "built: $(pwd)/build/vkvr-bridge"

python3 vkskeleton/tools/gen_shaders.py build/shaders_spirv.h
CFLAGS=(-m32 -O3 -msse2 -mfpmath=sse -fPIC -Wall -Wno-missing-braces
        -Ibuild -Ivkskeleton/src -Ivkskeleton/src/compat
        -I/usr/include/x86_64-linux-gnu)
gcc "${CFLAGS[@]}" -c vkskeleton/src/vkskeleton.c -o build/vkskeleton.o
gcc "${CFLAGS[@]}" -c game/vkvr_game.c -o build/vkvr_game.o
gcc "${CFLAGS[@]}" -c game/vkvr_weapons.c -o build/vkvr_weapons.o
gcc "${CFLAGS[@]}" -c game/vkvr_hud.c -o build/vkvr_hud.o
gcc "${CFLAGS[@]}" -c game/vkvr_hands.c -o build/vkvr_hands.o
gcc "${CFLAGS[@]}" -c game/vkvr_mirror.c -o build/vkvr_mirror.o
ld -m elf_i386 -shared -o build/vkskeleton-vr.so \
    build/vkskeleton.o build/vkvr_game.o build/vkvr_weapons.o build/vkvr_hud.o build/vkvr_hands.o build/vkvr_mirror.o \
    /usr/lib/i386-linux-gnu/libc.so.6 \
    /usr/lib/i386-linux-gnu/libm.so.6 \
    /usr/lib/i386-linux-gnu/libX11.so.6
echo "built: $(pwd)/build/vkskeleton-vr.so"
