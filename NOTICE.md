# Third-Party Notices

This package distributes **io.gizlet.runtime-openbor** (`OpenBOR Runtime`), a
standalone native ARM64 SDL2 OpenBOR 4.0 beat-em-up engine runtime for Gizlet OS.

Corresponding source code (including build recipes, patches, upstream archives,
Debian source packages, and static launcher relink materials) is published
alongside each release as `io.gizlet.runtime-openbor-<version>-source.tar`.

## Components

### OpenBOR 4.0
- Upstream: <https://github.com/DCurrent/openbor> (commit `541e59c5525b22f706c2d0260831fe07b7ab8b2e`)
- License: BSD 3-Clause License (`BSD-3-Clause`)
- Full license text is included in the upstream source archive (`LICENSE`) and
  embedded under `/usr/share/doc/openbor/copyright`.

### libvorbisfile (statically linked from Debian `forky` `libvorbis-dev`)
- Upstream: Xiph.Org Foundation (`libvorbis`)
- License: BSD 3-Clause License (`BSD-3-Clause`)
- Statically linked into `OpenBOR` because Gizlet OS Runtime 1 ships
  `libvorbis.so.0` and `libogg.so.0` without `libvorbisfile.so.3`.

### libvpx (statically linked from Debian `forky` `libvpx-dev`)
- Upstream: WebM Project (`libvpx`)
- License: BSD 3-Clause License (`BSD-3-Clause`)
- Statically linked into `OpenBOR` for WebM video playback without shipping
  extra shared libraries outside Runtime 1.

### Gizlet Runtime Launcher (`bin/launch`)
- Repository: <https://github.com/gizlet/runtime-openbor>
- License: MIT
- Statically linked against Debian `forky` `glibc` (`libc6-dev`, `LGPL-2.1-or-later`).
  Relocatable object files (`launch.o`, `openbor_cfg.o`), full C sources, and
  `relink.sh` are shipped under `relink/launch-relink.tar` inside the source
  archive alongside the exact Debian `glibc` source package so `bin/launch` can
  be relinked against modified `glibc` builds.

SDL2, Mesa (EGL/GLES/GBM/DRM), ALSA, PipeWire, libpng16, libogg, libvorbis,
FreeType, zlib, and zstd are supplied by Gizlet OS Runtime 1. Their notices are
installed with the system runtime.

### Debian `forky` (`20261208T000000Z`) Statically Linked Packages
- `libc6` / `libc6-dev` (`LGPL-2.1-or-later`) — source package `glibc` (statically linked into `bin/launch`)
- `libvorbis-dev` (`BSD-3-Clause`) — source package `libvorbis` (`libvorbisfile.a` statically linked into `OpenBOR`)
- `libvpx-dev` (`BSD-3-Clause`) — source package `libvpx` (`libvpx.a` statically linked into `OpenBOR`)
- The exact Debian `.dsc`, `.orig.*`, and `.debian.tar.*` source files are
  included under `debian-source/` inside `io.gizlet.runtime-openbor-<version>-source.tar`.
- Per-package runtime copyright files are preserved under `/usr/share/doc/*/copyright`
  inside `runtime.sqfs` and aggregated into the release `NOTICE.md`.
