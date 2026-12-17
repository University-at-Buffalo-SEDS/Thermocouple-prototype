#!/usr/bin/env python3
"""Build the Thermocouple Prototype firmware package (.tcfw).

A .tcfw is a ZIP archive holding both slot-linked application images
(both signed, or both unsigned for no-sign bench boards) and manifest.json:

    {"format": 1, "board": "Thermocouple-Prototype", "app_version": "1.2.3",
     "signed": true,
     "images": {"A": "slotA.launchcore.img", "B": "slotB.launchcore.img"},
     "slot_base": {"A": "0x08008000", "B": "0x08040000"},
     "sha256": {"<member>": "<hex>", ...}}

Each image's launchcore_image_header_t.slot_base_addr is checked against its
slot before packaging, so a swapped or mislinked image never ships.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from lc_formats import FormatError, parse_image_header  # noqa: E402

FORMAT = 1
BOARD = "Thermocouple-Prototype"
MEMBER_A = "slotA.launchcore.img"
MEMBER_B = "slotB.launchcore.img"
MANIFEST = "manifest.json"
DEFAULT_SLOT_BASE = {"A": 0x08008000, "B": 0x08040000}
BOARD_CONFIG = Path(__file__).resolve().parent.parent / "Bootloader" / "board_config.h"
ZIP_DATE = (1980, 1, 1, 0, 0, 0)  # reproducible archives


class PackageError(RuntimeError):
    pass


def slot_bases(board_config: Path = BOARD_CONFIG) -> dict[str, int]:
    """Slot bases from board_config.h when present, else the documented defaults."""
    if not board_config.is_file():
        return dict(DEFAULT_SLOT_BASE)
    text = board_config.read_text(encoding="utf-8")
    bases = {}
    for slot in ("A", "B"):
        found = re.findall(rf"(?m)^#define\s+BOARD_SLOT_{slot}_BASE\s+(0x[0-9A-Fa-f]+|[0-9]+)u?\s*$",
                           text)
        if len(found) != 1:
            raise PackageError(f"{board_config}: expected one literal BOARD_SLOT_{slot}_BASE")
        bases[slot] = int(found[0], 0)
    return bases


def parse_version(text: str) -> tuple[int, int, int]:
    match = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)", text)
    if not match:
        raise PackageError(f"app version {text!r} must be MAJOR.MINOR.PATCH")
    return tuple(int(part) for part in match.groups())


def check_image(data: bytes, slot: str, base: int, version: tuple[int, int, int]) -> bool:
    """Validates a slot image; returns whether it is signed."""
    try:
        header = parse_image_header(data)
    except FormatError as error:
        raise PackageError(f"slot {slot} image: {error}") from error
    if header.slot_base_addr != base:
        raise PackageError(
            f"slot {slot} image is linked for 0x{header.slot_base_addr:08X}, expected 0x{base:08X}")
    actual = (header.version_major, header.version_minor, header.version_patch)
    if actual != version:
        raise PackageError(f"slot {slot} image header version {'.'.join(map(str, actual))} != "
                           f"--app-version {'.'.join(map(str, version))}")
    return header.signed


def build_manifest(app_version: str, bases: dict[str, int], members: dict[str, bytes], signed: bool) -> dict:
    manifest = {
        "format": FORMAT,
        "board": BOARD,
        "app_version": app_version,
        "images": {"A": MEMBER_A, "B": MEMBER_B},
        "slot_base": {"A": f"0x{bases['A']:08X}", "B": f"0x{bases['B']:08X}"},
        # Ed25519-signed (signing bootloaders) or unsigned (no-sign bench only).
        "signed": signed,
    }
    manifest["sha256"] = {name: hashlib.sha256(data).hexdigest() for name, data in members.items()}
    return manifest


def make_package(slot_a: Path, slot_b: Path, output: Path, app_version: str,
                 bases: dict[str, int] | None = None) -> dict:
    bases = bases or slot_bases()
    version = parse_version(app_version)
    members = {MEMBER_A: slot_a.read_bytes(), MEMBER_B: slot_b.read_bytes()}
    states = {"slot A image": check_image(members[MEMBER_A], "A", bases["A"], version),
              "slot B image": check_image(members[MEMBER_B], "B", bases["B"], version)}
    if len(set(states.values())) != 1:
        raise PackageError("mixed signing state: " + ", ".join(
            f"{name} {'signed' if value else 'unsigned'}" for name, value in states.items()))
    signed = next(iter(states.values()))
    manifest = build_manifest(app_version, bases, members, signed)
    output.parent.mkdir(parents=True, exist_ok=True)
    tmp = output.with_name(output.name + ".tmp")
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED) as archive:
        entries = [(MANIFEST, (json.dumps(manifest, indent=2) + "\n").encode())]
        entries += list(members.items())
        for name, data in entries:
            info = zipfile.ZipInfo(name, ZIP_DATE)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            archive.writestr(info, data)
    tmp.replace(output)
    return manifest


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description="Create an Thermocouple Prototype .tcfw firmware package.")
    parser.add_argument("--slot-a", required=True, type=Path)
    parser.add_argument("--slot-b", required=True, type=Path)
    parser.add_argument("--app-version", required=True)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--board-config", type=Path, default=BOARD_CONFIG,
                        help="board_config.h providing BOARD_SLOT_A/B_BASE")
    args = parser.parse_args(argv)
    try:
        manifest = make_package(args.slot_a, args.slot_b, args.output, args.app_version,
                                slot_bases(args.board_config))
    except (OSError, PackageError) as error:
        print(f"mkpackage: {error}", file=sys.stderr)
        return 1
    print(f"mkpackage: {args.output.name}: app {manifest['app_version']}, "
          f"{'signed' if manifest['signed'] else 'UNSIGNED (no-sign bench)'}, "
          f"members {', '.join(manifest['sha256'])}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
