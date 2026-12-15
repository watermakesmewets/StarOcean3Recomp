#!/usr/bin/env python3
"""Differential tests for nested VU branch delay slots, without game data.

Every synthetic program runs through the real interpreter and the native
recompiler. All architectural registers, TPC, and data memory must match, and
every case must call its compiled entry. Covered: every conditional branch as
both outer and inner branch, all four taken/not-taken combinations, forward and
backward targets, BAL/JALR links and returns, a three-branch chain, an entry at
the inner branch, E-bit TPC on either branch, and MAC/CLIP/status interactions.

Run from the repository root: python tests/vu_nested_branches.py [clang++]
"""
from pathlib import Path
import contextlib
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CXX = sys.argv[1] if len(sys.argv) > 1 else shutil.which('clang++')
if not CXX:
    sys.exit('no clang++ on the PATH')

CASES_H = r'''
#pragma once
#include "ps2/cpu.hpp"
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace nested {

using Word = std::uint32_t;
constexpr Word kUnop = 0x000002FF, kLnop = 0x8000033C, kEnd = 0x40000000;

struct Init { std::array<std::uint16_t, 16> vi{}; };
struct Case {
    std::string name;
    int unit = 1;
    std::uint32_t entry = 0;
    std::vector<std::uint8_t> code;
    std::vector<Init> runs;
    std::vector<std::uint32_t> peers;
};

inline Word iaddiu(unsigned it, unsigned is, unsigned imm) { return (8u << 25) | (it << 16) | (is << 11) | ((imm & 0x7800u) << 10) | (imm & 0x7FFu); }
inline Word branch(unsigned op, unsigned is, unsigned it, unsigned from, unsigned to) {
    const int offset = (static_cast<int>(to) - static_cast<int>(from) - 8) / 8;
    return (op << 25) | (is << 11) | (it << 16) | (static_cast<unsigned>(offset) & 0x7FFu);
}
inline Word jalr(unsigned it, unsigned is) { return (0x25u << 25) | (is << 11) | (it << 16); }
inline Word jr(unsigned is) { return (0x24u << 25) | (is << 11); }
inline Word fmac(unsigned funct, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { return (dest << 21) | (ft << 16) | (fs << 11) | (fd << 6) | funct; }
inline Word special(unsigned index, unsigned dest, unsigned ft, unsigned fs) { return (dest << 21) | (ft << 16) | (fs << 11) | ((index >> 2) << 6) | (0x3Cu | (index & 3u)); }
inline Word fsand(unsigned it, unsigned imm12) { return (0x16u << 25) | (it << 16) | ((imm12 & 0x800u) << 10) | (imm12 & 0x7FFu); }

inline Case image(std::string name, int unit, std::uint32_t entry) {
    Case c{std::move(name), unit, entry, std::vector<std::uint8_t>(unit ? 16384 : 4096)};
    for (std::uint32_t pc = 0; pc < c.code.size(); pc += 8) {
        std::memcpy(c.code.data() + pc, &kLnop, 4);
        std::memcpy(c.code.data() + pc + 4, &kUnop, 4);
    }
    return c;
}
inline void put(Case &c, std::uint32_t pc, Word lo, Word hi = kUnop) {
    std::memcpy(c.code.data() + pc, &lo, 4);
    std::memcpy(c.code.data() + pc + 4, &hi, 4);
}
inline void end(Case &c, std::uint32_t pc, Word lo = kLnop) {
    put(c, pc, lo, kUnop | kEnd);
    put(c, pc + 8, kLnop);
}
inline void condition(Init &r, unsigned op, bool taken, unsigned is, unsigned it) {
    switch (op) {
    case 0x28: r.vi[is] = taken ? 0 : 1; r.vi[it] = 0; break;
    case 0x29: r.vi[is] = taken ? 1 : 0; r.vi[it] = 0; break;
    case 0x2C: r.vi[is] = taken ? 0xFFFFu : 0; break;
    case 0x2D: r.vi[is] = taken ? 1 : 0; break;
    case 0x2E: r.vi[is] = taken ? 0 : 1; break;
    case 0x2F: r.vi[is] = taken ? 0 : 0xFFFFu; break;
    }
}

inline Case conditional(int unit, unsigned outer, unsigned inner, bool backward = false) {
    const std::uint32_t entry = backward ? 0x600 : 0x100, outer_target = backward ? 0x500 : 0x180, inner_target = backward ? 0x480 : 0x200;
    Case c = image("nested " + std::to_string(outer) + "/" + std::to_string(inner) + (backward ? " backward" : " forward"), unit, entry);
    put(c, entry, branch(outer, 1, 2, entry, outer_target));
    put(c, entry + 8, branch(inner, 3, 4, entry + 8, inner_target));
    put(c, entry + 16, iaddiu(5, 0, 1));
    end(c, entry + 24, iaddiu(6, 0, 1));
    put(c, outer_target, iaddiu(5, 0, 2));
    end(c, outer_target + 8, iaddiu(6, 0, 2));
    end(c, inner_target, iaddiu(7, 0, 1));
    for (unsigned bits = 0; bits < 4; ++bits) {
        Init r;
        condition(r, outer, bits & 1, 1, 2);
        condition(r, inner, bits & 2, 3, 4);
        c.runs.push_back(r);
    }
    return c;
}

inline Case links(int unit, bool outer_bal, bool inner_bal) {
    Case c = image(std::string("nested links ") + (outer_bal ? "BAL" : "IBEQ") + "/" + (inner_bal ? "BAL" : "IBNE"), unit, 0x100);
    put(c, 0x100, outer_bal ? branch(0x21, 0, 15, 0x100, 0x180) : branch(0x28, 1, 0, 0x100, 0x180));
    put(c, 0x108, inner_bal ? branch(0x21, 0, 14, 0x108, 0x200) : branch(0x29, 3, 0, 0x108, 0x200));
    put(c, 0x110, iaddiu(5, 0, 1));
    end(c, 0x118, iaddiu(6, 0, 1));
    put(c, 0x180, iaddiu(5, 0, 2));
    end(c, 0x188, iaddiu(6, 0, 2));
    end(c, 0x200, iaddiu(7, 0, 1));
    for (unsigned bits = 0; bits < 4; ++bits) {
        if (outer_bal && (bits & 1)) continue;
        if (inner_bal && (bits & 2)) continue;
        Init r;
        condition(r, 0x28, bits & 1, 1, 0);
        condition(r, 0x29, bits & 2, 3, 0);
        c.runs.push_back(r);
    }
    return c;
}

inline Case indirect(int unit, bool outer, bool alias = false) {
    Case c = image(std::string("nested ") + (outer ? "outer JALR" : "inner JALR") + (alias ? " alias" : ""), unit, 0x100);
    const unsigned link = outer ? 15 : alias ? 8 : 14;
    put(c, 0x100, outer ? jalr(link, 8) : branch(0x28, 1, 0, 0x100, 0x180));
    put(c, 0x108, outer ? branch(0x29, 3, 0, 0x108, 0x200) : jalr(link, 8));
    put(c, 0x110, iaddiu(5, 0, 1));
    end(c, 0x118, iaddiu(6, 0, 1));
    put(c, 0x180, iaddiu(5, 0, 2));
    put(c, 0x188, jr(link));
    put(c, 0x190, kLnop);
    end(c, 0x200, iaddiu(7, 0, 1));
    c.peers = {0x180};
    for (unsigned bits = 0; bits < 4; ++bits) {
        if (outer && (bits & 1)) continue;
        if (!outer && (bits & 2)) continue;
        Init r;
        condition(r, 0x28, bits & 1, 1, 0);
        condition(r, 0x29, bits & 2, 3, 0);
        r.vi[8] = 0x180 / 8;
        c.runs.push_back(r);
    }
    return c;
}

inline Case ending_branch(int unit, bool outer) {
    Case c = image(outer ? "outer branch E bit" : "inner branch E bit", unit, 0x100);
    put(c, 0x100, branch(0x28, 1, 2, 0x100, 0x180), kUnop | (outer ? kEnd : 0));
    put(c, 0x108, branch(0x29, 3, 4, 0x108, 0x200), kUnop | (outer ? 0 : kEnd));
    put(c, 0x110, iaddiu(5, 0, 1));
    end(c, 0x118, iaddiu(6, 0, 1));
    put(c, 0x180, iaddiu(5, 0, 2));
    end(c, 0x188, iaddiu(6, 0, 2));
    end(c, 0x200, iaddiu(7, 0, 1));
    for (unsigned bits = 0; bits < 4; ++bits) {
        Init r;
        condition(r, 0x28, bits & 1, 1, 2);
        condition(r, 0x29, bits & 2, 3, 4);
        c.runs.push_back(r);
    }
    return c;
}

inline Case chain(int unit) {
    Case c = image("three nested branches", unit, 0x300);
    put(c, 0x300, branch(0x28, 1, 0, 0x300, 0x380));
    put(c, 0x308, branch(0x29, 3, 0, 0x308, 0x400));
    put(c, 0x310, iaddiu(9, 0, 1));
    end(c, 0x318);
    put(c, 0x380, branch(0x2D, 5, 0, 0x380, 0x480));
    put(c, 0x388, iaddiu(7, 0, 1));
    end(c, 0x390, iaddiu(10, 0, 1));
    put(c, 0x400, iaddiu(6, 0, 1));
    end(c, 0x408, iaddiu(11, 0, 1));
    end(c, 0x480, iaddiu(8, 0, 1));
    for (unsigned bits = 0; bits < 8; ++bits) {
        Init r;
        r.vi[1] = bits & 1 ? 0 : 1;
        r.vi[3] = bits & 2 ? 1 : 0;
        r.vi[5] = bits & 4 ? 1 : 0;
        c.runs.push_back(r);
    }
    return c;
}

inline std::vector<Case> cases() {
    constexpr unsigned ops[] = {0x28, 0x29, 0x2C, 0x2D, 0x2E, 0x2F};
    std::vector<Case> out;
    for (int unit = 0; unit < 2; ++unit) {
        for (unsigned outer : ops)
            for (unsigned inner : ops) out.push_back(conditional(unit, outer, inner));
        for (unsigned op : ops) out.push_back(conditional(unit, op, op, true));
        for (bool outer : {false, true})
            for (bool inner : {false, true}) out.push_back(links(unit, outer, inner));
        out.push_back(chain(unit));
        out.push_back(ending_branch(unit, true));
        out.push_back(ending_branch(unit, false));
        Case flags = conditional(unit, 0x28, 0x29);
        flags.name = "nested MAC CLIP STATUS";
        put(flags, 0x100, branch(0x28, 1, 2, 0x100, 0x180), fmac(0x28, 15, 6, 1, 2));
        put(flags, 0x108, branch(0x29, 3, 4, 0x108, 0x200), special(0x1F, 14, 0, 1));
        put(flags, 0x180, iaddiu(5, 0, 2), fmac(0x2C, 15, 7, 1, 2));
        end(flags, 0x200, fsand(10, 0xFFF));
        out.push_back(std::move(flags));
    }
    Case entry = conditional(1, 0x28, 0x29);
    entry.name = "entry at inner branch";
    entry.entry = 0x108;
    entry.runs.erase(entry.runs.begin(), entry.runs.begin() + 2);
    out.push_back(std::move(entry));
    out.push_back(indirect(1, false));
    out.push_back(indirect(1, false, true));
    out.push_back(indirect(0, false));
    out.push_back(indirect(0, true));
    return out;
}

inline void initialize(ps2::Vu0Regs &r, const Init &init) {
    r = ps2::Vu0Regs{};
    r.vf[0].w[3] = 0x3F800000u;
    for (unsigned k = 0; k < 4; ++k) {
        r.vf[1].w[k] = 0x40000000u;
        r.vf[2].w[k] = 0xC0000000u;
    }
    for (unsigned k = 0; k < 16; ++k) r.vi[k] = init.vi[k];
}

}
'''

GENERATOR = r'''
#define main vurecomp_main
#include "recomp/vurecomp_gen.cpp"
#undef main
#include "cases.h"

int main(int, char **argv) {
    const fs::path out = argv[1];
    const auto cases = nested::cases();
    std::string bodies, wrappers, table;
    for (std::size_t i = 0; i < cases.size(); ++i) {
        const auto &c = cases[i];
        const std::uint64_t key = ps2::vurecomp::key_of(c.unit, c.code, c.entry);
        Program p{key, c.entry, c.code, c.unit};
        std::vector<Program> peers;
        for (std::uint32_t entry : c.peers) peers.push_back(Program{ps2::vurecomp::key_of(c.unit, c.code, entry), entry, c.code, c.unit});
        std::string name;
        const std::string body = generate(p, name, &peers);
        if (name.empty() || body.empty()) {
            std::fprintf(stderr, "case %zu (%s, unit %d): not translated\n", i, c.name.c_str(), c.unit);
            return 1;
        }
        bodies += body;
        wrappers += std::format("void w{}(ps2::Vu0Regs &r, std::uint8_t *mem) {{ ++g_compiled_calls; {}(r, mem); }}\n", i, name);
        table += std::format("    {{0x{:016X}ull, w{}, {}}},\n", key, i, c.unit);
    }
    std::ofstream(out / "compiled.cpp") << "#include \"ps2/vu_ops.hpp\"\n#include <cstdio>\n\nnamespace gen {\nusing namespace ps2;\nusing namespace ps2::vuops;\n"
                                        << "unsigned long long g_compiled_calls;\n" << bodies << wrappers
                                        << "extern const ps2::vu::Program kPrograms[];\nconst ps2::vu::Program kPrograms[] = {\n" << table
                                        << "};\nextern const unsigned kProgramCount;\nconst unsigned kProgramCount = " << cases.size() << ";\n}\n";
    std::printf("generated %zu nested-branch differential programs\n", cases.size());
    return 0;
}
'''

RUN = r'''
#include "cases.h"
#include "hw.hpp"
#include "gs/gif.hpp"
#include "gs/queue.hpp"
#include "ps2/system.hpp"
#include "ps2/vu_ops.hpp"
#include "vu_micro.hpp"
#include <cstdio>

namespace ps2 {
alignas(64) std::uint8_t g_vu0_code[4096], g_vu0_mem[4096], g_vu1_code[16384], g_vu1_mem[16384];
Cpu g_cpu;
Options g_options;
namespace gif { void transfer(int, const std::uint8_t *, std::uint32_t) {} void end_runaway_kick(std::uint32_t) {} }
namespace gs::queue {
Ring &vu() { static Ring ring; return ring; }
Role &role() { static Role r = Role::Emulation; return r; }
bool vu_active() { return false; }
void Ring::post(Type, std::uint32_t, std::uint32_t, const void *, std::uint32_t) {}
}
}
namespace gen { extern const ps2::vu::Program kPrograms[]; extern const unsigned kProgramCount; extern unsigned long long g_compiled_calls; }

using namespace ps2;
using nested::Case;
namespace ps2::vu { void run_fast(int, std::uint32_t); void run_reference(int, std::uint32_t); extern std::uint64_t g_vu0_restarts; }

static Vu0Regs run(const Case &c, const nested::Init &init, std::vector<std::uint8_t> &memory, bool compiled = true) {
    std::uint8_t *code = c.unit ? g_vu1_code : g_vu0_code, *data = c.unit ? g_vu1_mem : g_vu0_mem;
    std::memcpy(code, c.code.data(), c.code.size());
    std::memset(data, 0, c.code.size());
    vu::code_changed(c.unit);
    initialize(vu::regs(c.unit), init);
    if (compiled) vu::run(c.unit, c.entry);
    else if (c.unit) vu::run_fast(c.unit, c.entry);
    else vu::run_reference(c.unit, c.entry);
    memory.assign(data, data + c.code.size());
    return vu::regs(c.unit);
}

int main() {
    const auto cases = nested::cases();
    std::vector<std::vector<Vu0Regs>> want_regs(cases.size());
    std::vector<std::vector<std::vector<std::uint8_t>>> want_mem(cases.size());
    for (std::size_t i = 0; i < cases.size(); ++i)
        for (const auto &init : cases[i].runs) {
            std::vector<std::uint8_t> memory;
            want_regs[i].push_back(run(cases[i], init, memory, false));
            want_mem[i].push_back(std::move(memory));
        }
    vu::register_programs(gen::kPrograms, gen::kProgramCount);
    int failed = 0;
    unsigned runs = 0;
    for (std::size_t i = 0; i < cases.size(); ++i) {
        bool ok = true;
        for (std::size_t k = 0; k < cases[i].runs.size(); ++k) {
            std::vector<std::uint8_t> memory;
            gen::g_compiled_calls = 0;
            const std::uint64_t restarts = vu::g_vu0_restarts;
            const Vu0Regs got = run(cases[i], cases[i].runs[k], memory);
            const bool restarted = vu::g_vu0_restarts != restarts;
            const std::uint8_t *code = cases[i].unit ? g_vu1_code : g_vu0_code;
            const std::uint32_t mask = cases[i].unit ? 16383u : 4095u;
            const std::uint64_t key = cases[i].unit ? vu::program_key_moved(code, vu::reachable(code, mask, cases[i].entry), cases[i].entry, mask)
                                                    : vu::program_key(code, vu::reachable(code, mask, cases[i].entry), cases[i].entry);
            const bool same = std::memcmp(&got, &want_regs[i][k], sizeof got) == 0 && memory == want_mem[i][k];
            ok = ok && same && !restarted && key == gen::kPrograms[i].key && gen::g_compiled_calls != 0;
            ++runs;
            if (!same || restarted || key != gen::kPrograms[i].key || !gen::g_compiled_calls) {
                const Vu0Regs &want = want_regs[i][k];
                std::printf("FAIL %s run %zu: tpc %04X/%04X mac %04X/%04X status %03X/%03X clip %06X/%06X vi5 %04X/%04X vi6 %04X/%04X vi7 %04X/%04X key %016llX/%016llX calls %llu\n",
                            cases[i].name.c_str(), k, got.tpc, want.tpc, got.mac, want.mac, got.status, want.status, got.clip, want.clip,
                            got.vi[5], want.vi[5], got.vi[6], want.vi[6], got.vi[7], want.vi[7], (unsigned long long)key,
                            (unsigned long long)gen::kPrograms[i].key, gen::g_compiled_calls);
            }
        }
        std::printf("%s unit %d %s (%zu runs)\n", ok ? "ok  " : "FAIL", cases[i].unit, cases[i].name.c_str(), cases[i].runs.size());
        failed += !ok;
    }
    std::printf("%s: %u interpreted/recompiled runs, %zu programs\n", failed ? "FAILED" : "all passed", runs, cases.size());
    return failed ? 1 : 0;
}
'''

STUBS = ('#include <atomic>\n#include <vector>\n#include "ps2/vu_live.hpp"\n'
         'namespace ps2 { std::uint64_t frame_count() { return 0; } bool halted() { return false; } '
         'namespace vif { std::uint32_t itop(int) { return 0; } void describe_vu1() {} } '
         'namespace vu::live { std::atomic<bool> g_ready{false}; bool active() { return false; } void note_call(std::uint64_t) {} '
         'std::vector<Program> take() { return {}; } void unknown(std::uint64_t, std::uint32_t, const std::uint8_t *) {} } }\n')


def compile_(*args):
    result = subprocess.run(args, cwd=ROOT, capture_output=True, text=True)
    if result.returncode:
        sys.exit(result.stderr or 'compile failed')


with (contextlib.nullcontext(os.environ['VU_KEEP']) if os.environ.get('VU_KEEP') else tempfile.TemporaryDirectory(prefix='vu-nested-')) as tmp:
    tmp = Path(tmp)
    tmp.mkdir(parents=True, exist_ok=True)
    (tmp / 'cases.h').write_text(CASES_H)
    (tmp / 'generator.cpp').write_text(GENERATOR)
    (tmp / 'run.cpp').write_text(STUBS + RUN)
    base = [CXX, '-std=c++20', '-I.', '-Iruntime/include', f'-I{tmp}']
    exe = '.exe' if sys.platform == 'win32' else ''
    compile_(*base, '-O1', str(tmp / 'generator.cpp'), 'runtime/src/vu_jit.cpp', '-o', str(tmp / ('generator' + exe)))
    result = subprocess.run([str(tmp / ('generator' + exe)), str(tmp)], cwd=ROOT, capture_output=True, text=True)
    sys.stdout.write(result.stdout)
    if result.returncode:
        sys.exit(result.stderr or 'generation failed')
    compile_(*base, '-O1', '-w', '-Iruntime/src', str(tmp / 'run.cpp'), str(tmp / 'compiled.cpp'),
             'runtime/src/vu_micro.cpp', 'runtime/src/vu_jit_web.cpp', '-o', str(tmp / ('run' + exe)))
    sys.exit(subprocess.run([str(tmp / ('run' + exe))], cwd=ROOT).returncode)
