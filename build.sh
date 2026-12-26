#!/usr/bin/env bash
# Build both halves of vkskeleton-vr for Linux:
#   build/vkvr-bridge       64-bit OpenXR process
#   build/vkskeleton-vr.so  32-bit renderer (submodule) + VR game module
#
# Needs: gcc with -m32, python3, Vulkan/X11 headers, the OpenXR loader and
# headers (libopenxr-dev / openxr), and the 32-bit runtime libraries the
# renderer needs (see vkskeleton/README.md).  The 32-bit libraries are found
# the same way the renderer's build.sh finds them (any multilib layout).
set -euo pipefail
cd "$(dirname "$0")"
[[ -f vkskeleton/src/vkskeleton.c ]] || {
    echo "renderer submodule missing: git submodule update --init" >&2
    exit 1
}
CC="${CC:-gcc}"
PYTHON="${PYTHON:-python3}"
mkdir -p build

"$CC" -O2 -Wall -Wextra -Wno-missing-field-initializers -std=gnu11 \
    bridge/vkvr_bridge.c -o build/vkvr-bridge \
    -lopenxr_loader -lvulkan -lm
echo "built: $(pwd)/build/vkvr-bridge"

"$PYTHON" vkskeleton/tools/gen_shaders.py build/shaders_spirv.h
libs="$(CC="$CC" "$PYTHON" vkskeleton/tools/find_32bit_libs.py)"
mapfile -t LIBS <<< "$libs"

# Same include order as the renderer: its compat shims before the system
# headers, and the multiarch directories so -m32 finds vulkan/X11 headers.
INCLUDES=(-Ibuild -Ivkskeleton/src -Ivkskeleton/src/compat)
for d in /usr/include/x86_64-linux-gnu /usr/include/i386-linux-gnu \
         /usr/local/include /usr/include; do
    [[ -d "$d" ]] && INCLUDES+=("-I$d")
done
CFLAGS=(-m32 -O3 -msse2 -fPIC -fno-stack-protector -Wall -Wno-missing-braces)
"$CC" --version | head -n 1 | grep -qi clang || CFLAGS+=(-mfpmath=sse)

OBJS=()
for src in vkskeleton/src/vkskeleton.c vkskeleton/src/vk_linux.c \
           vkskeleton/src/vk_math.c vkskeleton/src/vk_vulkan.c \
           vkskeleton/src/vk_texture.c vkskeleton/src/vk_pipeline.c \
           vkskeleton/src/vk_frame.c vkskeleton/src/vk_batch.c \
           vkskeleton/src/vk_gl_draw.c vkskeleton/src/vk_gl_state.c \
           vkskeleton/src/vk_freecam.c vkskeleton/src/vk_studio.c \
           vkskeleton/src/vk_profile.c \
           game/vkvr_game.c game/vkvr_weapons.c \
           game/vkvr_hud.c game/vkvr_hands.c game/vkvr_mirror.c \
           game/vkvr_haptics.c game/vkvr_grips.c game/vkvr_offhand.c \
           game/vkvr_gestures.c game/vkvr_cursor.c game/vkvr_scope.c \
           game/vkvr_vmoverride.c; do
    obj="build/$(basename "${src%.c}").o"
    "$CC" "${CFLAGS[@]}" "${INCLUDES[@]}" -c "$src" -o "$obj"
    OBJS+=("$obj")
done
"$CC" -m32 -nostdlib -shared -Wl,-z,defs -o build/vkskeleton-vr.so \
    "${OBJS[@]}" "${LIBS[@]}"
echo "built: $(pwd)/build/vkskeleton-vr.so"
