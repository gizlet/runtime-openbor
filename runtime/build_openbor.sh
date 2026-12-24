#!/bin/sh
# Builds native ARM64 SDL2 OpenBOR 4.0 inside the pinned Debian forky sysroot:
# - Uses SDL2 renderer (KMSDRM/GLES2 via Runtime 1 libSDL2-2.0.so.0), disabling
#   desktop OpenGL (USE_OPENGL=OFF, USE_LOADGL=OFF) and Tremor (USE_TREMOR=OFF).
# - Enables GFX scaling, Vorbis audio, PNG, zlib, pthread, and WebM video.
# - Statically links libvorbisfile.a and libvpx.a (neither is in Runtime 1),
#   while dynamically linking Runtime 1 shared libs (libSDL2, libpng16, libz,
#   libvorbis, libogg, libm, libc).
# - Also compiles upstream tests/test_spriteq_sort.c for Cortex-A35 QEMU checks.
set -eu

out_bin=$1
out_test=$2
out_copyright=$3

work=/tmp/openbor-build
src="$work/src"
bld="$work/build"
rm -rf "$work"
mkdir -p "$src" "$bld"

tar -xzf /in/openbor.tar.gz -C "$src" --strip-components=1

if [ -d /in/patches ]; then
    for p in /in/patches/*.patch; do
        [ -f "$p" ] || continue
        echo "Applying $(basename "$p")"
        patch -d "$src" -p1 < "$p"
    done
fi

vorbisfile_a=/usr/lib/aarch64-linux-gnu/libvorbisfile.a
vpx_a=/usr/lib/aarch64-linux-gnu/libvpx.a
[ -f "$vorbisfile_a" ] || { echo "Missing $vorbisfile_a in sysroot" >&2; exit 1; }
[ -f "$vpx_a" ] || { echo "Missing $vpx_a in sysroot" >&2; exit 1; }

export OPENBOR_VERSION_BUILD=7610
export OPENBOR_VERSION_COMMIT=541e59c

cmake -S "$src" -B "$bld" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=gcc \
    -DCMAKE_C_FLAGS="-O3 -DGIZLET_HANDHELD=1 -ffile-prefix-map=$src= -ffile-prefix-map=$bld=" \
    -DCMAKE_EXE_LINKER_FLAGS="-Wl,--as-needed" \
    -DGIZLET_BUILD=ON \
    -DBUILD_LINUX=ON \
    -DTARGET_ARCH=ARM64 \
    -DUSE_SDL=ON \
    -DUSE_OPENGL=OFF \
    -DUSE_LOADGL=OFF \
    -DUSE_PTHREAD=ON \
    -DUSE_WEBM=ON \
    -DUSE_VORBIS=ON \
    -DUSE_TREMOR=OFF \
    -DUSE_GFX=ON \
    -DVORBISFILE_LIBRARY="$vorbisfile_a" \
    -DVPX_LIBRARY="$vpx_a"

cmake --build "$bld" -j "$(nproc)"

install -m 0755 "$bld/OpenBOR" "/out/$out_bin"
strip --strip-unneeded "/out/$out_bin"

# Verify zero unwanted NEEDED libraries (no X11, Wayland, libvorbisfile, libvpx, etc.).
needed=$(readelf -d "/out/$out_bin" | grep '(NEEDED)' || true)
echo "OpenBOR NEEDED libraries:"
printf '%s\n' "$needed"
if printf '%s\n' "$needed" | grep -qE 'libX11|libwayland|libpulse|libpipewire|libjack|libvorbisfile|libvpx|libGL\.|libGLX'; then
    echo "FAIL: unwanted NEEDED library in OpenBOR:" >&2
    printf '%s\n' "$needed" >&2
    exit 1
fi

# Build upstream sprite queue stable-sort unit test (runs under QEMU Cortex-A35 in smoke_test).
gcc -std=c99 -O2 -Wall -Wextra -ffunction-sections -fdata-sections \
    -ffile-prefix-map="$src=" \
    -I"$src/engine" \
    -I"$src/engine/source" \
    -I"$src/engine/source/gamelib" \
    "$src/tests/test_spriteq_sort.c" \
    -Wl,--gc-sections \
    -o "/out/$out_test"

# Collect upstream OpenBOR license.
cp "$src/LICENSE" "/out/$out_copyright"
