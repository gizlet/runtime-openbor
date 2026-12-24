# runtime-openbor

`io.gizlet.runtime-openbor`: Shared OpenBOR 4.0 native ARM64 SDL2 beat-em-up engine runtime for Gizlet OS (`openbor`).

## Architecture

- **`gizlet.toml`**: Schema 3 `kind = "runtime"` manifest (`id = "io.gizlet.runtime-openbor"`, `runtime = 1`, `entry = "bin/launch"`, `rootfs = "runtime.sqfs"`, `target = "aarch64-unknown-linux-gnu"`, `tier = "lite"`).
- **`MODULE.bazel` & `third_party/debian/`**: Pins `@gizlet_os` (`d5a50933b374918d328e13f5604b514b26dc565f`), upstream `DCurrent/openbor` (`541e59c5525b22f706c2d0260831fe07b7ab8b2e`), and Debian `forky` (`20261208T000000Z`) arm64 binary + source lockfile (`glibc`, `libvorbis`, `libvpx`).
- **`patches/gizlet_openbor.patch`**:
  - Fixes deterministic non-interactive `engine/version.sh` and CMake out-of-tree build / static `libvorbisfile.a` + `libvpx.a` linkage.
  - Adds `--version` / `--help` and bounds-checked CLI `.pak` handling in `engine/sdl/sdlport.c`.
  - Sets KMSDRM handheld defaults (`fullscreen = 1`, `usegl = 0`) in `engine/openbor.c`.
  - Adds `SDL_GameController` fallback bindings in `engine/sdl/video.c` and `engine/sdl/control.c` (honoring `SDL_GAMECONTROLLERCONFIG` while never binding `SDL_CONTROLLER_BUTTON_GUIDE` / `Fn`).
- **`app/`**: Static C11 launcher (`launch.c`) + workspace/input helper (`openbor_cfg.c` / `openbor_cfg.h` + `openbor_cfg_test.c`). Isolates OpenBOR in `/save/work` with `Saves`/`ScreenShots`/`Logs` symlinked into `/save/` and only `/game/<entry>` exposed under `/save/work/Paks/`.
- **`runtime/`**: Hermetic Bazel `krun_action` rules (`defs.bzl`, `build_openbor.sh`, `build_runtime.sh`) producing stripped ARM64 `OpenBOR`, `test_spriteq_sort`, and zstd `runtime.sqfs`.
- **`tests/`**: `smoke_test.sh` (VM verification of zero duplicate Runtime 1 libs, zero absolute symlinks, strict Runtime 1 dynamic resolution via `ld-linux-aarch64.so.1 --list`, QEMU Cortex-A35 execution, UID 20001 + `NoNewPrivs=1` container isolation, symlink/hard-link defenses, PipeWire bind mount & env vars, SIGTERM/SIGKILL cleanup) and `package_test.py`.
- **`scripts/`**: `dev.sh` (`build|test|package|all`), `ci.sh` (runs `dev.sh all` plus real host UID 20001 + loop-mounted `runtime.sqfs` verification on ARM64 Linux), `manifest.py`, `notice.py`, `pack.py`, `sources.py`.

## Invariants

- Schema 3 `kind = "runtime"` package (`runtime = 1`, `entry = "bin/launch"`, `rootfs = "runtime.sqfs"`).
- Reuse Runtime 1 (`libc6`, `ld-linux-aarch64.so.1`, `libstdc++`, `libgcc_s`, Mesa/EGL/GLES/GL/GBM/DRM/LLVM, ALSA, PipeWire, SDL2, udev, zlib, zstd, FLAC, FreeType, libpng16, libogg, libvorbis, gconv); never duplicate them or embed absolute symlinks in `runtime.sqfs`.
- Run unprivileged (UID 20001+, `NoNewPrivs=1`, no `/dev/uinput`), keep `/game` strictly read-only, isolate all writable state under `--save`, bind `/run/pipewire` read-only when present, and export PipeWire env vars.
- Build reproducibly through Bazel (`@gizlet_os`, `debian_rootfs`, `krun_action`) against Debian `forky` snapshot `20261208T000000Z`.
- Never commit copyrighted `.pak` files, ROMs, BIOS files, or credentials. Always ship `NOTICE.md` and `dist/sources/*-source.tar`.

## Verification

```sh
./scripts/dev.sh all
```
