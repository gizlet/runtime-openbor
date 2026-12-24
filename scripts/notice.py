#!/usr/bin/env python3
"""Generate combined compliance NOTICE.md for dist/sources/ and .gzl."""

import argparse
import io
import json
import tarfile
from pathlib import Path


def _read_deb_copyright(deb_path: Path, pkg_name: str) -> str:
    raw = deb_path.read_bytes()
    if not raw.startswith(b"!<arch>\n"):
        raise ValueError(f"Not an ar archive: {deb_path}")
    pos = 8
    while pos + 60 <= len(raw):
        hdr = raw[pos : pos + 60]
        pos += 60
        name = hdr[:16].decode("ascii", errors="replace").rstrip(" /")
        size = int(hdr[48:58].decode("ascii").strip())
        data = raw[pos : pos + size]
        pos += size + (size % 2)
        if name.startswith("data.tar"):
            with tarfile.open(fileobj=io.BytesIO(data), mode="r:*") as tf:
                suffix = f"usr/share/doc/{pkg_name}/copyright"
                for member in tf.getmembers():
                    if member.isfile() and member.name.lstrip("./").endswith(suffix):
                        f = tf.extractfile(member)
                        if f is not None:
                            return f.read().decode("utf-8", errors="replace").strip()
    raise FileNotFoundError(f"copyright for {pkg_name} not found in {deb_path}")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--base-notice", default="NOTICE.md", type=Path)
    ap.add_argument("--openbor-copyright", required=True, type=Path)
    ap.add_argument("--debian-lock", default="third_party/debian/packages.lock.json", type=Path)
    ap.add_argument("--libc6-deb", type=Path, default=None)
    ap.add_argument("--libvorbis-deb", type=Path, default=None)
    ap.add_argument("--libvpx-deb", type=Path, default=None)
    ap.add_argument("-o", "--output", required=True, type=Path)
    args = ap.parse_args()

    sections = [args.base_notice.read_text(encoding="utf-8").strip()]

    lock = json.loads(args.debian_lock.read_text(encoding="utf-8"))
    deb_versions = {p["name"]: p["version"] for p in lock.get("packages", [])}
    src_entries = {
        pkg: s
        for s in lock.get("sources", [])
        for pkg in s.get("binary_packages", [])
    }
    deb_lines = []
    for name in ("libc6", "libc6-dev", "libvorbis-dev", "libvpx-dev"):
        src = src_entries.get(name)
        src_note = f" (source: `{src['source']} {src['version']}`)" if src else ""
        deb_lines.append(f"- `{name}` (`{deb_versions.get(name, 'unknown')}`){src_note}")
    sections.append(
        "## Bundled & Statically Linked Debian `forky` Packages (`"
        + lock.get("snapshot", "")
        + "`)\n\n"
        + "\n".join(deb_lines)
    )

    if args.libc6_deb is not None:
        sections.append(
            "## Debian glibc (`libc6`) License\n\n```text\n"
            + _read_deb_copyright(args.libc6_deb, "libc6")
            + "\n```"
        )
    if args.libvorbis_deb is not None:
        sections.append(
            "## Debian libvorbis (`libvorbis-dev`) License\n\n```text\n"
            + _read_deb_copyright(args.libvorbis_deb, "libvorbis-dev")
            + "\n```"
        )
    if args.libvpx_deb is not None:
        sections.append(
            "## Debian libvpx (`libvpx-dev`) License\n\n```text\n"
            + _read_deb_copyright(args.libvpx_deb, "libvpx-dev")
            + "\n```"
        )

    sections.append(
        "## OpenBOR 4.0 License\n\n```text\n"
        + args.openbor_copyright.read_text(encoding="utf-8", errors="replace").strip()
        + "\n```"
    )

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text("\n\n---\n\n".join(sections) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
