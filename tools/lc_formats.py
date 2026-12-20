"""LaunchCore image header parsing (stdlib only).

The signing, bundling and recovery tools themselves come from LaunchCore
(build/<Config>/_deps/sedslaunchcore-src/tools); this module only reads
the image header so build.py can show and check what it built.
"""

from __future__ import annotations

import hashlib
import struct
import zlib
from dataclasses import dataclass


class FormatError(RuntimeError):
    """A malformed LaunchCore image or bundle; the message is user-facing."""


# launchcore_image_header_t (bootloader/include/launchcore/image.h)
IMAGE_MAGIC = 0x4C43494D
IMAGE_HEADER = struct.Struct("<IHHII32sIIIIIIIIIIII64sI")
IMAGE_FIELDS = (
    "magic", "header_version", "header_size", "image_size", "image_crc32", "image_sha256",
    "version_major", "version_minor", "version_patch", "version_build", "image_flags",
    "slot_base_addr", "vector_table_addr", "load_addr", "entry_addr", "min_bootloader_version",
    "signature_key_id", "reserved1", "signature", "header_crc32",
)
# image_flags (launchcore_image_flags_t)
IMAGE_FLAG_SIGNED = 1 << 2
IMAGE_FLAG_NOSIGN = 1 << 5


@dataclass(frozen=True)
class ImageHeader:
    fields: dict

    def __getattr__(self, name):
        try:
            return self.fields[name]
        except KeyError as error:
            raise AttributeError(name) from error

    @property
    def signed(self) -> bool:
        return bool(self.image_flags & IMAGE_FLAG_SIGNED)

    @property
    def version(self) -> str:
        return f"{self.version_major}.{self.version_minor}.{self.version_patch}"


def parse_image_header(image: bytes, verify_payload: bool = True) -> ImageHeader:
    """Parse and validate a packaged LaunchCore image (header + payload)."""
    if len(image) < IMAGE_HEADER.size:
        raise FormatError(f"image is {len(image)} bytes; too short for a LaunchCore header")
    header = ImageHeader(dict(zip(IMAGE_FIELDS, IMAGE_HEADER.unpack_from(image))))
    if header.magic != IMAGE_MAGIC:
        raise FormatError(f"not a LaunchCore image (magic 0x{header.magic:08X})")
    if zlib.crc32(image[:IMAGE_HEADER.size - 4]) & 0xFFFFFFFF != header.header_crc32:
        raise FormatError("LaunchCore image header CRC mismatch")
    if header.header_size < IMAGE_HEADER.size or header.header_size + header.image_size != len(image):
        raise FormatError(
            f"image length {len(image)} != header_size {header.header_size} + "
            f"image_size {header.image_size}")
    if verify_payload:
        payload = image[header.header_size:]
        if zlib.crc32(payload) & 0xFFFFFFFF != header.image_crc32:
            raise FormatError("LaunchCore image payload CRC32 mismatch")
        if hashlib.sha256(payload).digest() != header.image_sha256:
            raise FormatError("LaunchCore image payload SHA-256 mismatch")
    return header

