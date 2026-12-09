#!/usr/bin/env python3
"""Generate small looping WonderSwan diagnostics for UzeWSP."""

from __future__ import annotations

import math
import struct
from pathlib import Path

CLOCK = 3_072_000
DATA_START = 0x100
WAIT_QUARTER = 11_025


def reg(address: int, value: int) -> bytes:
    return bytes((0xBC, address & 0xFF, value & 0xFF))


def mem(address: int, value: int) -> bytes:
    return bytes((0xC6, (address >> 8) & 0xFF, address & 0xFF, value & 0xFF))


def wait(samples: int) -> bytes:
    return bytes((0x61, samples & 0xFF, (samples >> 8) & 0xFF))


def period_for_hz(frequency: float) -> int:
    period = round(2048 - CLOCK / (frequency * 32.0))
    return max(0, min(0x7FF, period))


def packed_wave(phase: float = 0.0, harmonic: int = 1) -> bytes:
    samples: list[int] = []
    for index in range(32):
        angle = (2.0 * math.pi * harmonic * index / 32.0) + phase
        sample = round(8.0 + 7.0 * math.sin(angle))
        samples.append(max(0, min(15, sample)))
    return bytes(samples[i] | (samples[i + 1] << 4) for i in range(0, 32, 2))


def make_gd3(title: str) -> bytes:
    fields = (title, "", "UzeWSP Diagnostics", "", "WonderSwan", "", "OpenAI", "", "2026", "UzeWSP", "")
    payload = "\0".join(fields).encode("utf-16le") + b"\0\0"
    return b"Gd3 " + struct.pack("<II", 0x00000100, len(payload)) + payload


def make_vgm(commands: bytes, loop_absolute: int, total_samples: int, title: str, destination: Path) -> None:
    header = bytearray(DATA_START)
    header[0:4] = b"Vgm "
    struct.pack_into("<I", header, 0x08, 0x00000171)
    struct.pack_into("<I", header, 0x18, total_samples)
    struct.pack_into("<I", header, 0x1C, loop_absolute - 0x1C)
    struct.pack_into("<I", header, 0x20, total_samples)
    struct.pack_into("<I", header, 0x24, 60)
    struct.pack_into("<I", header, 0x34, DATA_START - 0x34)
    struct.pack_into("<I", header, 0xC0, CLOCK)

    gd3 = make_gd3(title)
    gd3_absolute = len(header) + len(commands)
    struct.pack_into("<I", header, 0x14, gd3_absolute - 0x14)

    output = header + commands + gd3
    struct.pack_into("<I", output, 0x04, len(output) - 4)
    destination.write_bytes(output)
    print(f"wrote {destination} ({len(output)} bytes)")


def make_melody(destination: Path) -> None:
    commands = bytearray()
    for address, value in enumerate(packed_wave()):
        commands += mem(address, value)
    commands += reg(0x8F, 0x00)
    commands += reg(0x88, 0xFF)
    commands += reg(0x91, 0x03)  # speaker enable, 50% range
    commands += reg(0x90, 0x01)

    loop_absolute = DATA_START + len(commands)
    notes = (261.63, 329.63, 392.00, 523.25, 392.00, 329.63, 293.66, 261.63)
    for frequency in notes:
        period = period_for_hz(frequency)
        commands += reg(0x80, period & 0xFF)
        commands += reg(0x81, (period >> 8) & 0x07)
        commands += wait(WAIT_QUARTER)
    commands += bytes((0x66,))
    make_vgm(commands, loop_absolute, len(notes) * WAIT_QUARTER,
             "UzeWSP WonderSwan Melody Diagnostic", destination)


def make_page_test(destination: Path) -> None:
    commands = bytearray()
    page_count = 12
    for page in range(page_count):
        wave = packed_wave(phase=page * math.pi / 12.0, harmonic=1 + (page % 3))
        for offset, value in enumerate(wave):
            commands += mem((page << 6) + offset, value)

    period = period_for_hz(330.0)
    commands += reg(0x80, period & 0xFF)
    commands += reg(0x81, (period >> 8) & 0x07)
    commands += reg(0x88, 0xFF)
    commands += reg(0x91, 0x03)  # speaker enable, 50% range
    commands += reg(0x90, 0x01)

    loop_absolute = DATA_START + len(commands)
    for page in range(page_count):
        commands += reg(0x8F, page)
        commands += wait(8_820)
    commands += bytes((0x66,))
    make_vgm(commands, loop_absolute, page_count * 8_820,
             "UzeWSP Wave RAM Page Cycling Diagnostic", destination)


def make_mix_test(destination: Path) -> None:
    commands = bytearray()
    waves = (
        packed_wave(harmonic=1),
        packed_wave(phase=math.pi / 3.0, harmonic=1),
        packed_wave(phase=math.pi / 5.0, harmonic=2),
        packed_wave(phase=math.pi / 7.0, harmonic=3),
    )
    for channel, wave in enumerate(waves):
        for offset, value in enumerate(wave):
            commands += mem(channel * 16 + offset, value)

    notes = (261.63, 329.63, 392.00, 523.25)
    for channel, frequency in enumerate(notes):
        period = period_for_hz(frequency)
        commands += reg(0x80 + channel * 2, period & 0xFF)
        commands += reg(0x81 + channel * 2, (period >> 8) & 0x07)
        commands += reg(0x88 + channel, 0xCC)

    commands += reg(0x8F, 0x00)
    commands += reg(0x91, 0x07)  # speaker enable, 12.5% range for four channels
    commands += reg(0x90, 0x0F)
    loop_absolute = DATA_START + len(commands)
    commands += wait(44_100)
    commands += bytes((0x66,))
    make_vgm(commands, loop_absolute, 44_100,
             "UzeWSP Four Channel Clean Mix Diagnostic", destination)


def main() -> None:
    vgm_dir = Path(__file__).resolve().parents[1] / "vgm"
    vgm_dir.mkdir(parents=True, exist_ok=True)
    make_melody(vgm_dir / "WSTEST.VGM")
    make_page_test(vgm_dir / "WSPAGES.VGM")
    make_mix_test(vgm_dir / "WSMIX.VGM")


if __name__ == "__main__":
    main()
