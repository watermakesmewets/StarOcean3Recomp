#!/usr/bin/env python3
"""Fixed-address MWo3 text, initializer filtering, recursive input limits, and soft checks."""

import argparse
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BASE = 0x00200000


def make_main(overlay_count=0):
    phnum = overlay_count + 1
    load_offset = (52 + 32 * phnum + 0xFF) & ~0xFF
    data = bytearray(load_offset + 0x200)
    data[:7] = b"\x7fELF\x01\x01\x01"
    struct.pack_into("<HHIIIIIHHHHHH", data, 16, 2, 8, 1, 0x100000, 52, 0, 0, 52, 32, phnum, 40, 0, 0)
    struct.pack_into("<8I", data, 52, 1, load_offset, 0x100000, 0, 0x200, 0x200, 5, 4)
    for index in range(overlay_count):
        struct.pack_into("<8I", data, 52 + 32 * (index + 1), 1, 0, 0x00300000, 0, 0, 0x1000, 5, 0x4000)
    struct.pack_into("<2I", data, load_offset, 0x03E00008, 0)
    struct.pack_into("<5I", data, load_offset + 0x100, BASE + 0x180, BASE + 0x80, BASE + 0xC0,
                     BASE + 0x40, BASE + 0x104)
    return data


def make_mwo3(change=0):
    data = bytearray(0x800)
    data[0x20:0x28] = b"test\0\0\0\0"
    struct.pack_into("<4s7I", data, 0, b"MWo3", 1, BASE, 0x100, len(data) - 0x140, 0,
                     BASE + 0x140, BASE + 0x14C)
    struct.pack_into("<2I", data, 0x38, 0x03E00008, 0)
    struct.pack_into("<3I", data, 0x40, 0x24020007, 0x03E00008, 0)
    struct.pack_into("<3I", data, 0x80, 0x24020001 + change, 0x03E00008, 0)
    struct.pack_into("<2I", data, 0xB0, 0x03E00008, 0)
    struct.pack_into("<3I", data, 0xC0, 0x24020003, 0x03E00008, 0)
    struct.pack_into("<4I", data, 0x100, 0x24020006, 0x24420001, 0x03E00008, 0)
    struct.pack_into("<3I", data, 0x140, BASE + 0x80, BASE + 0x180, BASE + 0x1C0)
    struct.pack_into("<2I", data, 0x180, 0x00000001, 0x00000001)
    struct.pack_into("<3I", data, 0x1A0, 0x24020002, 0x03E00008, 0)
    struct.pack_into("<3I", data, 0x1C0, 0x24020004, 0x03E00008, 0)
    return data


def run(tool, elf, overlays, out):
    return subprocess.run([str(tool), str(elf), "--overlays", str(overlays), "--out", str(out)],
                          capture_output=True, text=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--recompiler", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="ps2-overlay-aot-test-") as temporary:
        work = Path(temporary)
        elf = work / "main.elf"
        elf.write_bytes(make_main())
        overlays = work / "overlays"
        offline = overlays / "disc1"
        offline.mkdir(parents=True)
        image_name = f"{BASE:08X}_DEADBEEF.bin"
        (offline / image_name).write_bytes(make_mwo3())
        (overlays / "disc2").mkdir()
        (overlays / "disc2" / image_name).write_bytes(make_mwo3())
        deeper = overlays / "disc2" / "nested"
        deeper.mkdir(parents=True)
        (deeper / image_name).write_bytes(make_mwo3(1))
        generated = work / "generated"
        result = run(args.recompiler, elf, overlays, generated)
        assert result.returncode == 0, result.stderr
        text = "\n".join(path.read_text() for path in generated.glob("m_*.cpp"))
        assert "L_00200040:" in text and "L_00200080:" in text and "L_002000C0:" in text and "L_002001C0:" in text
        assert "L_00200104:" not in text and "L_00200180:" not in text and "L_002001A0:" not in text
        table = (generated / "table.cpp").read_text()
        assert "kSoftModules" in table and "m_00200000_DEADBEEF_soft" in table
        assert "register_modules(gen::kModules" in table and "gen::kSoftModules" in table

        (offline / image_name).write_bytes(make_mwo3(1))
        result = run(args.recompiler, elf, overlays, work / "clash")
        assert result.returncode != 0 and "different content" in result.stderr

        too_many = work / "too-many"
        too_many.mkdir()
        for index in range(129):
            (too_many / f"{0x00300000 + index * 0x4000:08X}_{index:08X}.bin").write_bytes(bytes(0x400))
        result = run(args.recompiler, elf, too_many, work / "limited")
        assert result.returncode != 0 and "too many overlay images" in result.stderr

        elf_833 = work / "833.elf"
        elf_833.write_bytes(make_main(833))
        expanded = work / "expanded"
        expanded.mkdir()
        for index in range(129):
            (expanded / f"00300000_{index:08X}.bin").write_bytes(bytes(0x400))
        result = run(args.recompiler, elf_833, expanded, work / "expanded-generated")
        assert result.returncode == 0, result.stderr

        too_big = work / "too-big"
        too_big.mkdir()
        with (too_big / "00300000_00000001.bin").open("wb") as image:
            image.seek((64 << 20) + 3)
            image.write(b"\0")
        result = run(args.recompiler, elf, too_big, work / "byte-limited")
        assert result.returncode != 0 and "overlay images exceed" in result.stderr

    print("MWo3 pointers, ELF-derived input limits, name collision, and soft-check regressions passed")


if __name__ == "__main__":
    main()
