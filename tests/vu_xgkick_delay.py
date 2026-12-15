#!/usr/bin/env python3
"""Compiled VU1: the GIF reads an XGKICK packet after the following instruction pair.

No game data. The first program stores the final A+D qword in the pair after
XGKICK; the kick must observe that store. The second has an unsupported next
pair, so the XGKICK itself must go to the interpreter with its delay intact.
The third puts XGKICK in an E-bit delay slot: it must kick exactly once before
the compiled function returns.

Run from the repository root: python tests/vu_xgkick_delay.py [clang++]
"""
from pathlib import Path
import contextlib
import os
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
cxx = sys.argv[1] if len(sys.argv) > 1 else shutil.which('clang++')
if not cxx:
    sys.exit('no clang++ on the PATH')

GENERATOR = r'''
#define main vurecomp_main
#include "recomp/vurecomp_gen.cpp"
#undef main
#include <cstdio>

constexpr std::uint32_t nop = 0x8000033C, unop = 0x000002FF, end = 0x40000000;
constexpr std::uint32_t xgkick_vi1 = 0x80000EFC, sq_v1_vi1_1 = 0x03E10801;

int main(int, char **argv) {
    std::ofstream out(argv[1]);
    out << "#include \"ps2/vu_ops.hpp\"\n#include <cstdio>\n"
           "namespace ps2::vu { std::uint8_t *g_mem; unsigned g_kicks, g_value, g_reg, g_hops, g_hop_pc;\n"
           "void kick(int, std::uint32_t a) { ++g_kicks; std::memcpy(&g_value, g_mem + (a + 1) * 16, 4); std::memcpy(&g_reg, g_mem + (a + 1) * 16 + 8, 4); }\n"
           "void interpret(int, std::uint32_t pc) { ++g_hops; g_hop_pc = pc; } std::uint32_t entry() { return 0; } }\n"
           "using namespace ps2; using namespace ps2::vuops;\n";
    std::string table = "static void (*const kFns[])(Vu0Regs &, std::uint8_t *) = {\n";
    for (int test = 0; test < 3; ++test) {
        Program p{static_cast<std::uint64_t>(test + 1), 0, std::vector<std::uint8_t>(16384)};
        const auto put = [&](unsigned pc, std::uint32_t lo, std::uint32_t hi = unop) {
            std::memcpy(p.code.data() + pc, &lo, 4);
            std::memcpy(p.code.data() + pc + 4, &hi, 4);
        };
        for (unsigned pc = 0; pc < 128; pc += 8) put(pc, nop);
        if (test == 2) {
            put(0, nop, unop | end);
            put(8, xgkick_vi1);
        } else {
            put(0, xgkick_vi1);
            if (test == 0) put(8, sq_v1_vi1_1, unop | end);
            else put(8, 0xFFFFFFFFu);
        }
        std::string name;
        out << generate(p, name);
        if (name.empty()) { std::fprintf(stderr, "test %d: not translated\n", test); return 1; }
        table += "    " + name + ",\n";
    }
    out << table << "};\n" << R"(
int main() {
    Vu0Regs r;
    std::memset(&r, 0, sizeof r);
    r.vf[0].w[3] = 0x3F800000u;
    r.vf[1].w[0] = 0x6666;
    r.vf[1].w[2] = 0x4C;
    static std::uint8_t mem[16384];
    std::memset(mem, 0, sizeof mem);
    std::uint32_t stale = 0xB3;
    std::memcpy(mem + 16, &stale, 4);
    std::memcpy(mem + 24, &stale, 4);
    vu::g_mem = mem;
    kFns[0](r, mem);
    int failed = 0;
    bool ok = vu::g_kicks == 1 && vu::g_value == 0x6666 && vu::g_reg == 0x4C && !vu::g_hops;
    failed += !ok;
    std::printf("%s the pair after XGKICK writes the last qword first: value %X register %X, kicks %u hops %u\n",
                ok ? "ok  " : "FAIL", vu::g_value, vu::g_reg, vu::g_kicks, vu::g_hops);
    vu::g_kicks = vu::g_hops = 0;
    kFns[1](r, mem);
    ok = !vu::g_kicks && vu::g_hops == 1 && vu::g_hop_pc == 0;
    failed += !ok;
    std::printf("%s an unsupported following pair hands XGKICK itself to the interpreter: kicks %u hops %u at %X\n",
                ok ? "ok  " : "FAIL", vu::g_kicks, vu::g_hops, vu::g_hop_pc);
    vu::g_kicks = vu::g_hops = 0;
    kFns[2](r, mem);
    ok = vu::g_kicks == 1 && !vu::g_hops;
    failed += !ok;
    std::printf("%s XGKICK in an E-bit delay slot kicks exactly once before return: kicks %u hops %u\n",
                ok ? "ok  " : "FAIL", vu::g_kicks, vu::g_hops);
    return failed;
}
)";
    return 0;
}
'''

with (contextlib.nullcontext(os.environ['VU_KEEP']) if os.environ.get('VU_KEEP') else tempfile.TemporaryDirectory(prefix='vu-xgkick-')) as tmp:
    tmp = Path(tmp)
    tmp.mkdir(parents=True, exist_ok=True)
    (tmp / 'generator.cpp').write_text(GENERATOR)
    base = [cxx, '-std=c++20', '-w', '-I' + str(root), '-I' + str(root / 'runtime/include')]
    exe = '.exe' if sys.platform == 'win32' else ''
    subprocess.run(base + ['-O1', str(tmp / 'generator.cpp'), str(root / 'runtime/src/vu_jit.cpp'), '-o', str(tmp / ('generator' + exe))], check=True)
    subprocess.run([str(tmp / ('generator' + exe)), str(tmp / 'native.cpp')], check=True)
    subprocess.run(base + ['-O1', str(tmp / 'native.cpp'), '-o', str(tmp / ('native' + exe))], check=True)
    sys.exit(subprocess.run([str(tmp / ('native' + exe))]).returncode)
