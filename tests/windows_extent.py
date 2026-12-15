#!/usr/bin/env python3
"""ELF-sized overlay captures and declaration-aware cache limits, using no game data."""

import binascii
import os
from pathlib import Path
import struct
import sys
import tempfile
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
MODULE = ROOT / "scripts" / "windows.py"
windows = {"__name__": "windows_test_module"}
exec(compile(MODULE.read_text(), str(MODULE), "exec"), windows)
UNIT = windows["UNIT"]


def elf_with_overlays(declarations):
    data = bytearray(52 + 32 * len(declarations))
    data[:7] = b"\x7fELF\x01\x01\x01"
    struct.pack_into("<HHIIIIIHHHHHH", data, 16, 2, 8, 1, 0x100000, 52, 0, 0, 52, 32,
                     len(declarations), 40, 0, 0)
    for index, (vaddr, memsz) in enumerate(declarations):
        struct.pack_into("<8I", data, 52 + index * 32, 1, 0, vaddr, 0, 0, memsz, 7, 0x80)
    return bytes(data)


def large_capture(work):
    vaddr, memsz = 0x003E6880, 0x126580
    base, cap = 0x003E4000, 0x12C000
    elf = elf_with_overlays([(vaddr, memsz)])
    assert windows["windows"](elf) == [(base, cap)]
    dump = bytearray(base + cap)
    dump[base:] = b"\x01" * cap
    elf_path = work / "input.elf"
    dump_path = work / "ram.bin"
    misses_path = work / "misses.txt"
    elf_path.write_bytes(elf)
    dump_path.write_bytes(dump)
    misses_path.write_text("507380\n")
    output = work / "overlays"
    with patch.object(sys, "argv", ["windows.py", "capture", str(elf_path), str(dump_path), str(output), str(misses_path)]):
        windows["main"]()
    images = list(output.glob("*.bin"))
    assert len(images) == 1
    image = images[0].read_bytes()
    assert len(image) == cap
    crc = binascii.crc32(image) & 0xFFFFFFFF
    assert images[0].name == f"{base:08X}_{crc:08X}.bin"
    assert misses_path.read_text() == f"{base:08X}_{crc:08X}:123380\n"
    assert windows["extent"](dump, base, cap) == cap
    dump[base + 0x40000:base + 0x40000 + UNIT] = bytes(UNIT)
    assert windows["extent"](dump, base, cap) == 0x40000


def duplicate_caps():
    declarations = [(0x003E6880, 0x140000)] * 2
    assert windows["windows"](elf_with_overlays(declarations)) == [(0x003E4000, 0x144000)]


def nested_and_ram_caps():
    nested = elf_with_overlays([(0x00100380, 0x80000), (0x00104000, 0x1000)])
    assert windows["windows"](nested)[0] == (0x00100000, 0x4000)
    clamped = elf_with_overlays([(0x01FFF000, 0x10000)])
    assert windows["slot_limit"](next(windows["overlay_phdrs"](clamped))) == 0x02000000
    assert windows["windows"](clamped) == [(0x01FFC000, 0x4000)]


def declaration_limits(work):
    shared_vaddr = 0x0032B800
    assert windows["window_limits"](elf_with_overlays([(shared_vaddr, 0x2900)] * 833)) == (833, 833, 16 << 20)
    declarations = [(shared_vaddr, 0x2900)] * 9
    declarations += [(0x003E6880 + index * 0x20000, 0x1000) for index in range(24)]
    limits = windows["window_limits"](elf_with_overlays(declarations))
    assert limits[:2] == (9, 33), limits
    folder = work / "many"
    folder.mkdir()
    bases = [shared_vaddr & ~(UNIT - 1)] * 9 + [vaddr & ~(UNIT - 1) for vaddr, _ in declarations[9:]]
    for index, base in enumerate(bases):
        path = folder / f"{base:08X}_{index + 1:08X}.bin"
        path.write_bytes(struct.pack("<I", index + 1))
        os.utime(path, (1000 + index, 1000 + index))
    assert windows["trim"](str(folder), limits=limits) == 0
    assert len(list(folder.glob("*.bin"))) == 33
    nested = folder / "disc1"
    nested.mkdir()
    offline = nested / "003E6880_F75F9609.bin"
    offline.write_bytes(b"offline")
    too_deep = nested / "deeper"
    too_deep.mkdir()
    (too_deep / "003E6880_00000002.bin").write_bytes(b"too deep")
    entries = folder / "entries.txt"
    entries.write_text("# offline entries\n003E6880_F75F9609:f4b90\n003E6880_00000002:40\n507380\n")
    assert windows["trim"](str(folder), str(entries), limits=(0, 0, 0)) == 33
    assert not list(folder.glob("*.bin"))
    assert offline.read_bytes() == b"offline"
    assert entries.read_text() == "# offline entries\n003E6880_F75F9609:f4b90\n507380\n"


with tempfile.TemporaryDirectory(prefix="ps2-windows-extent-test-") as temporary:
    root = Path(temporary)
    large_capture(root)
    duplicate_caps()
    nested_and_ram_caps()
    declaration_limits(root)

print("windows.py extent and ELF-aware limit regressions passed")
