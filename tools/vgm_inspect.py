#!/usr/bin/env python3
"""Inspect VGM/VGZ headers and identify chip command usage."""

from __future__ import annotations

import argparse
import gzip
import struct
import sys
from collections import Counter
from pathlib import Path


def u32le(data: bytes, off: int) -> int:
    if off + 4 > len(data):
        return 0
    return struct.unpack_from("<I", data, off)[0]


def load(path: Path) -> bytes:
    raw = path.read_bytes()
    if raw[:2] == b"\x1f\x8b":
        return gzip.decompress(raw)
    return raw


def data_offset(data: bytes) -> tuple[int, int]:
    version = u32le(data, 0x08)
    if version < 0x150:
        return version, 0x40
    rel = u32le(data, 0x34)
    return version, 0x34 + rel if rel else 0x40


def skip_len(cmd: int) -> int | None:
    if 0x30 <= cmd <= 0x3F:
        return 1
    if 0x40 <= cmd <= 0x4E:
        return 2
    if cmd in (0x4F, 0x50):
        return 1
    if 0x51 <= cmd <= 0x5F:
        return 2
    if cmd == 0x64:
        return 3
    if 0xA0 <= cmd <= 0xBF:
        return 2
    if 0xC0 <= cmd <= 0xDF:
        return 3
    if cmd >= 0xE0:
        return 4
    if cmd in (0x90, 0x91, 0x95):
        return 4
    if cmd == 0x92:
        return 5
    if cmd == 0x93:
        return 10
    if cmd == 0x94:
        return 1
    return None


def scan(data: bytes, start: int) -> tuple[Counter[int], int, str | None]:
    counts: Counter[int] = Counter()
    pos = start
    error: str | None = None
    while pos < len(data):
        cmd = data[pos]
        counts[cmd] += 1
        pos += 1

        if cmd == 0x66:
            break
        if cmd == 0x61:
            pos += 2
        elif cmd in (0x62, 0x63) or 0x70 <= cmd <= 0x8F:
            pass
        elif cmd == 0x67:
            if pos + 6 > len(data) or data[pos] != 0x66:
                error = f"malformed data block at 0x{pos - 1:X}"
                break
            size = u32le(data, pos + 2) & 0x7FFFFFFF
            pos += 6 + size
        elif cmd == 0x68:
            pos += 11
        else:
            n = skip_len(cmd)
            if n is None:
                error = f"unknown command 0x{cmd:02X} at 0x{pos - 1:X}"
                break
            pos += n

        if pos > len(data):
            error = "command extends past end of file"
            break
    return counts, pos, error


def classify(counts: Counter[int], ws_clock: int) -> str:
    if ws_clock or counts[0xBC] or counts[0xC6]:
        return "WonderSwan"
    if counts[0xC7]:
        return "Virtual Boy"
    if counts[0xB3]:
        return "Game Boy DMG"
    return "Other or unknown"


def inspect(path: Path) -> int:
    data = load(path)
    if len(data) < 0x40 or data[:4] != b"Vgm ":
        print(f"{path}: not an uncompressed/decompressed VGM file")
        return 1

    version, start = data_offset(data)
    ws_clock = 0
    if version >= 0x171 and start >= 0xC4:
        ws_clock = u32le(data, 0xC0) & 0x3FFFFFFF
    counts, end, error = scan(data, start)

    print(path)
    print(f"  size: {len(data)} bytes")
    print(f"  version: {version >> 8}.{version & 0xFF:02X}")
    print(f"  data offset: 0x{start:X}")
    print(f"  identified chip: {classify(counts, ws_clock)}")
    print(f"  WonderSwan clock: {ws_clock or 0} Hz")
    print(f"  WS register writes (BC): {counts[0xBC]}")
    print(f"  WS memory writes (C6): {counts[0xC6]}")
    print(f"  Game Boy writes (B3): {counts[0xB3]}")
    print(f"  Virtual Boy writes (C7): {counts[0xC7]}")
    print(f"  parsed through: 0x{end:X}")
    if error:
        print(f"  warning: {error}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("files", nargs="+", type=Path)
    args = parser.parse_args()
    status = 0
    for index, path in enumerate(args.files):
        if index:
            print()
        try:
            status |= inspect(path)
        except (OSError, EOFError, gzip.BadGzipFile) as exc:
            print(f"{path}: {exc}", file=sys.stderr)
            status = 1
    return status


if __name__ == "__main__":
    raise SystemExit(main())
