#!/usr/bin/env python3
"""Writes the data of an Intel HEX file into a flat image that starts at --base.

The factory image is LaunchCore's mkfactory.py output (first stage, slot A and
both boot records); this adds the two bootloader copies and their CONFIRMED
marks from mkbootfactory.py's SWD file, so one file holds everything.

    overlay_hex.py --image factory.bin --base 0x08000000 --hex bootloader.hex
"""
import argparse
import sys
from pathlib import Path


def parse(text: str) -> list[tuple[int, bytes]]:
    """[(address, data)] of the data records."""
    parts, upper = [], 0
    for number, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line:
            continue
        if not line.startswith(":"):
            raise ValueError(f"line {number}: not an Intel HEX record")
        raw = bytes.fromhex(line[1:])
        if len(raw) < 5 or len(raw) != raw[0] + 5 or sum(raw) & 0xFF:
            raise ValueError(f"line {number}: bad length or checksum")
        kind, data = raw[3], raw[4:-1]
        if kind == 0:
            parts.append(((upper << 16) + (raw[1] << 8 | raw[2]), data))
        elif kind == 4:
            upper = int.from_bytes(data, "big")
        elif kind == 1:
            break
        elif kind not in (3, 5):
            raise ValueError(f"line {number}: record type {kind} is not supported")
    return parts


def overlay(image: bytearray, base: int, parts: list[tuple[int, bytes]]) -> None:
    for address, data in parts:
        at = address - base
        if at < 0 or at + len(data) > len(image):
            raise ValueError(f"0x{address:08X} (+{len(data)}) is outside the image")
        image[at:at + len(data)] = data


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--image", type=Path, required=True)
    p.add_argument("--base", type=lambda text: int(text, 0), required=True)
    p.add_argument("--hex", type=Path, required=True)
    args = p.parse_args()
    try:
        image = bytearray(args.image.read_bytes())
        overlay(image, args.base, parse(args.hex.read_text(encoding="ascii")))
    except (OSError, ValueError) as error:
        print(f"overlay_hex: {error}", file=sys.stderr)
        return 1
    args.image.write_bytes(image)
    return 0


if __name__ == "__main__":
    sys.exit(main())
