# runtime-openbor

`io.gizlet.runtime-openbor`: Shared OpenBOR 4.0 native ARM64 SDL2 beat-em-up engine runtime for Gizlet OS (`openbor`).

## Overview

- **Upstream engine**: [`DCurrent/openbor`](https://github.com/DCurrent/openbor) pinned at commit `541e59c5525b22f706c2d0260831fe07b7ab8b2e` (OpenBOR 4.0, BSD-3-Clause).
- **Graphics & Audio**: Native ARM64 SDL2 KMSDRM + OpenGL ES 2 renderer (`SDL_VIDEODRIVER=kmsdrm`, `SDL_AUDIODRIVER=alsa`, PipeWire-routed through Gizlet OS Runtime 1). Desktop OpenGL (`USE_OPENGL`, `USE_LOADGL`) is disabled so rendering runs cleanly on KMSDRM/GLES2 handhelds with zero X11/Wayland dependencies.
- **Runtime 1 Reuse**: Dynamically links strictly against Gizlet OS Runtime 1 (`libSDL2-2.0.so.0`, `libpng16.so.16`, `libz.so.1`, `libvorbis.so.0`, `libogg.so.0`, `libm.so.6`, `libc.so.6`). `libvorbisfile.a` and `libvpx.a` (for Ogg Vorbis & WebM video cutscenes, absent from Runtime 1) are statically linked from the pinned Debian `forky` sysroot with corresponding source packages archived in `dist/sources/*-source.tar`.
- **Unprivileged Sandbox & Save Isolation (`bin/launch`)**:
  - Static C11 launcher entering private PID/mount (and user) namespaces with `pivot_root` and `NoNewPrivs=1` (supports UID 20001+ unprivileged execution on Gizlet OS).
  - Mounts `--dir` read-only at `/game` and `--save` read-write at `/save`.
  - Isolates OpenBOR's working directory at `/save/work` with relative symlinks `Saves -> ../Saves`, `ScreenShots -> ../ScreenShots`, `Logs -> ../Logs`, and exposes only `/game/<entry>` under `/save/work/Paks/`.
  - Resolves handheld input via `gizlet input resolve --sh` into `SDL_GAMECONTROLLERCONFIG`, preserving `Fn` (Guide) strictly for Gizlet OS.
  - Binds `/run/pipewire` read-only when present and exports PipeWire + ALSA + Mesa/EGL environment variables.

## Runner Contract

```sh
bin/launch run --dir=<app_or_payload_dir> --entry=<relpath_to_pak_or_dir> --save=<save_dir> [-- <openbor args...>]
bin/launch --help | --version
```

## Build, Test, and Package

All builds run hermetically via Bazel (`@gizlet_os` `krun_action`) on Apple Silicon macOS and ARM64 Linux against Debian `forky` snapshot `20261208T000000Z`:

```sh
./scripts/dev.sh build    # Build static bin/launch, OpenBOR, and runtime.sqfs
./scripts/dev.sh test     # Run C unit tests, ARM64 VM smoke tests, and package_test.py
./scripts/dev.sh package  # Produce dist/io.gizlet.runtime-openbor-*.gzl + dist/sources/*
./scripts/dev.sh all      # Test, build, and package
```

## License & Compliance

- OpenBOR 4.0: `BSD-3-Clause`
- `bin/launch`: `MIT` (statically linked with Debian `forky` `glibc` `LGPL-2.1-or-later`; relocatable `.o` files and `relink.sh` are shipped in `dist/sources/*-source.tar`)
- Statically linked `libvorbisfile.a` & `libvpx.a`: `BSD-3-Clause` (exact Debian source packages included in `dist/sources/*-source.tar`)
- Never commit or bundle copyrighted `.pak` games, ROMs, BIOS files, or credentials.
