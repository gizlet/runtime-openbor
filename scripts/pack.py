#!/usr/bin/env python3
"""Pack manifest.json, bin/launch, runtime.sqfs, NOTICE.md, and CHECKSUMS into a deterministic ZIP .gzl."""

import argparse
import hashlib
import json
import os
import stat
import time
import zipfile
from pathlib import Path

SOURCE_DATE_EPOCH = int(os.environ.get("SOURCE_DATE_EPOCH", "1704067200"))


def _zip_info(arcname: str, mode: int, date_time: tuple[int, int, int, int, int, int]) -> zipfile.ZipInfo:
    info = zipfile.ZipInfo(filename=arcname, date_time=date_time)
    info.compress_type = zipfile.ZIP_STORED
    info.create_system = 3  # Unix mode bits so gizlet.io Store validates S_IFREG & executable permissions
    info.external_attr = (stat.S_IFREG | mode) << 16
    return info


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--manifest", required=True, type=Path)
    ap.add_argument("--launch", required=True, type=Path)
    ap.add_argument("--rootfs", required=True, type=Path)
    ap.add_argument("--notice", required=True, type=Path)
    ap.add_argument("-o", "--output", required=True, type=Path)
    args = ap.parse_args()

    manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
    entry_path = manifest["entry"].lstrip("/")
    rootfs_path = manifest["rootfs"].lstrip("/")

    files = [
        ("NOTICE.md", args.notice.read_bytes(), 0o644),
        (entry_path, args.launch.read_bytes(), 0o755),
        ("manifest.json", args.manifest.read_bytes(), 0o644),
        (rootfs_path, args.rootfs.read_bytes(), 0o644),
    ]
    files.sort(key=lambda item: item[0])

    checksum_lines = [
        f"{hashlib.sha256(content).hexdigest()}  {rel}"
        for rel, content, _ in files
    ]
    checksums_bytes = ("\n".join(checksum_lines) + "\n").encode("utf-8")

    tm = time.gmtime(SOURCE_DATE_EPOCH)
    date_time = (tm.tm_year, tm.tm_mon, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec)

    args.output.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = args.output.with_suffix(args.output.suffix + ".tmp")

    with zipfile.ZipFile(tmp_out, "w", compression=zipfile.ZIP_STORED, allowZip64=False) as zf:
        for rel, content, mode in sorted(files + [("CHECKSUMS", checksums_bytes, 0o644)], key=lambda x: x[0]):
            zf.writestr(_zip_info(rel, mode, date_time), content)

    tmp_out.replace(args.output)
    print(f"Packed {args.output} ({args.output.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
