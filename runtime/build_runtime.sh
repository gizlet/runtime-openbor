#!/bin/sh
# Assembles runtime.sqfs containing:
#   bin/launch
#   usr/lib/openbor/OpenBOR
#   usr/share/doc/{openbor,libvorbis-dev,libvpx-dev}/copyright
#   empty mountpoints and /etc placeholders for private namespace runtime
# STRICTLY EXCLUDES all Runtime 1 system libraries and any absolute symlinks.
set -eu

out_sqfs=$1
root=/tmp/rt-root
rm -rf "$root"
mkdir -p "$root/bin" \
    "$root/usr/lib/openbor" \
    "$root/usr/share/doc/openbor" \
    "$root/usr/share/doc/libvorbis-dev" \
    "$root/usr/share/doc/libvpx-dev" \
    "$root/dev" "$root/proc" "$root/sys" "$root/run" "$root/save" "$root/game" \
    "$root/home" "$root/media" "$root/mnt" "$root/lib" "$root/etc" \
    "$root/data/device/runtime/1"
chmod 1777 "$root/tmp" 2>/dev/null || { mkdir -m 1777 "$root/tmp"; }

install -m 0755 /in/launch "$root/bin/launch"
install -m 0755 /in/OpenBOR "$root/usr/lib/openbor/OpenBOR"
cp /in/openbor.copyright "$root/usr/share/doc/openbor/copyright"
cp /usr/share/doc/libvorbis-dev/copyright "$root/usr/share/doc/libvorbis-dev/copyright"
cp /usr/share/doc/libvpx-dev/copyright "$root/usr/share/doc/libvpx-dev/copyright"

# Configuration stubs for Runtime 1 & bind mounts inside the namespace.
cat <<'EOF' > "$root/etc/ld.so.conf"
/data/device/runtime/1/lib
EOF
: > "$root/etc/asound.conf"

# Hard guard 1: zero duplicate Runtime 1 system libraries inside runtime.sqfs.
forbidden=$(find "$root" \( \
    -name 'libfreetype.so*' -o -name 'libpng16.so*' -o \
    -name 'libc.so*' -o -name 'libc-*.so*' -o -name 'libm.so*' -o -name 'libmvec.so*' -o -name 'libpthread.so*' -o \
    -name 'libdl.so*' -o -name 'librt.so*' -o -name 'ld-linux-aarch64*' -o \
    -name 'libstdc++*' -o -name 'libgcc_s*' -o \
    -name 'libEGL*.so*' -o -name 'libGLES*.so*' -o -name 'libGL*.so*' -o \
    -name 'libgbm*.so*' -o -name 'libdrm*.so*' -o -name 'libLLVM*.so*' -o \
    -path '*/lib/dri/*' -o -path '*/lib/*/dri/*' -o -path '*/gconv/*' -o \
    -name 'libasound*.so*' -o -name 'libpipewire*.so*' -o -name 'libspa*.so*' -o \
    -name 'libSDL2*.so*' -o -name 'libudev*.so*' -o \
    -name 'libogg*.so*' -o -name 'libvorbis*.so*' -o -name 'libFLAC*.so*' -o \
    -name 'libz.so*' -o -name 'libzstd*.so*' \
\))
if [ -n "$forbidden" ]; then
    echo "Forbidden duplicate system libraries in runtime.sqfs:" >&2
    echo "$forbidden" >&2
    exit 1
fi

# Hard guard 2: zero absolute symlinks inside runtime.sqfs.
abs_links=$(find "$root" -type l | while IFS= read -r l; do
    target=$(readlink "$l")
    case "$target" in
        /*) printf '%s -> %s\n' "$l" "$target" ;;
    esac
done)
if [ -n "$abs_links" ]; then
    echo "Forbidden absolute symlinks in runtime.sqfs:" >&2
    echo "$abs_links" >&2
    exit 1
fi

epoch=$SOURCE_DATE_EPOCH
unset SOURCE_DATE_EPOCH
mksquashfs "$root" "/out/$out_sqfs" -comp zstd -noappend -no-xattrs -all-root \
    -all-time "$epoch" -mkfs-time "$epoch" -no-progress -quiet
