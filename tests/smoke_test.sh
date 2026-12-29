#!/usr/bin/env bash
set -euo pipefail

RUNTIME_SQFS=$1
TEST_BIN=$2

echo "=== [1/4] Inspect runtime.sqfs contents, zero duplicate system libs, and zero absolute symlinks ==="
RT=/tmp/smoke-rt
rm -rf "$RT"
unsquashfs -d "$RT" -no-xattrs -q "$RUNTIME_SQFS"

forbidden=$(find "$RT" \( \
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
    echo "FAIL: forbidden duplicate Runtime 1 libraries found in runtime.sqfs:" >&2
    echo "$forbidden" >&2
    exit 1
fi

abs_links=$(find "$RT" -type l | while IFS= read -r l; do
    target=$(readlink "$l")
    case "$target" in
        /*) printf '%s -> %s\n' "$l" "$target" ;;
    esac
done)
if [ -n "$abs_links" ]; then
    echo "FAIL: forbidden absolute symlinks found in runtime.sqfs:" >&2
    echo "$abs_links" >&2
    exit 1
fi

for req in \
    "$RT/bin/launch" \
    "$RT/usr/lib/openbor/OpenBOR" \
    "$RT/usr/share/doc/openbor/copyright" \
    "$RT/usr/share/doc/libvorbis-dev/copyright" \
    "$RT/usr/share/doc/libvpx-dev/copyright"
do
    [ -e "$req" ] || { echo "FAIL: missing $req in runtime.sqfs" >&2; exit 1; }
done

if readelf -l "$RT/bin/launch" | grep -q INTERP; then
    echo "FAIL: bin/launch is not statically linked" >&2
    readelf -l "$RT/bin/launch" >&2
    exit 1
fi
[ -x "$RT/bin/launch" ] || { echo "FAIL: bin/launch is not executable" >&2; exit 1; }

needed=$(readelf -d "$(readlink -f "$RT/usr/lib/openbor/OpenBOR")" | grep '(NEEDED)' || true)
echo "  NEEDED in OpenBOR:"
printf '%s\n' "$needed"
if printf '%s\n' "$needed" | grep -qE 'libX11|libwayland|libpulse|libpipewire|libjack|libvorbisfile|libvpx|libGL\.|libGLX|libvulkan|libcurl'; then
    echo "FAIL: unwanted NEEDED library in OpenBOR:" >&2
    printf '%s\n' "$needed" >&2
    exit 1
fi
echo "PASS: runtime.sqfs layout, zero-duplicate-libs, and zero-absolute-symlink checks"

echo "=== [2/4] Verify dynamic linking strictly against Runtime 1 ==="
MOCK_RT1=/tmp/mock-rt1
rm -rf "$MOCK_RT1"
mkdir -p "$MOCK_RT1/lib" "$MOCK_RT1/share/alsa" "$MOCK_RT1/share/pipewire" \
    "$MOCK_RT1/lib/pipewire-0.3" "$MOCK_RT1/lib/spa-0.2" \
    "$MOCK_RT1/lib/dri" "$MOCK_RT1/lib/gbm" "$MOCK_RT1/share/glvnd/egl_vendor.d"
: > "$MOCK_RT1/share/alsa/alsa.conf"

# Populate ONLY libraries actually provided by Gizlet OS Runtime 1
# (specifically excluding libvorbisfile.so.3 and libvpx.so*).
rt1_libs=(
    ld-linux-aarch64.so.1
    libc.so.6 libm.so.6 libmvec.so.1 libpthread.so.0 libdl.so.2 librt.so.1
    libstdc++.so.6 libgcc_s.so.1
    libfreetype.so.6 libpng16.so.16
    libogg.so.0 libvorbis.so.0 libvorbisenc.so.2
    libz.so.1 libzstd.so.1
    libdrm.so.2 libgbm.so.1 libEGL.so.1 libGLESv2.so.2 libGLdispatch.so.0
    libasound.so.2 libSDL2-2.0.so.0 libudev.so.1 libcap.so.2 libexpat.so.1 libffi.so.8
)
for lib in "${rt1_libs[@]}"; do
    for src_dir in /lib /lib/aarch64-linux-gnu /usr/lib/aarch64-linux-gnu; do
        if [ -e "$src_dir/$lib" ]; then
            cp -L "$src_dir/$lib" "$MOCK_RT1/lib/$lib"
            break
        fi
    done
    [ -e "$MOCK_RT1/lib/$lib" ] || { echo "FAIL: sysroot missing $lib for Runtime 1 mock" >&2; exit 1; }
done

out=$("$MOCK_RT1/lib/ld-linux-aarch64.so.1" \
    --inhibit-cache \
    --library-path "$MOCK_RT1/lib" \
    --list "$RT/usr/lib/openbor/OpenBOR")
echo "  ld-linux-aarch64.so.1 --list OpenBOR:"
printf '%s\n' "$out"
for lib in libSDL2-2.0.so.0 libpng16.so.16 libz.so.1 libvorbis.so.0 libogg.so.0 libc.so.6; do
    grep -Fq "$lib => $MOCK_RT1/lib/$lib " <<< "$out" || {
        echo "FAIL: OpenBOR did not resolve $lib from Runtime 1" >&2
        printf '%s\n' "$out" >&2
        exit 1
    }
done
if printf '%s\n' "$out" | grep -q 'not found'; then
    echo "FAIL: unresolved symbols in OpenBOR against Runtime 1:" >&2
    printf '%s\n' "$out" >&2
    exit 1
fi
python3 -c '
import sys
prefix, bin_path = sys.argv[1], sys.argv[2]
checked = 0
for raw in sys.stdin:
    line = raw.strip()
    if " => " not in line:
        continue
    rhs = line.split(" => ", 1)[1].strip()
    resolved = rhs.split(" (", 1)[0].strip()
    if not resolved or not resolved.startswith(prefix):
        sys.stderr.write(f"FAIL: {bin_path} resolved outside Runtime 1 ({prefix}): {line}\n")
        sys.exit(1)
    checked += 1
if checked == 0:
    sys.stderr.write(f"FAIL: no resolved shared libraries parsed for {bin_path}\n")
    sys.exit(1)
' "$MOCK_RT1/lib/" "$RT/usr/lib/openbor/OpenBOR" <<<"$out"
echo "PASS: all dynamic dependencies resolve strictly from Runtime 1"

echo "=== [3/4] Run OpenBOR CLI checks and sprite queue unit test under QEMU Cortex-A35 ==="
ver_out=$(qemu-aarch64 -cpu cortex-a35 \
    "$MOCK_RT1/lib/ld-linux-aarch64.so.1" \
    --inhibit-cache \
    --library-path "$MOCK_RT1/lib" \
    "$RT/usr/lib/openbor/OpenBOR" --version)
echo "  OpenBOR --version: $ver_out"
printf '%s\n' "$ver_out" | grep -q 'OpenBOR v4\.0' || {
    echo "FAIL: unexpected OpenBOR --version output: $ver_out" >&2
    exit 1
}

help_out=$(qemu-aarch64 -cpu cortex-a35 \
    "$MOCK_RT1/lib/ld-linux-aarch64.so.1" \
    --inhibit-cache \
    --library-path "$MOCK_RT1/lib" \
    "$RT/usr/lib/openbor/OpenBOR" --help)
printf '%s\n' "$help_out" | grep -q 'Usage:' || {
    echo "FAIL: unexpected OpenBOR --help output: $help_out" >&2
    exit 1
}

qemu-aarch64 -cpu cortex-a35 "$TEST_BIN"
echo "PASS: OpenBOR CLI and upstream spriteq_sort unit test under QEMU Cortex-A35"

echo "=== [4/4] Test bin/launch container, Paks/Saves/Logs isolation, PipeWire, and signals ==="
FAKE_BIN=/tmp/fake-bin
FAKE_GAME=/tmp/fake-game
FAKE_SAVE=/tmp/fake-save
rm -rf "$FAKE_BIN" "$FAKE_GAME" "$FAKE_SAVE"
mkdir -p "$FAKE_BIN" "$FAKE_GAME/mods" "$FAKE_SAVE"
: > "$FAKE_GAME/mods/sample.pak"

cat <<'EOF' > "$FAKE_BIN/gizlet"
#!/bin/sh
if [ "${1:-}" = "input" ] && [ "${2:-}" = "resolve" ] && [ "${3:-}" = "--sh" ]; then
    cat <<'OUT'
GIZLET_INPUT_VERSION=1
GIZLET_INPUT_FROM_FILE=1
GIZLET_SWAP_AB_RESOLVED=1
GIZLET_GAMEPAD_UP=dpad_up
GIZLET_GAMEPAD_DOWN=dpad_down
GIZLET_GAMEPAD_LEFT=dpad_left
GIZLET_GAMEPAD_RIGHT=dpad_right
GIZLET_GAMEPAD_A=south
GIZLET_GAMEPAD_B=east
GIZLET_GAMEPAD_X=north
GIZLET_GAMEPAD_Y=west
GIZLET_GAMEPAD_L1=right_shoulder
GIZLET_GAMEPAD_R1=left_shoulder
GIZLET_GAMEPAD_L2=left_trigger
GIZLET_GAMEPAD_R2=right_trigger
GIZLET_GAMEPAD_SELECT=back
GIZLET_GAMEPAD_START=start
GIZLET_GAMEPAD_L3=left_stick
GIZLET_GAMEPAD_R3=right_stick
OUT
    exit 0
fi
exit 1
EOF
chmod 755 "$FAKE_BIN/gizlet"

STAGE_CHECK=/tmp/stage-check
rm -rf "$STAGE_CHECK"
mkdir -p "$STAGE_CHECK"
dry_out=$(PATH="$FAKE_BIN:$PATH" \
    XDG_RUNTIME_DIR="$STAGE_CHECK" \
    GIZLET_RUNNER_ROOT="$RT" \
    GIZLET_RUNTIME_1="$MOCK_RT1" \
    GIZLET_OPENBOR_DRY_RUN=1 \
    "$RT/bin/launch" run --dir="$FAKE_GAME" --entry=mods/sample.pak --save="$FAKE_SAVE")
echo "  launch dry-run: $dry_out"
printf '%s\n' "$dry_out" | grep -q 'DRY_RUN root=/ save=/save cwd=/save/work pak=Paks/sample.pak ld_ok=1 rt1_ok=1 game_ro=1 caps_zero=1 remount_denied=1' || {
    echo "FAIL: unexpected launch dry-run output: $dry_out" >&2
    exit 1
}
if [ -n "$(ls -A "$STAGE_CHECK")" ]; then
    echo "FAIL: leftover staging directory in XDG_RUNTIME_DIR: $(ls -A "$STAGE_CHECK")" >&2
    exit 1
fi
[ -d "$FAKE_SAVE/Saves" ] && [ -d "$FAKE_SAVE/ScreenShots" ] && [ -d "$FAKE_SAVE/Logs" ] || {
    echo "FAIL: missing Saves/ScreenShots/Logs under --save" >&2
    exit 1
}
[ "$(readlink "$FAKE_SAVE/work/Saves")" = "../Saves" ] || { echo "FAIL: bad work/Saves link" >&2; exit 1; }
[ "$(readlink "$FAKE_SAVE/work/ScreenShots")" = "../ScreenShots" ] || { echo "FAIL: bad work/ScreenShots link" >&2; exit 1; }
[ "$(readlink "$FAKE_SAVE/work/Logs")" = "../Logs" ] || { echo "FAIL: bad work/Logs link" >&2; exit 1; }
[ "$(readlink "$FAKE_SAVE/work/Paks/sample.pak")" = "/game/mods/sample.pak" ] || { echo "FAIL: bad work/Paks/sample.pak link" >&2; exit 1; }

# Unprivileged UID 20001 + NoNewPrivs=1 + noatime/space --dir test
USER_SAVE=/tmp/fake-save-user
SPACE_GAME="/tmp/My OpenBOR Game"
rm -rf "$USER_SAVE" "$SPACE_GAME"
mkdir -p "$USER_SAVE" "$SPACE_GAME"
NOATIME_CLEANUP=0
CREATED_PW_DIR=0
cleanup_mounts() {
    if [ "$CREATED_PW_DIR" -eq 1 ]; then
        rm -rf /run/pipewire 2>/dev/null || true
        CREATED_PW_DIR=0
    fi
    if [ "$NOATIME_CLEANUP" -eq 1 ]; then
        umount "$SPACE_GAME" 2>/dev/null || true
        NOATIME_CLEANUP=0
    fi
}
trap cleanup_mounts EXIT
if mount -t tmpfs -o mode=0755,noatime,nodiratime tmpfs "$SPACE_GAME" 2>/dev/null; then
    NOATIME_CLEANUP=1
fi
: > "$SPACE_GAME/demo.pak"
chmod -R a+rX "$RT" "$MOCK_RT1" "$FAKE_GAME" "$FAKE_BIN" "$SPACE_GAME"
user_out=$(python3 - "$FAKE_BIN:$PATH" "$RT" "$MOCK_RT1" "$SPACE_GAME" "$USER_SAVE" <<'PY'
import ctypes, os, pathlib, subprocess, sys

path_env, rt, rt1, game_dir, save_dir = sys.argv[1:]
uid_map = pathlib.Path("/proc/self/uid_map").read_text(encoding="utf-8").split()
in_initial_userns = (os.geteuid() == 0 and uid_map == ["0", "0", "4294967295"])
drop_uid = 20001 if in_initial_userns else None

if drop_uid is not None:
    os.chown(save_dir, drop_uid, drop_uid)
    os.chmod(save_dir, 0o700)

libc = ctypes.CDLL("libc.so.6", use_errno=True)
PR_SET_NO_NEW_PRIVS = 38

def preexec():
    if drop_uid is not None:
        os.setgid(drop_uid)
        os.setuid(drop_uid)
    os.umask(0o007)
    if libc.prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0:
        err = ctypes.get_errno()
        raise OSError(err, os.strerror(err))

env = {
    "PATH": path_env,
    "HOME": "/nonexistent-host-home",
    "XDG_RUNTIME_DIR": "/nonexistent-xdg-runtime",
    "TMPDIR": "/nonexistent-host-tmpdir",
    "GIZLET_RUNNER_ROOT": rt,
    "GIZLET_RUNTIME_1": rt1,
    "GIZLET_OPENBOR_DRY_RUN": "1",
}
res = subprocess.run(
    [os.path.join(rt, "bin/launch"), "run", f"--dir={game_dir}", "--entry=demo.pak", f"--save={save_dir}"],
    env=env,
    preexec_fn=preexec,
    capture_output=True,
    text=True,
)
if res.returncode != 0:
    sys.stderr.write(res.stdout + res.stderr)
    raise SystemExit(f"unprivileged OpenBOR launch failed with {res.returncode}")
for sub in ("Saves", "ScreenShots", "Logs", "work/Paks"):
    p = pathlib.Path(save_dir) / sub
    assert p.is_dir(), f"missing {sub}"
    if drop_uid is not None:
        assert os.stat(p).st_uid == drop_uid, f"expected uid {drop_uid}, got {os.stat(p).st_uid}"
assert os.readlink(pathlib.Path(save_dir) / "work" / "Paks" / "demo.pak") == "/game/demo.pak"
print(res.stdout.strip())
PY
)
cleanup_mounts
echo "  launch unprivileged (UID 20001 / NoNewPrivs=1 / space+noatime) dry-run: $user_out"
printf '%s\n' "$user_out" | grep -q 'DRY_RUN root=/ save=/save cwd=/save/work pak=Paks/demo.pak ld_ok=1 rt1_ok=1 game_ro=1 caps_zero=1 remount_denied=1' || {
    echo "FAIL: unexpected userns dry-run output: $user_out" >&2
    exit 1
}

# Symlink defense inside --save
HOST_VICTIM_DIR=/tmp/host-victim-dir
SYM_SAVE=/tmp/fake-save-sym
rm -rf "$HOST_VICTIM_DIR" "$SYM_SAVE"
mkdir -p "$HOST_VICTIM_DIR" "$SYM_SAVE"
ln -s "$HOST_VICTIM_DIR" "$SYM_SAVE/Saves"
if PATH="$FAKE_BIN:$PATH" \
    GIZLET_RUNNER_ROOT="$RT" \
    GIZLET_RUNTIME_1="$MOCK_RT1" \
    GIZLET_OPENBOR_DRY_RUN=1 \
    "$RT/bin/launch" run --dir="$FAKE_GAME" --entry=mods/sample.pak --save="$SYM_SAVE" 2>/dev/null; then
    echo "FAIL: launch accepted symlinked Saves inside --save" >&2
    exit 1
fi
echo "PASS: crafted --save symlink defense"

# Hard-link defense inside --save on root launch path
if python3 -c '
import os, pathlib, sys
uid_map = pathlib.Path("/proc/self/uid_map").read_text(encoding="utf-8").split()
sys.exit(0 if (os.geteuid() == 0 and uid_map == ["0", "0", "4294967295"]) else 1)
'; then
    HOST_HL_VICTIM=/tmp/host-victim-hardlink
    HL_SAVE=/tmp/fake-save-hardlink
    rm -rf "$HOST_HL_VICTIM" "$HL_SAVE"
    printf 'EXTERNAL_SECRET' > "$HOST_HL_VICTIM"
    chmod 0600 "$HOST_HL_VICTIM"
    mkdir -p "$HL_SAVE"
    ln "$HOST_HL_VICTIM" "$HL_SAVE/external-link"
    if PATH="$FAKE_BIN:$PATH" \
        GIZLET_RUNNER_ROOT="$RT" \
        GIZLET_RUNTIME_1="$MOCK_RT1" \
        GIZLET_OPENBOR_DRY_RUN=1 \
        "$RT/bin/launch" run --dir="$FAKE_GAME" --entry=mods/sample.pak --save="$HL_SAVE" 2>/dev/null; then
        echo "FAIL: launch accepted hard-linked file in --save under root drop_nobody path" >&2
        exit 1
    fi
    hl_owner=$(stat -c '%u:%g' "$HOST_HL_VICTIM")
    [ "$hl_owner" = "0:0" ] || {
        echo "FAIL: hard-link in --save changed external file owner to $hl_owner" >&2
        exit 1
    }
    echo "PASS: crafted --save hard-link ownership defense"
fi

# Verify SIGTERM forwarding & clean exit
PATH="$FAKE_BIN:$PATH" \
GIZLET_RUNNER_ROOT="$RT" \
GIZLET_RUNTIME_1="$MOCK_RT1" \
GIZLET_OPENBOR_DRY_RUN=sleep \
    "$RT/bin/launch" run --dir="$FAKE_GAME" --entry=mods/sample.pak --save="$FAKE_SAVE" > /tmp/sig.log 2>&1 &
sig_pid=$!
for _ in $(seq 1 50); do
    if grep -q 'SLEEPING pid=' /tmp/sig.log 2>/dev/null; then
        break
    fi
    sleep 0.1
done
grep -q 'SLEEPING pid=' /tmp/sig.log || { cat /tmp/sig.log >&2; echo "FAIL: sleep child never started" >&2; exit 1; }
kill -TERM "$sig_pid"
set +e
wait "$sig_pid"
sig_rc=$?
set -e
if [ "$sig_rc" -eq 0 ]; then
    echo "FAIL: expected non-zero exit status after SIGTERM, got 0" >&2
    exit 1
fi

# Verify SIGKILL on outer launcher still terminates namespace init & app child cleanly (no orphans)
KILL_SAVE=/tmp/fake-save-kill
rm -rf "$KILL_SAVE"
mkdir -p "$KILL_SAVE"
PATH="$FAKE_BIN:$PATH" \
GIZLET_RUNNER_ROOT="$RT" \
GIZLET_RUNTIME_1="$MOCK_RT1" \
GIZLET_OPENBOR_DRY_RUN=sleep \
    "$RT/bin/launch" run --dir="$FAKE_GAME" --entry=mods/sample.pak --save="$KILL_SAVE" > /tmp/kill.log 2>&1 &
kill_pid=$!
for _ in $(seq 1 50); do
    if grep -q 'SLEEPING pid=' /tmp/kill.log 2>/dev/null; then
        break
    fi
    sleep 0.1
done
grep -q 'SLEEPING pid=' /tmp/kill.log || { cat /tmp/kill.log >&2; echo "FAIL: kill-test child never started" >&2; exit 1; }
kill -KILL "$kill_pid"
set +e
wait "$kill_pid"
set -e
lock_released=0
for _ in $(seq 1 40); do
    if python3 - "$KILL_SAVE/.sleep.lock" <<'PY'
import fcntl, os, sys
fd = os.open(sys.argv[1], os.O_RDONLY)
try:
    fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    sys.exit(0)
except BlockingIOError:
    sys.exit(1)
finally:
    os.close(fd)
PY
    then
        lock_released=1
        break
    fi
    sleep 0.1
done
if [ "$lock_released" -ne 1 ]; then
    echo "FAIL: namespace init / app child survived outer SIGKILL" >&2
    exit 1
fi

# Verify PipeWire environment variables, SDL_GAMECONTROLLERCONFIG, and /run/pipewire ro bind mount
PW_ENV_SAVE=/tmp/fake-save-pw-env
rm -rf "$PW_ENV_SAVE"
mkdir -p "$PW_ENV_SAVE"
pw_env_out=$(PATH="$FAKE_BIN:$PATH" \
    XDG_RUNTIME_DIR="$STAGE_CHECK" \
    GIZLET_RUNNER_ROOT="$RT" \
    GIZLET_RUNTIME_1="$MOCK_RT1" \
    GIZLET_OPENBOR_DRY_RUN=env \
    "$RT/bin/launch" run --dir="$FAKE_GAME" --entry=mods/sample.pak --save="$PW_ENV_SAVE")
for expected_env in \
    'ENV SDL_VIDEODRIVER=kmsdrm' \
    'ENV SDL_AUDIODRIVER=alsa' \
    'ENV ALSA_CONFIG_DIR=/data/device/runtime/1/share/alsa' \
    'ENV ALSA_CONFIG_PATH=/data/device/runtime/1/share/alsa/alsa.conf' \
    'ENV ALSA_PLUGIN_DIR=/data/device/runtime/1/lib/alsa-lib' \
    'ENV PIPEWIRE_RUNTIME_DIR=/run/pipewire' \
    'ENV PIPEWIRE_CONFIG_DIR=/data/device/runtime/1/share/pipewire' \
    'ENV PIPEWIRE_MODULE_DIR=/data/device/runtime/1/lib/pipewire-0.3' \
    'ENV SPA_PLUGIN_DIR=/data/device/runtime/1/lib/spa-0.2'
do
    printf '%s\n' "$pw_env_out" | grep -Fxq "$expected_env" || {
        echo "FAIL: missing '$expected_env' in child_env:" >&2
        printf '%s\n' "$pw_env_out" >&2
        exit 1
    }
done
printf '%s\n' "$pw_env_out" | grep -q 'ENV SDL_GAMECONTROLLERCONFIG=030081b85e0400008e02000010010000,Microsoft X-Box 360 pad,a:b1,b:b0,x:b2,y:b3,leftshoulder:b5,rightshoulder:b4,' || {
    echo "FAIL: missing/unexpected canonical Xbox 360 SDL_GAMECONTROLLERCONFIG in child_env:" >&2
    printf '%s\n' "$pw_env_out" >&2
    exit 1
}
if printf '%s\n' "$pw_env_out" | grep -q 'r36s_Gamepad'; then
    echo "FAIL: unexpected legacy r36s_Gamepad in child_env:" >&2
    printf '%s\n' "$pw_env_out" >&2
    exit 1
fi

if [ ! -e /run/pipewire ]; then
    printf '%s\n' "$pw_env_out" | grep -Fxq 'PW_DIR=0' || {
        echo "FAIL: expected PW_DIR=0 when host lacks /run/pipewire" >&2
        exit 1
    }
    if mkdir -p /run/pipewire 2>/dev/null; then
        CREATED_PW_DIR=1
        python3 - <<'PY'
import os, pathlib, socket
os.chmod("/run/pipewire", 0o755)
sock_path = "/run/pipewire/pipewire-0"
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.bind(sock_path)
s.close()
os.chmod(sock_path, 0o660)
uid_map = pathlib.Path("/proc/self/uid_map").read_text(encoding="utf-8").split()
if os.geteuid() == 0 and uid_map == ["0", "0", "4294967295"]:
    os.chown(sock_path, 0, 29)
PY
        pw_present_out=$(PATH="$FAKE_BIN:$PATH" \
            XDG_RUNTIME_DIR="$STAGE_CHECK" \
            GIZLET_RUNNER_ROOT="$RT" \
            GIZLET_RUNTIME_1="$MOCK_RT1" \
            GIZLET_OPENBOR_DRY_RUN=env \
            "$RT/bin/launch" run --dir="$FAKE_GAME" --entry=mods/sample.pak --save="$PW_ENV_SAVE")
        printf '%s\n' "$pw_present_out" | grep -Fxq 'PW_DIR=1' || { echo "FAIL: expected PW_DIR=1" >&2; exit 1; }
        printf '%s\n' "$pw_present_out" | grep -Fxq 'PW_SOCK=1' || { echo "FAIL: expected PW_SOCK=1" >&2; exit 1; }
        printf '%s\n' "$pw_present_out" | grep -Fxq 'PW_RO_FLAGS=1' || {
            echo "FAIL: expected PW_RO_FLAGS=1 (ro,nosuid,nodev,noexec):" >&2
            printf '%s\n' "$pw_present_out" >&2
            exit 1
        }
        if python3 -c 'import os, pathlib, sys; sys.exit(0 if (os.geteuid() == 0 and pathlib.Path("/proc/self/uid_map").read_text().split() == ["0", "0", "4294967295"]) else 1)'; then
            pw_groups=$(printf '%s\n' "$pw_present_out" | awk -F= '$1 == "GROUPS" { print $2 }')
            case ",$pw_groups," in
                *,29,*) ;;
                *) echo "FAIL: drop_nobody groups missing pipewire socket gid 29 (got: $pw_groups)" >&2; exit 1 ;;
            esac
        fi
        rm -rf /run/pipewire
        CREATED_PW_DIR=0
    fi
fi
echo "PASS: PipeWire env vars, SDL_GAMECONTROLLERCONFIG, optional /run/pipewire ro bind mount, and socket group forwarding"

# Verify real ALSA snd_pcm_open resolves external PCM plugins via ALSA_PLUGIN_DIR from Runtime 1.
mkdir -p "$MOCK_RT1/lib/alsa-lib"
cat <<'EOF' > /tmp/giztest_pcm.c
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <alsa/asoundlib.h>
#include <alsa/pcm_external.h>

SND_PCM_PLUGIN_DEFINE_FUNC(giztest) {
    (void)pcmp; (void)name; (void)root; (void)conf; (void)stream; (void)mode;
    const char *marker = getenv("GIZTEST_ALSA_MARKER");
    if (marker && marker[0]) {
        FILE *f = fopen(marker, "w");
        if (f) {
            fputs("loaded_from_rt1_alsa_plugin_dir\n", f);
            fclose(f);
        }
    }
    return -ENODEV;
}
SND_PCM_PLUGIN_SYMBOL(giztest);
EOF
gcc -shared -fPIC -DPIC -O2 /tmp/giztest_pcm.c -lasound -o "$MOCK_RT1/lib/alsa-lib/libasound_module_pcm_giztest.so"

cat <<'EOF' > /tmp/alsa_probe.c
#include <alsa/asoundlib.h>
int main(void) {
    snd_pcm_t *pcm = NULL;
    (void)snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);
    if (pcm) {
        snd_pcm_close(pcm);
    }
    return 0;
}
EOF
gcc -O2 /tmp/alsa_probe.c -lasound -o /tmp/alsa_probe

cat <<'EOF' > "$MOCK_RT1/share/alsa/alsa.conf"
pcm.default {
    type giztest
}
EOF

ALSA_MARKER=/tmp/alsa-plugin-marker
rm -f "$ALSA_MARKER"
# Negative control: pointing ALSA_PLUGIN_DIR at an empty directory must NOT load the plugin.
env -i \
    ALSA_CONFIG_DIR="$MOCK_RT1/share/alsa" \
    ALSA_CONFIG_PATH="$MOCK_RT1/share/alsa/alsa.conf" \
    ALSA_PLUGIN_DIR=/nonexistent-alsa-plugins \
    GIZTEST_ALSA_MARKER="$ALSA_MARKER" \
    "$MOCK_RT1/lib/ld-linux-aarch64.so.1" --inhibit-cache --library-path "$MOCK_RT1/lib" \
    /tmp/alsa_probe 2>/dev/null || true
if [ -f "$ALSA_MARKER" ]; then
    echo "FAIL: ALSA plugin unexpectedly loaded with invalid ALSA_PLUGIN_DIR" >&2
    exit 1
fi

# With ALSA_PLUGIN_DIR exported by bin/launch (remapped to MOCK_RT1), libasound MUST load the plugin.
alsa_plugin_rel=$(printf '%s\n' "$pw_env_out" | awk -F= '$1 == "ENV ALSA_PLUGIN_DIR" { print $2 }')
alsa_plugin_dir="${alsa_plugin_rel/\/data\/device\/runtime\/1/$MOCK_RT1}"
env -i \
    ALSA_CONFIG_DIR="$MOCK_RT1/share/alsa" \
    ALSA_CONFIG_PATH="$MOCK_RT1/share/alsa/alsa.conf" \
    ALSA_PLUGIN_DIR="$alsa_plugin_dir" \
    GIZTEST_ALSA_MARKER="$ALSA_MARKER" \
    "$MOCK_RT1/lib/ld-linux-aarch64.so.1" --inhibit-cache --library-path "$MOCK_RT1/lib" \
    /tmp/alsa_probe 2>/tmp/alsa_probe.err || true
grep -Fxq 'loaded_from_rt1_alsa_plugin_dir' "$ALSA_MARKER" || {
    cat /tmp/alsa_probe.err >&2 || true
    echo "FAIL: ALSA snd_pcm_open did not load plugin via ALSA_PLUGIN_DIR=$alsa_plugin_dir" >&2
    exit 1
}
echo "PASS: ALSA snd_pcm_open loads external PCM plugin via ALSA_PLUGIN_DIR ($alsa_plugin_rel)"

for bad_entry in '../etc/passwd' '/etc/passwd' 'mods/../secret.pak' 'mods\sample.pak'; do
    if "$RT/bin/launch" run --dir="$FAKE_GAME" --entry="$bad_entry" --save="$FAKE_SAVE" 2>/dev/null; then
        echo "FAIL: accepted invalid --entry '$bad_entry'" >&2
        exit 1
    fi
done

echo "ALL SMOKE TESTS PASSED"
