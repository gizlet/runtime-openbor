#!/usr/bin/env python3
"""Emit a Schema 3 manifest.json for a package target/tier from gizlet.toml."""

import argparse
import json
import re
from pathlib import Path


def _parse_value(raw: str):
    raw = raw.strip()
    if raw.startswith('"') and raw.endswith('"'):
        return json.loads(raw)
    if raw.startswith("'") and raw.endswith("'"):
        return raw[1:-1]
    if raw in ("true", "false"):
        return raw == "true"
    if re.fullmatch(r"-?[0-9]+", raw):
        return int(raw)
    raise ValueError(f"Unsupported TOML value: {raw}")


def _strip_comment(line: str) -> str:
    in_dq = False
    in_sq = False
    escaped = False
    for idx, ch in enumerate(line):
        if escaped:
            escaped = False
            continue
        if ch == "\\" and in_dq:
            escaped = True
            continue
        if ch == '"' and not in_sq:
            in_dq = not in_dq
        elif ch == "'" and not in_dq:
            in_sq = not in_sq
        elif ch == "#" and not in_dq and not in_sq:
            return line[:idx]
    return line


def load_toml(path: Path) -> dict:
    try:
        import tomllib  # Python 3.11+

        with path.open("rb") as f:
            return tomllib.load(f)
    except ImportError:
        pass

    data = {}
    current = data
    for raw_line in path.read_text(encoding="utf-8").splitlines():
        line = _strip_comment(raw_line).strip()
        if not line:
            continue
        if line.startswith("[[") and line.endswith("]]"):
            sec = line[2:-2].strip()
            lst = data.setdefault(sec, [])
            item = {}
            lst.append(item)
            current = item
        elif line.startswith("[") and line.endswith("]"):
            sec = line[1:-1].strip()
            current = data
            for part in sec.split("."):
                current = current.setdefault(part, {})
        elif "=" in line:
            k, v = line.split("=", 1)
            current[k.strip()] = _parse_value(v)
        else:
            raise ValueError(f"Unsupported TOML line: {raw_line}")
    return data


def build_manifest(toml_path: Path, target: str, tier: str) -> dict:
    data = load_toml(toml_path)
    pkg = None
    for entry in data.get("packages", []):
        if entry.get("target") == target and entry.get("tier") == tier:
            pkg = entry
            break
    if pkg is None:
        raise SystemExit(f"No [[packages]] entry for target={target} tier={tier}")

    manifest = {
        "schema": 3,
        "kind": data["kind"],
        "id": data["id"],
        "name": data["name"],
        "version": data["version"],
        "description": data["description"],
        "color": data["color"],
        "runtime": data["runtime"],
        "target": pkg["target"],
        "tier": pkg["tier"],
        "entry": pkg["entry"],
        "rootfs": pkg["rootfs"],
    }
    for optional in ("names", "descriptions"):
        if optional in data:
            manifest[optional] = data[optional]
    return manifest


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--toml", default="gizlet.toml", type=Path)
    ap.add_argument("--target", default="aarch64-unknown-linux-gnu")
    ap.add_argument("--tier", default="lite")
    ap.add_argument("-o", "--output", required=True, type=Path)
    args = ap.parse_args()

    manifest = build_manifest(args.toml, args.target, args.tier)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
