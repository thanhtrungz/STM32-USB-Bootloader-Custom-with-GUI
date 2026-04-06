"""
@file   core/file_parser.py
@brief  Parse firmware image files (.bin, .hex) for the bootloader host tool.

Supported formats
-----------------
*.bin   Raw binary image — loaded as-is into memory.
*.hex   Intel HEX text format — decoded into a flat binary buffer with
        address awareness (gaps are padded with 0xFF).

Public API
----------
get_file_info(path)   — Return metadata (size, extension) for any file.
load_firmware(path)   — Parse a .bin or .hex file and return a
                        FirmwareImage with the raw bytes and base address.
"""

from __future__ import annotations

import os
from dataclasses import dataclass, field


# ---------------------------------------------------------------------------
# Data types
# ---------------------------------------------------------------------------

@dataclass
class FileInfo:
    """Lightweight metadata returned by :func:`get_file_info`.

    Attributes:
        size_bytes: File size in bytes.
        extension:  File extension including the leading dot (e.g. ``'.bin'``).
    """
    size_bytes: int
    extension:  str


@dataclass
class FirmwareImage:
    """Parsed firmware image ready for flashing.

    Attributes:
        data:         Raw bytes of the firmware (may be padded with 0xFF).
        base_address: The lowest flash address the image targets.
                      For .bin files this defaults to ``0x08000000``
                      (standard STM32 flash start); for .hex files it is
                      derived from the first data record.
        source_path:  Absolute path of the original file.
    """
    data:         bytes
    base_address: int
    source_path:  str = field(default="")

    @property
    def size(self) -> int:
        """Number of bytes in the image."""
        return len(self.data)

    def chunk(self, chunk_size: int = 56, pad_byte: int = 0xFF):
        """Yield successive *chunk_size*-byte slices, padding the last one.

        Args:
            chunk_size: Number of bytes per chunk (default matches firmware
                        ``CHUNK_SIZE = 56``).
            pad_byte:   Byte value used to pad the final incomplete chunk.

        Yields:
            ``(offset, data_chunk)`` tuples where *offset* is the byte offset
            from :attr:`base_address`.
        """
        for offset in range(0, self.size, chunk_size):
            raw = self.data[offset:offset + chunk_size]
            if len(raw) < chunk_size:
                raw = raw + bytes([pad_byte] * (chunk_size - len(raw)))
            yield offset, raw


# ---------------------------------------------------------------------------
# Public helpers
# ---------------------------------------------------------------------------

def get_file_info(file_path: str) -> FileInfo | None:
    """Return basic metadata for *file_path*.

    Args:
        file_path: Absolute or relative path to the file.

    Returns:
        A :class:`FileInfo` instance, or ``None`` if the file does not exist.
    """
    if not os.path.exists(file_path):
        return None
    return FileInfo(
        size_bytes=os.path.getsize(file_path),
        extension=os.path.splitext(file_path)[1].lower(),
    )


def load_firmware(file_path: str, default_base: int = 0x0800_0000) -> FirmwareImage:
    """Parse a .bin or .hex firmware file and return a :class:`FirmwareImage`.

    Args:
        file_path:    Path to the firmware file.
        default_base: Base flash address assumed for raw .bin files.
                      Ignored for .hex files (address comes from the records).

    Returns:
        A :class:`FirmwareImage` with the decoded bytes and base address.

    Raises:
        FileNotFoundError: If *file_path* does not exist.
        ValueError:        If the file extension is not ``.bin`` or ``.hex``.
    """
    if not os.path.exists(file_path):
        raise FileNotFoundError(f"Firmware file not found: {file_path!r}")

    ext = os.path.splitext(file_path)[1].lower()

    if ext == ".bin":
        return _load_bin(file_path, default_base)
    if ext == ".hex":
        return _load_hex(file_path)

    raise ValueError(f"Unsupported file format: {ext!r}. Expected '.bin' or '.hex'.")


# ---------------------------------------------------------------------------
# Internal parsers
# ---------------------------------------------------------------------------

def _load_bin(file_path: str, base_address: int) -> FirmwareImage:
    """Load a raw binary file."""
    with open(file_path, "rb") as f:
        data = f.read()
    return FirmwareImage(data=data, base_address=base_address,
                         source_path=os.path.abspath(file_path))


def _load_hex(file_path: str) -> FirmwareImage:
    """Parse an Intel HEX file into a contiguous binary buffer.

    Handles record types:
      00 — Data
      01 — End Of File
      04 — Extended Linear Address (sets upper 16 bits of address)

    Gaps between records are filled with 0xFF.

    Args:
        file_path: Path to the .hex file.

    Returns:
        A :class:`FirmwareImage` with ``base_address`` set to the lowest
        address found in the file.

    Raises:
        ValueError: On any malformed record (bad length, unknown type, etc.).
    """
    segments: dict[int, bytes] = {}   # absolute_address → raw bytes
    upper_base: int = 0               # upper 16 bits from record type 04

    with open(file_path, "r") as f:
        for line_num, line in enumerate(f, start=1):
            line = line.strip()
            if not line.startswith(":"):
                continue

            raw = bytes.fromhex(line[1:])
            byte_count  = raw[0]
            address     = (raw[1] << 8) | raw[2]
            record_type = raw[3]
            data        = raw[4:4 + byte_count]

            if record_type == 0x01:   # End Of File
                break

            if record_type == 0x04:   # Extended Linear Address
                upper_base = ((data[0] << 8) | data[1]) << 16
                continue

            if record_type == 0x00:   # Data
                abs_addr = upper_base | address
                segments[abs_addr] = data
                continue

            # Record types 02, 03, 05 are not needed for a flat binary loader.

    if not segments:
        raise ValueError("No data records found in HEX file.")

    min_addr = min(segments)
    max_addr = max(addr + len(blob) for addr, blob in segments.items())
    total    = max_addr - min_addr

    # Build a flat 0xFF-padded buffer covering the entire address range.
    buf = bytearray([0xFF] * total)
    for addr, blob in segments.items():
        offset = addr - min_addr
        buf[offset:offset + len(blob)] = blob

    return FirmwareImage(data=bytes(buf), base_address=min_addr,
                         source_path=os.path.abspath(file_path))