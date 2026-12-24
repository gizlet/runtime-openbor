#!/usr/bin/env python3
"""Bundle corresponding source archive (repo, upstream, Debian sources, static relink materials)."""

import argparse
import os
import subprocess
import tarfile
from pathlib import Path

SOURCE_DATE_EPOCH = int(os.environ.get("SOURCE_DATE_EPOCH", "1704067200"))


def _repo_files(repo_root: Path) -> list[Path]:
    res = subprocess.run(
        ["git", "-C", str(repo_root), "ls-files", "--cached", "--others", "--exclude-standard"],
        check=True,
        capture_output=True,
        text=True,
    )
    paths = []
    for line in res.stdout.splitlines():
        line = line.strip()
        if not line:
            continue
        p = repo_root / line
        if p.is_file():
            paths.append(Path(line))
    return sorted(paths)


def _norm_filter(tarinfo: tarfile.TarInfo) -> tarfile.TarInfo:
    tarinfo.uid = 0
    tarinfo.gid = 0
    tarinfo.uname = "root"
    tarinfo.gname = "root"
    tarinfo.mtime = SOURCE_DATE_EPOCH
    return tarinfo


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo-root", default=".", type=Path)
    ap.add_argument("--prefix", required=True)
    ap.add_argument("--notice", required=True, type=Path)
    ap.add_argument("--upstream", action="append", default=[], type=Path)
    ap.add_argument("--debian-source", action="append", default=[], type=Path)
    ap.add_argument("--relink", action="append", default=[], type=Path)
    ap.add_argument("-o", "--output", required=True, type=Path)
    args = ap.parse_args()

    repo_root = args.repo_root.resolve()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = args.output.with_suffix(args.output.suffix + ".tmp")

    with tarfile.open(tmp_out, "w", format=tarfile.GNU_FORMAT) as tf:
        for rel in _repo_files(repo_root):
            tf.add(
                repo_root / rel,
                arcname=f"{args.prefix}/repo/{rel.as_posix()}",
                filter=_norm_filter,
            )
        tf.add(
            args.notice,
            arcname=f"{args.prefix}/NOTICE.md",
            filter=_norm_filter,
        )
        for archive in sorted(args.upstream, key=lambda p: p.name):
            tf.add(
                archive,
                arcname=f"{args.prefix}/upstream/{archive.name}",
                filter=_norm_filter,
            )
        for deb_src in sorted(args.debian_source, key=lambda p: p.name):
            tf.add(
                deb_src,
                arcname=f"{args.prefix}/debian-source/{deb_src.name}",
                filter=_norm_filter,
            )
        for relink_item in sorted(args.relink, key=lambda p: p.name):
            tf.add(
                relink_item,
                arcname=f"{args.prefix}/relink/{relink_item.name}",
                filter=_norm_filter,
            )

    tmp_out.replace(args.output)
    print(f"Wrote corresponding source archive {args.output} ({args.output.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
