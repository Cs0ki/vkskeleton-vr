#!/usr/bin/env bash
# Cross-build vkskeleton-vr for Windows / MetaHookSv (also runs under Proton):
#   build/win/vkskeleton-vr.dll   32-bit MetaHookSv plugin: renderer + VR module
#   build/win/vkvr-bridge.exe     64-bit OpenXR process (the plugin starts it)
#   build/win/openxr_loader.dll   Khronos OpenXR loader (x64), for the bridge
#
# Needs: i686-w64-mingw32 and x86_64-w64-mingw32 gcc/g++/dlltool, python3,
# Vulkan headers with vulkan_win32.h, OpenXR headers, curl and unzip (or
# OPENXR_LOADER_DLL=/path/to/openxr_loader.dll to skip the download).
# Install: copy the three files into svencoop/metahook/plugins/ and list
# vkskeleton-vr.dll (instead of vkskeleton.dll) in plugins.lst.
set -euo pipefail
cd "$(dirname "$0")"
[[ -f vkskeleton/src/vkskeleton.c ]] || {
    echo "renderer submodule missing: git submodule update --init" >&2
    exit 1
}
PYTHON="${PYTHON:-python3}"
CC32="${CC32:-i686-w64-mingw32-gcc}"
CXX32="${CXX32:-i686-w64-mingw32-g++}"
CC64="${CC64:-x86_64-w64-mingw32-gcc}"
DLLTOOL64="${DLLTOOL64:-x86_64-w64-mingw32-dlltool}"
VULKAN_INCLUDE="${VULKAN_INCLUDE:-/usr/include}"
OPENXR_INCLUDE="${OPENXR_INCLUDE:-/usr/include}"
OPENXR_VERSION=1.1.60
OPENXR_SHA256=f4a0fc334f73ead29501d5a2a53aa453d6bb79b3b2274120996838fd8c52050a

fail() { printf 'build-windows.sh: %s\n' "$*" >&2; exit 1; }
for t in "$CC32" "$CXX32" "$CC64" "$DLLTOOL64" "$PYTHON"; do
    command -v "$t" >/dev/null 2>&1 || fail "$t not found"
done
[[ -f "$VULKAN_INCLUDE/vulkan/vulkan_win32.h" ]] || fail "no vulkan/vulkan_win32.h in $VULKAN_INCLUDE"
[[ -f "$OPENXR_INCLUDE/openxr/openxr.h" ]] || fail "no openxr/openxr.h in $OPENXR_INCLUDE"

OUT=build/win
mkdir -p "$OUT"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

# MinGW must not see glibc's headers: stage only Vulkan / OpenXR headers.
mkdir -p "$tmp/include"
cp -a "$VULKAN_INCLUDE/vulkan" "$tmp/include/"
[[ -d "$VULKAN_INCLUDE/vk_video" ]] && cp -a "$VULKAN_INCLUDE/vk_video" "$tmp/include/"
cp -a "$OPENXR_INCLUDE/openxr" "$tmp/include/"

"$PYTHON" vkskeleton/tools/gen_shaders.py build/shaders_spirv.h

# ---- 32-bit plugin: renderer + VR game module + MetaHook adapter --------
INC32=(-Ibuild -Ivkskeleton/src "-I$tmp/include")
F32=(-O2 -msse2 -mfpmath=sse -fno-stack-protector -Wall -Wno-attributes
     -Wno-missing-braces -DVKSKELETON_WINDOWS -DVKSKELETON_VKX_MODULE)
OBJS=()
for src in vkskeleton/src/vkskeleton.c game/vkvr_game.c game/vkvr_weapons.c \
           game/vkvr_hud.c game/vkvr_hands.c game/vkvr_mirror.c; do
    obj="$tmp/$(basename "${src%.c}").o"
    "$CC32" "${F32[@]}" "${INC32[@]}" -c "$src" -o "$obj"
    OBJS+=("$obj")
done
"$CXX32" "${F32[@]}" "${INC32[@]}" -c vkskeleton/src/metahook_plugin.cpp \
    -o "$tmp/metahook_plugin.o"
"$CXX32" -shared -static-libgcc -static-libstdc++ -Wl,--no-undefined \
    -o "$OUT/vkskeleton-vr.dll" "${OBJS[@]}" "$tmp/metahook_plugin.o" \
    -lopengl32 -lgdi32 -luser32 -lkernel32 \
    -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic
echo "built: $(pwd)/$OUT/vkskeleton-vr.dll"

# ---- 64-bit bridge -------------------------------------------------------
# Import libraries for exactly the Vulkan / OpenXR functions the bridge
# calls directly (extension functions are loaded at run time).
"$PYTHON" - bridge/vkvr_bridge.c "$tmp" <<'PY'
import re, sys
src = open(sys.argv[1]).read()
src = re.sub(r'"(?:\\.|[^"\\])*"', '""', src)          # drop string literals
for prefix, dll in (("vk", "vulkan-1.dll"), ("xr", "openxr_loader.dll")):
    names = sorted(set(re.findall(r'\b(' + prefix + r'[A-Z]\w+)\b', src)))
    with open(f"{sys.argv[2]}/{dll[:-4]}.def", "w") as f:
        f.write(f"LIBRARY {dll}\nEXPORTS\n" + "".join(f"    {n}\n" for n in names))
PY
"$DLLTOOL64" --input-def "$tmp/vulkan-1.def" --dllname vulkan-1.dll \
    --output-lib "$tmp/libvulkan-1.a"
"$DLLTOOL64" --input-def "$tmp/openxr_loader.def" --dllname openxr_loader.dll \
    --output-lib "$tmp/libopenxr_loader.a"
"$CC64" -O2 -Wall -Wextra -Wno-missing-field-initializers -std=gnu11 \
    "-I$tmp/include" bridge/vkvr_bridge.c -o "$OUT/vkvr-bridge.exe" \
    -static-libgcc "$tmp/libopenxr_loader.a" "$tmp/libvulkan-1.a" -lm
echo "built: $(pwd)/$OUT/vkvr-bridge.exe"

# ---- OpenXR loader (Khronos release, pinned) -------------------------------
if [[ -n "${OPENXR_LOADER_DLL:-}" ]]; then
    cp "$OPENXR_LOADER_DLL" "$OUT/openxr_loader.dll"
elif [[ ! -f "$OUT/openxr_loader.dll" ]]; then
    zip="build/openxr_loader_windows-$OPENXR_VERSION.zip"
    if [[ ! -f "$zip" ]]; then
        curl -fL --retry 3 -o "$zip.part" \
            "https://github.com/KhronosGroup/OpenXR-SDK-Source/releases/download/release-$OPENXR_VERSION/openxr_loader_windows-$OPENXR_VERSION.zip"
        mv "$zip.part" "$zip"
    fi
    echo "$OPENXR_SHA256  $zip" | sha256sum -c --quiet - ||
        fail "checksum mismatch for $zip (delete it to download again)"
    entry="$(unzip -Z1 "$zip" | grep -iE '(^|/)x64/bin/openxr_loader\.dll$' | head -n 1)"
    [[ -n "$entry" ]] || fail "no x64/bin/openxr_loader.dll in $zip"
    unzip -p "$zip" "$entry" > "$OUT/openxr_loader.dll"
fi
echo "built: $(pwd)/$OUT/openxr_loader.dll"
