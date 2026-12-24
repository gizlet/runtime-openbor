#!/usr/bin/env python3
"""Resolve exact Debian source package metadata into packages.lock.json.

Covers every Debian binary package shipped inside runtime.sqfs or statically
linked into bin/launch or OpenBOR (`libc6`, `libc6-dev`, `libvorbis-dev`,
`libvpx-dev`).
"""

import argparse
import json
import lzma
from pathlib import Path
from urllib.request import urlopen

REDISTRIBUTED_BINARIES = (
    "libc6",
    "libc6-dev",
    "libvorbis-dev",
    "libvpx-dev",
)


def parse_paragraphs(text: str):
    for paragraph in text.split("\n\n"):
        rec: dict[str, str] = {}
        key = None
        for line in paragraph.splitlines():
            if line[:1] in (" ", "\t") and key is not None:
                rec[key] += "\n" + line.strip()
            elif ":" in line:
                key, val = line.split(":", 1)
                rec[key] = val.strip()
        if rec:
            yield rec


def fetch(url: str) -> bytes:
    with urlopen(url, timeout=120) as resp:
        return resp.read()


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument(
        "--lock",
        default="third_party/debian/packages.lock.json",
        type=Path,
    )
    args = ap.parse_args()

    lock = json.loads(args.lock.read_text(encoding="utf-8"))
    snapshot = lock["snapshot"]
    suite = lock["suite"]
    arch = lock["architecture"]
    base = f"https://snapshot.debian.org/archive/debian/{snapshot}/dists/{suite}/main/"

    locked_bins = {p["name"]: p["version"] for p in lock["packages"]}
    target_bins = {name: locked_bins[name] for name in REDISTRIBUTED_BINARIES}

    bin_index = parse_paragraphs(
        lzma.decompress(fetch(f"{base}binary-{arch}/Packages.xz")).decode("utf-8")
    )
    bin_to_src: dict[tuple[str, str], list[str]] = {}
    matched = set()
    for entry in bin_index:
        pkg = entry.get("Package", "")
        ver = entry.get("Version", "")
        if target_bins.get(pkg) != ver:
            continue
        matched.add(pkg)
        src_name, _, override = entry.get("Source", pkg).partition(" ")
        src_ver = override.strip("()") or ver
        bin_to_src.setdefault((src_name, src_ver), []).append(pkg)

    missing = set(target_bins) - matched
    if missing:
        raise SystemExit(f"Missing binary packages in Packages.xz: {sorted(missing)}")

    src_index = parse_paragraphs(
        lzma.decompress(fetch(f"{base}source/Sources.xz")).decode("utf-8")
    )
    sources = []
    remaining = set(bin_to_src)
    for entry in src_index:
        key = (entry.get("Package", ""), entry.get("Version", ""))
        if key not in remaining:
            continue
        remaining.remove(key)
        directory = entry["Directory"]
        files = []
        for line in entry["Checksums-Sha256"].splitlines():
            line = line.strip()
            if not line:
                continue
            sha256, size_str, filename = line.split()
            files.append(
                {
                    "name": filename,
                    "path": f"{directory}/{filename}",
                    "sha256": sha256,
                    "size": int(size_str),
                }
            )
        sources.append(
            {
                "binary_packages": sorted(bin_to_src[key]),
                "files": sorted(files, key=lambda f: f["name"]),
                "source": key[0],
                "version": key[1],
            }
        )

    if remaining:
        raise SystemExit(f"Missing source packages in Sources.xz: {sorted(remaining)}")

    lock["sources"] = sorted(sources, key=lambda s: s["source"])
    args.lock.write_text(json.dumps(lock, indent=1, sort_keys=True) + "\n", encoding="utf-8")
    print(f"Updated {args.lock} with {len(lock['sources'])} source package entries.")


if __name__ == "__main__":
    main()
