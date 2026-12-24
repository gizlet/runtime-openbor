#!/usr/bin/env python3
"""Verify manifest.py, pack.py (ZIP .gzl), sources.py, gizlet.toml schema, and Debian source lock."""

import hashlib
import json
import stat
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path

ALLOWED_TOML_FIELDS = {
    "id", "name", "names", "version", "description", "descriptions", "kind",
    "category", "subcategories", "tags", "color", "license", "runtime",
    "publish", "web_play", "links", "icon", "cover", "pattern", "screenshots",
    "about", "controls", "packages", "hosted", "background", "platform",
}
ALLOWED_LINK_KEYS = {
    "website", "x", "bluesky", "mastodon", "youtube", "twitch", "discord",
    "bilibili", "weibo", "xiaohongshu", "itch", "steam", "patreon", "kofi", "afdian",
}


def main() -> None:
    repo = Path(__file__).resolve().parent.parent
    sys.path.insert(0, str(repo / "scripts"))
    from manifest import load_toml

    toml_data = load_toml(repo / "gizlet.toml")
    extra_fields = set(toml_data) - ALLOWED_TOML_FIELDS
    assert not extra_fields, f"Unsupported gizlet.toml fields: {sorted(extra_fields)}"
    extra_links = set(toml_data.get("links", {})) - ALLOWED_LINK_KEYS
    assert not extra_links, f"Unsupported gizlet.toml links keys: {sorted(extra_links)}"

    expected_version = toml_data["version"]
    assert expected_version, toml_data

    lock = json.loads((repo / "third_party" / "debian" / "packages.lock.json").read_text(encoding="utf-8"))
    covered_bins = {
        pkg
        for src in lock.get("sources", [])
        for pkg in src.get("binary_packages", [])
    }
    assert covered_bins == {"libc6", "libc6-dev", "libvorbis-dev", "libvpx-dev"}, covered_bins
    for src in lock["sources"]:
        assert src["files"], f"Empty file list for source {src['source']}"
        for f in src["files"]:
            assert len(f["sha256"]) == 64, f

    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        manifest_path = tmp / "manifest.json"
        subprocess.run(
            [
                sys.executable,
                str(repo / "scripts" / "manifest.py"),
                "--toml",
                str(repo / "gizlet.toml"),
                "--target",
                "aarch64-unknown-linux-gnu",
                "--tier",
                "lite",
                "-o",
                str(manifest_path),
            ],
            check=True,
        )
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        assert manifest["schema"] == 3, manifest
        assert manifest["kind"] == "runtime", manifest
        assert manifest["runtime"] == 1, manifest
        assert manifest["id"] == "io.gizlet.runtime-openbor", manifest
        assert manifest["version"] == expected_version, manifest
        assert manifest["rootfs"] == "runtime.sqfs", manifest
        assert manifest["entry"] == "bin/launch", manifest
        assert manifest["names"]["zh-CN"] == "OpenBOR 运行时", manifest["names"]

        fake_launch = tmp / "launch"
        fake_launch.write_bytes(b"\x7fELF\x02\x01\x01" + b"\x00" * 9 + b"\x02\x00\xb7\x00" + b"\x00" * 44)
        fake_rootfs = tmp / "runtime.sqfs"
        fake_rootfs.write_bytes(b"hsqs" + b"\x00" * 64)
        fake_notice = tmp / "NOTICE.md"
        fake_notice.write_text("# Notice\n", encoding="utf-8")
        gzl_path = tmp / "pkg.gzl"

        subprocess.run(
            [
                sys.executable,
                str(repo / "scripts" / "pack.py"),
                "--manifest",
                str(manifest_path),
                "--launch",
                str(fake_launch),
                "--rootfs",
                str(fake_rootfs),
                "--notice",
                str(fake_notice),
                "-o",
                str(gzl_path),
            ],
            check=True,
        )

        with zipfile.ZipFile(gzl_path, "r") as zf:
            infos = {info.filename: info for info in zf.infolist()}
            for info in infos.values():
                assert info.compress_type in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED), info
                assert info.file_size < 0xFFFFFFFF and info.compress_size < 0xFFFFFFFF, info
                mode = (info.external_attr >> 16) & 0xFFFF
                assert stat.S_ISREG(mode) and not stat.S_ISLNK(mode), f"Non-regular file mode in .gzl: {info.filename} ({oct(mode)})"
            for req in ("manifest.json", "bin/launch", "runtime.sqfs", "NOTICE.md", "CHECKSUMS"):
                assert req in infos, f"Missing {req} in .gzl"
            launch_mode = (infos["bin/launch"].external_attr >> 16) & 0xFFFF
            assert (launch_mode & 0o111) != 0, "bin/launch must be executable in zip external_attr"
            checksums_txt = zf.read("CHECKSUMS").decode("utf-8")
            for line in checksums_txt.strip().splitlines():
                digest, rel = line.split("  ", 1)
                actual = hashlib.sha256(zf.read(rel)).hexdigest()
                assert digest == actual, f"Checksum mismatch for {rel}: {digest} != {actual}"

        fake_up = tmp / "openbor-541e59c5.tar.gz"
        fake_up.write_bytes(b"upstream")
        fake_deb = tmp / "glibc_2.43-8.dsc"
        fake_deb.write_bytes(b"dsc")
        fake_relink = tmp / "launch-relink.tar"
        fake_relink.write_bytes(b"relink")
        src_tar = tmp / "source.tar"
        prefix = f"io.gizlet.runtime-openbor-{expected_version}"

        subprocess.run(
            [
                sys.executable,
                str(repo / "scripts" / "sources.py"),
                "--repo-root",
                str(repo),
                "--prefix",
                prefix,
                "--notice",
                str(fake_notice),
                "--upstream",
                str(fake_up),
                "--debian-source",
                str(fake_deb),
                "--relink",
                str(fake_relink),
                "-o",
                str(src_tar),
            ],
            check=True,
        )
        with tarfile.open(src_tar, "r") as tf:
            names = {m.name for m in tf.getmembers()}
            for req in (
                f"{prefix}/repo/gizlet.toml",
                f"{prefix}/NOTICE.md",
                f"{prefix}/upstream/openbor-541e59c5.tar.gz",
                f"{prefix}/debian-source/glibc_2.43-8.dsc",
                f"{prefix}/relink/launch-relink.tar",
            ):
                assert req in names, f"Missing {req} in source.tar"

    print("package_test.py: ALL PASSED")


if __name__ == "__main__":
    main()
