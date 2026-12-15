// No game data: damaged or crafted input from a disc image must be refused cleanly, never crash, over-read, allocate gigabytes
// or loop for ever. Covers the ISO 9660 directory walk (disc.cpp), reading a whole file from the disc (iop/cdvd.cpp), the IOP
// module loader (iop/kernel.cpp) and the boot ELF loader (system.cpp), each with tiny hand-made images, plus one valid image of
// each kind that must still load as before. Disc-change tests use real IOP/EE read jobs, v11/v10 state streams and recorded
// swap/insert operations: no read may complete against another medium, and a replay must reproduce every insert.
// Build: ninja ps2discinputtest, run build/.../ps2discinputtest (prints "disc input: 0 failed").
#include "eerecomp_gen.hpp"
#include "elf.hpp"
#include "iop/iop.hpp"
#include "iop/kernel.hpp"
#include "iop/sif.hpp"
#include "ps2/disc.hpp"
#include "ps2/disc_bundle.hpp"
#include "ps2/memory.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace ps2::iop::kernel {
std::vector<std::uint8_t> read_disc_file(const std::string &path);
}

namespace ps2::quick {
void change_disc_at(std::uint64_t frame);
void disc_state_at(ps2::state::Stream &s, std::uint64_t frame);
void replay_disc_at(std::uint64_t frame);
void record_stop();
}

namespace {
namespace disc = ps2::disc;
namespace iop = ps2::iop;

int failed = 0, checks = 0;
void check(bool ok, const char *message) {
    ++checks;
    if (!ok) { ++failed; std::fprintf(stderr, "FAIL: %s\n", message); }
}

template <typename T> void put(std::vector<std::uint8_t> &v, std::size_t at, T value) { std::memcpy(v.data() + at, &value, sizeof value); }

// ---- ISO 9660 (ECMA-119): a primary volume descriptor at sector 16, directory records of 33 bytes plus the name ----

constexpr std::uint32_t kSectors = 64;

std::vector<std::uint8_t> image(std::uint32_t root_lba, std::uint32_t root_size) {
    std::vector<std::uint8_t> img(kSectors * disc::kSector);
    std::uint8_t *pvd = img.data() + 16 * disc::kSector;
    std::memcpy(pvd, "\x01" "CD001\x01", 7);
    std::memcpy(pvd + 80, &kSectors, 4);          // volume space size: no second layer to look for
    std::memcpy(pvd + 156 + 2, &root_lba, 4);     // the root directory record: extent ...
    std::memcpy(pvd + 156 + 10, &root_size, 4);   // ... and data length
    return img;
}

// Writes one directory record at byte `at` and returns the offset after it.
std::size_t record(std::vector<std::uint8_t> &img, std::size_t at, std::uint32_t lba, std::uint32_t size, bool dir, const std::string &name,
                   int length_override = -1) {
    const std::size_t length = (33 + name.size() + 1) & ~std::size_t{1};
    img[at] = static_cast<std::uint8_t>(length_override >= 0 ? length_override : length);
    put(img, at + 2, lba);
    put(img, at + 10, size);
    img[at + 25] = dir ? 2 : 0;
    img[at + 32] = static_cast<std::uint8_t>(name.size());
    std::memcpy(img.data() + at + 33, name.data(), name.size());
    return at + length;
}

std::size_t dots(std::vector<std::uint8_t> &img, std::size_t at, std::uint32_t self, std::uint32_t parent) {
    at = record(img, at, self, disc::kSector, true, std::string(1, '\0'));
    return record(img, at, parent, disc::kSector, true, std::string(1, '\1'));
}

void open_image(const std::vector<std::uint8_t> &img, const char *name) {
    disc::open(name, img.size(), [&img](std::uint64_t offset, void *out, std::size_t bytes) -> std::size_t {
        if (offset >= img.size()) return 0;
        const std::size_t n = std::min<std::size_t>(bytes, img.size() - offset);
        std::memcpy(out, img.data() + offset, n);
        return n;
    });
}

void disc_tests() {
    const std::size_t S = disc::kSector;
    {   // a valid image: a file in the root and one in a sub-directory
        auto img = image(20, S);
        std::size_t at = dots(img, 20 * S, 20, 20);
        at = record(img, at, 30, 100, false, "SYSTEM.CNF;1");
        record(img, at, 21, S, true, "DATA");
        at = dots(img, 21 * S, 21, 20);
        record(img, at, 31, 5000, false, "A.BIN;1");
        std::memcpy(img.data() + 30 * S, "BOOT2 = cdrom0:\\X;1", 19);
        open_image(img, "valid.iso");
        const auto cnf = disc::find("cdrom0:\\SYSTEM.CNF;1");
        check(cnf && cnf->sector == 30 && cnf->size == 100 && !cnf->directory, "valid image: SYSTEM.CNF is found");
        const auto a = disc::find("cdrom0:\\DATA\\A.BIN;1");
        check(a && a->sector == 31 && a->size == 5000, "valid image: a file in a sub-directory is found");
        const auto data = iop::kernel::read_disc_file("cdrom0:\\SYSTEM.CNF;1");
        check(data.size() == 100 && std::memcmp(data.data(), "BOOT2", 5) == 0, "valid image: a whole file reads back");
    }
    {   // directories that point back at the root: 40 of them, which used to be followed 40^16 times
        auto img = image(20, S);
        std::size_t at = dots(img, 20 * S, 20, 20);
        for (int i = 0; i < 40; ++i) {
            char name[8];
            std::snprintf(name, sizeof name, "D%02d", i);
            at = record(img, at, 20, S, true, name);
        }
        const auto started = std::chrono::steady_clock::now();
        open_image(img, "loop.iso");
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        check(s < 5.0, "looping directories: indexing ends at once");
        check(disc::find("D00").has_value() && disc::find("D39").has_value(), "looping directories: the entries themselves are indexed");
    }
    {   // the last record of the directory says it is longer than what is left of the directory's sector
        auto img = image(20, S);
        std::size_t at = dots(img, 20 * S, 20, 20);
        at = record(img, at, 30, 10, false, "GOOD.BIN;1");
        while (at < S * 21 - 120) at = record(img, at, 31, 10, false, "F");  // fill the sector with small records (a zero length skips to the next sector)
        record(img, at, 31, 10, false, "BAD", 200);                          // less than 120 bytes before the end, says 200 bytes
        open_image(img, "long-record.iso");
        check(disc::find("GOOD.BIN").has_value(), "record past the end: the records before it are indexed");
        check(!disc::find("BAD").has_value(), "record past the end: it is refused");
    }
    {   // a record whose name length runs past its own length (and past the buffer)
        auto img = image(20, S);
        std::size_t at = dots(img, 20 * S, 20, 20);
        at = record(img, at, 30, 10, false, "GOOD.BIN;1");
        while (at < S * 21 - 68) at = record(img, at, 31, 10, false, "F");
        const std::size_t bad = at;
        record(img, bad, 31, 10, false, "B");
        img[bad] = 34;
        img[bad + 32] = 200;
        open_image(img, "long-name.iso");
        check(disc::find("GOOD.BIN").has_value(), "name past the record: the records before it are indexed");
        check(disc::find("GOOD.BIN") && disc::find("B") == std::nullopt, "name past the record: it is refused");
    }
    {   // a root directory of almost 4 GiB: the sector count used to wrap to 0, then the walk read past an empty buffer
        auto img = image(20, 0xFFFFF900u);
        dots(img, 20 * S, 20, 20);
        open_image(img, "huge-dir.iso");
        check(true, "huge directory: no crash");
    }
    {   // a sub-directory of 1 GiB: refused instead of allocated
        auto img = image(20, S);
        std::size_t at = dots(img, 20 * S, 20, 20);
        at = record(img, at, 21, 0x40000000u, true, "BIG");
        record(img, at, 30, 10, false, "AFTER.BIN;1");
        open_image(img, "big-dir.iso");
        check(disc::find("AFTER.BIN").has_value(), "big sub-directory: the walk goes on after it");
    }
    {   // a file of 4 GiB - 1: the size used to wrap, then the vector was grown to 4 GiB
        auto img = image(20, S);
        std::size_t at = dots(img, 20 * S, 20, 20);
        record(img, at, 30, 0xFFFFFFFFu, false, "HUGE.IRX;1");
        open_image(img, "huge-file.iso");
        check(disc::find("HUGE.IRX").has_value(), "huge file: it is in the index");
        check(iop::kernel::read_disc_file("cdrom0:\\HUGE.IRX;1").empty(), "huge file: reading it whole is refused");
    }
}

// ---- IOP modules (IRX): an ELF with an iopmod program header (type 0x70000080) and one PT_LOAD ----

struct Irx {
    std::uint32_t phoff = 52, iopmod_off = 0x80, load_off = 0x100, filesz = 0x200, memsz = 0x200;
    std::uint32_t text = 0x200, data = 0, bss = 0;
    std::uint32_t shoff = 0, rel_off = 0, rel_size = 0;
    std::uint16_t shnum = 0;
};

std::vector<std::uint8_t> irx(const Irx &m) {
    std::vector<std::uint8_t> elf(0x400);
    std::memcpy(elf.data(), "\177ELF\1\1\1", 7);
    put(elf, 16, std::uint16_t{0xFF80}); put(elf, 18, std::uint16_t{8}); put(elf, 20, 1u);
    put(elf, 28, m.phoff); put(elf, 32, m.shoff); put(elf, 40, std::uint16_t{52}); put(elf, 42, std::uint16_t{32});
    put(elf, 44, std::uint16_t{2}); put(elf, 46, std::uint16_t{40}); put(elf, 48, m.shnum);
    put(elf, 52, 0x70000080u); put(elf, 56, m.iopmod_off);
    put(elf, 84, 1u); put(elf, 88, m.load_off); put(elf, 100, m.filesz); put(elf, 104, m.memsz);
    put(elf, 0x84, 0x1E0u);  // the iopmod record: entry, gp, text, data, bss sizes
    put(elf, 0x8C, m.text); put(elf, 0x90, m.data); put(elf, 0x94, m.bss);
    put(elf, 0x100 + 0x1E0, 0x03E00008u);  // jr ra
    if (m.shnum) { put(elf, 0x300 + 4, 9u); put(elf, 0x300 + 16, m.rel_off); put(elf, 0x300 + 20, m.rel_size); }
    return elf;
}

void irx_tests() {
    iop::reset();
    check(iop::load_module_buffer(irx({}), "valid.irx", "") >= 0, "valid module: loads");
    {
        Irx m; m.shoff = 0x300; m.shnum = 1; m.rel_off = 0x380; m.rel_size = 8;
        check(iop::load_module_buffer(irx(m), "valid-rel.irx", "") >= 0, "valid module with a relocation table: loads");
    }
    const auto refused = [](const Irx &m, const char *message) { check(iop::load_module_buffer(irx(m), "bad.irx", "") == -1, message); };
    { Irx m; m.phoff = 0xFFFFFF00u; refused(m, "program headers past the end: refused"); }
    { Irx m; m.iopmod_off = 0xFFFFFFF0u; refused(m, "iopmod record past the end: refused"); }
    { Irx m; m.memsz = 0x10; m.text = 0x10; refused(m, "file size larger than the module's memory: refused"); }
    { Irx m; m.filesz = 0x10000; m.memsz = 0x10000; m.text = 0x10000; refused(m, "contents past the end of the file: refused"); }
    { Irx m; m.load_off = 0xFFFFFF00u; refused(m, "contents offset past the end: refused"); }
    { Irx m; m.text = 0xFFFFFFC0u; refused(m, "sizes that wrap round 4 GiB: refused"); }
    { Irx m; m.text = 0x00300000u; refused(m, "a module larger than IOP memory: refused"); }
    { Irx m; m.shoff = 0xFFFFFF00u; m.shnum = 1; refused(m, "section headers past the end: refused"); }
    { Irx m; m.shoff = 0x300; m.shnum = 1; m.rel_off = 0x7FFFFFF0u; m.rel_size = 0x80; refused(m, "relocation table past the end: refused"); }
    { Irx m; m.shoff = 0x300; m.shnum = 1; m.rel_off = 0x380; m.rel_size = 0xFFFFFFF8u; refused(m, "relocation table too long: refused"); }
    check(iop::load_module_buffer(irx({}), "valid-again.irx", "") >= 0, "valid module after the refused ones: loads");
}

// ---- booting directly from SYSTEM.CNF in an ISO ----

struct BootDisc {
    std::vector<std::uint8_t> bytes;
    std::size_t cnf_record, elf_record;
};

BootDisc boot_disc(const std::string &cnf) {
    BootDisc out{image(20, disc::kSector), 0, 0};
    auto at = dots(out.bytes, 20 * disc::kSector, 20, 20);
    out.cnf_record = at;
    at = record(out.bytes, at, 30, static_cast<std::uint32_t>(cnf.size()), false, "SYSTEM.CNF;1");
    out.elf_record = at;
    record(out.bytes, at, 31, 53, false, "BOOT.ELF;1");
    std::memcpy(out.bytes.data() + 30 * disc::kSector, cnf.data(), cnf.size());
    std::memcpy(out.bytes.data() + 31 * disc::kSector, "\177ELF\1\1\1", 7);
    return out;
}

void boot_disc_tests() {
    const std::string cnf = "BOOT2 = cdrom0:\\BOOT.ELF;1\r\nVER = 1.00\r\n";
    auto valid = boot_disc(cnf);
    open_image(valid.bytes, "boot.iso");
    std::string program, why;
    std::vector<std::uint8_t> elf;
    check(disc::read_boot_elf(program, elf, why) && program == "cdrom0:\\BOOT.ELF;1" && elf.size() == 53 && why.empty(),
          "ISO boot: BOOT2 path and exact ELF bytes, excluding sector padding");
    auto padded = boot_disc(std::string("\xEF\xBB\xBF\tboot2\t=\tcdrom0:\\BOOT.ELF;1 \n") + '\0' + "trailing padding");
    open_image(padded.bytes, "padded-cnf.iso");
    check(disc::read_boot_elf(program, elf, why) && elf.size() == 53, "ISO boot: BOM, mixed case, tabs, LF and NUL padding");
    auto relative = boot_disc("BOOT2 = BOOT.ELF;1\n");
    open_image(relative.bytes, "relative-boot.iso");
    check(disc::read_boot_elf(program, elf, why) && program == "cdrom0:\\BOOT.ELF;1",
          "ISO boot: relative BOOT2 becomes a guest disc path without duplicating ;1");
    const auto refuse = [&](BootDisc &bad, const char *what) {
        open_image(bad.bytes, "bad-boot.iso");
        program = "stale";
        elf.assign(4, 0xFF);
        check(!disc::read_boot_elf(program, elf, why) && program.empty() && elf.empty() && !why.empty(), what);
    };
    { auto bad = valid; bad.bytes[bad.cnf_record + 33] = 'X'; refuse(bad, "ISO boot: missing SYSTEM.CNF"); }
    { auto bad = valid; bad.bytes[bad.cnf_record + 25] = 2; refuse(bad, "ISO boot: SYSTEM.CNF is a directory"); }
    { auto bad = boot_disc("BOOT = cdrom0:\\BOOT.ELF;1\n"); refuse(bad, "ISO boot: missing BOOT2"); }
    { auto bad = boot_disc("BOOT2 = \t\r\n"); refuse(bad, "ISO boot: empty BOOT2"); }
    { auto bad = boot_disc("BOOT2 = host:BOOT.ELF\n"); refuse(bad, "ISO boot: host path is not opened"); }
    { auto bad = valid; bad.bytes[bad.elf_record + 33] = 'X'; refuse(bad, "ISO boot: missing boot program"); }
    { auto bad = valid; bad.bytes[bad.elf_record + 25] = 2; refuse(bad, "ISO boot: boot program is a directory"); }
    { auto bad = valid; bad.bytes[31 * disc::kSector] = 0; refuse(bad, "ISO boot: invalid ELF magic"); }
    { auto bad = valid; put(bad.bytes, bad.elf_record + 10, 51u); refuse(bad, "ISO boot: truncated ELF header"); }
    { auto bad = valid; put(bad.bytes, bad.cnf_record + 10, 65537u); refuse(bad, "ISO boot: configuration allocation is bounded"); }
    { auto bad = valid; put(bad.bytes, bad.elf_record + 10, 0xFFFFFFFFu); refuse(bad, "ISO boot: ELF allocation is bounded"); }
    { auto bad = valid; put(bad.bytes, bad.elf_record + 2, 0xFFFFFFFFu); refuse(bad, "ISO boot: ELF extent outside the image"); }
    disc::open("short-boot.iso", valid.bytes.size(), [&valid](std::uint64_t offset, void *out, std::size_t bytes) -> std::size_t {
        if (offset >= valid.bytes.size()) return 0;
        auto count = std::min<std::size_t>(bytes, valid.bytes.size() - offset);
        if (offset == 31 * disc::kSector && count) --count;
        std::memcpy(out, valid.bytes.data() + offset, count);
        return count;
    });
    check(!disc::read_boot_elf(program, elf, why) && why.find("short read") != std::string::npos,
          "ISO boot: a positive but short reader result is refused");
    auto nested = image(20, disc::kSector);
    const std::string nested_cnf = "BOOT2=cdrom0:\\DIR\\BOOT.ELF;1\n";
    auto at = dots(nested, 20 * disc::kSector, 20, 20);
    at = record(nested, at, 30, static_cast<std::uint32_t>(nested_cnf.size()), false, "SYSTEM.CNF;1");
    record(nested, at, 21, disc::kSector, true, "DIR");
    at = dots(nested, 21 * disc::kSector, 21, 20);
    record(nested, at, 31, 53, false, "BOOT.ELF;1");
    std::memcpy(nested.data() + 30 * disc::kSector, nested_cnf.data(), nested_cnf.size());
    std::memcpy(nested.data() + 31 * disc::kSector, "\177ELF\1\1\1", 7);
    open_image(nested, "nested-boot.iso");
    check(disc::read_boot_elf(program, elf, why) && program == "cdrom0:\\DIR\\BOOT.ELF;1", "ISO boot: program in a sub-directory");
}

// ---- the boot ELF: PT_LOAD segments copied into the 32 MiB of EE memory ----

struct Segment { std::uint32_t offset = 0x100, vaddr = 0x00100000, filesz = 0x10, memsz = 0x40; };

// The file holds the segment `s`, and after it `last` when given (a second program header at 84, like the empty entry that ends
// some retail boot ELFs).
bool boot(const Segment &s, std::uint32_t phoff, std::uint32_t &entry, const Segment *last = nullptr) {
    std::vector<std::uint8_t> elf(0x200);
    std::memcpy(elf.data(), "\177ELF\1\1\1", 7);
    put(elf, 24, 0x00100008u); put(elf, 28, phoff); put(elf, 42, std::uint16_t{32}); put(elf, 44, static_cast<std::uint16_t>(last ? 2 : 1));
    put(elf, 52, 1u); put(elf, 56, s.offset); put(elf, 60, s.vaddr); put(elf, 68, s.filesz); put(elf, 72, s.memsz);
    if (last) { put(elf, 84, 1u); put(elf, 88, last->offset); put(elf, 92, last->vaddr); put(elf, 100, last->filesz); put(elf, 104, last->memsz); }
    for (int i = 0; i < 16; ++i) elf[0x100 + i] = static_cast<std::uint8_t>(0xA0 + i);
    const auto path = std::filesystem::temp_directory_path() / "ps2-disc-input-test.elf";
    { std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(elf.data()), static_cast<std::streamsize>(elf.size())); }
    const bool ok = ps2::load_elf(path.string(), entry);
    std::filesystem::remove(path);
    return ok;
}
bool boot(const Segment &s, std::uint32_t phoff = 52) { std::uint32_t entry = 0; return boot(s, phoff, entry); }

void elf_tests() {
    std::memset(ps2::g_ram + 0x100000, 0xEE, 0x80);
    std::uint32_t entry = 0;
    check(boot({}, 52, entry) && entry == 0x00100008u, "valid boot ELF: loads");
    check(ps2::g_ram[0x100000] == 0xA0 && ps2::g_ram[0x10000F] == 0xAF && ps2::g_ram[0x100010] == 0 && ps2::g_ram[0x10003F] == 0 &&
          ps2::g_ram[0x100040] == 0xEE, "valid boot ELF: contents copied, the rest of the segment cleared, nothing more");
    { Segment s; s.memsz = 0xFFF00000u; check(!boot(s), "boot ELF memory size that wraps: refused"); }
    { Segment s; s.offset = 0xFFFFFFF0u; s.filesz = 0x20; s.memsz = 0x20; check(!boot(s), "boot ELF file offset that wraps: refused"); }
    { Segment s; s.vaddr = ps2::kRamSize - 0x10; s.filesz = 0x100; s.memsz = 0x10; check(!boot(s), "boot ELF contents past the end of memory: refused"); }
    check(!boot({}, 0xFFFFFF00u), "boot ELF program headers past the end: refused");

    // The empty entry that ends the boot ELFs of Pro Evolution Soccer 2 and 2008 (as the tester reported them): no contents,
    // 0x800 bytes, wholly past the 32 MiB of memory. Built here without a disc.
    for (const std::uint32_t at : {0x03000000u, 0x04000000u}) {
        char name[96];
        std::uint8_t *const guard = ps2::g_ram + ps2::kRamSize;    // the bytes just past the end of memory must stay as they are
        std::memset(ps2::g_ram + 0x100000, 0xEE, 0x80);
        std::memset(guard, 0x5A, 64);
        Segment empty; empty.vaddr = at; empty.filesz = 0; empty.memsz = 0x800; empty.offset = 0;
        entry = 0;
        std::snprintf(name, sizeof name, "boot ELF with an empty segment at 0x%08X: loads", at);
        check(boot({}, 52, entry, &empty) && entry == 0x00100008u, name);
        std::snprintf(name, sizeof name, "boot ELF with an empty segment at 0x%08X: the real segment copied, nothing else touched", at);
        bool guard_ok = true;
        for (int i = 0; i < 64; ++i) guard_ok = guard_ok && guard[i] == 0x5A;
        check(ps2::g_ram[0x100000] == 0xA0 && ps2::g_ram[0x10000F] == 0xAF && ps2::g_ram[0x100010] == 0 && ps2::g_ram[0x10003F] == 0 &&
              ps2::g_ram[0x100040] == 0xEE && guard_ok, name);
        Segment real = empty; real.filesz = 0x10;               // contents outside memory
        std::snprintf(name, sizeof name, "boot ELF with contents at 0x%08X: refused", at);
        check(!boot({}, 52, entry, &real), name);
        real = empty; real.offset = 0x100; real.filesz = 0x10;
        std::snprintf(name, sizeof name, "boot ELF with contents at 0x%08X listed first: refused", at);
        check(!boot(real, 52, entry), name);
    }
    // Starting inside memory and running past its end stays refused, with or without contents.
    { Segment e; e.vaddr = ps2::kRamSize - 0x400; e.filesz = 0; e.memsz = 0x800; check(!boot({}, 52, entry, &e), "boot ELF empty segment that straddles the end of memory: refused"); }
    { Segment e; e.vaddr = ps2::kRamSize - 0x400; e.filesz = 0; e.memsz = 0xFFFFFFF0u; check(!boot({}, 52, entry, &e), "boot ELF empty segment from inside memory, size that wraps: refused"); }
    // Wholly outside: nothing is written, whatever the size says.
    { Segment e; e.vaddr = 0xFFFFFF00u; e.filesz = 0; e.memsz = 0x800; check(boot({}, 52, entry, &e), "boot ELF empty segment at the top of the address space: ignored"); }
    { Segment e; e.vaddr = ps2::kRamSize; e.filesz = 0; e.memsz = 0x800; check(boot({}, 52, entry, &e), "boot ELF empty segment right at the end of memory: ignored"); }

    // The static translator and code-window scanner apply the same bounds: ignore empty or out-of-RAM segments
    // (Champions of Norrath's 0-byte entry at 0, PES 6's 0x03000000, Onimusha's 0x03800000, WRC 3's 0x70000000) and
    // bound 16 KiB window stepping by each overlay slot's extent (Yu-Gi-Oh! Duelists of the Roses's 833 overlay headers
    // sharing a 32 KiB slot at 0x01E00000).
    {
        std::vector<std::uint8_t> elf(52 + 56 * 32 + 0x100);
        std::memcpy(elf.data(), "\177ELF\1\1\1", 7);
        put(elf, 24, 0x00100008u); put(elf, 28, 52u); put(elf, 42, std::uint16_t{32}); put(elf, 44, std::uint16_t{56});
        const auto add_ph = [&](std::size_t idx, std::uint32_t off, std::uint32_t vaddr, std::uint32_t filesz, std::uint32_t memsz, std::uint32_t flags) {
            const std::size_t at = 52 + idx * 32;
            put(elf, at + 0, 1u); put(elf, at + 4, off); put(elf, at + 8, vaddr);
            put(elf, at + 16, filesz); put(elf, at + 20, memsz); put(elf, at + 24, flags);
        };
        add_ph(0, 52 + 56 * 32, 0x00100000u, 0x20u, 0x40u, 5u);   // main executable code
        add_ph(1, 0, 0x00000000u, 0u, 0u, 7u);                    // empty executable header at 0 (Champions of Norrath)
        add_ph(2, 0, 0x03000000u, 0u, 0x800u, 7u);                // empty executable header past 32 MiB (PES 6 / Onimusha)
        add_ph(3, 0, 0x70000000u, 0u, 0x1000u, 6u);               // scratchpad BSS header (WRC 3)
        add_ph(4, 0, 0x00200000u, 0u, 0x1000u, 6u);               // overlapping non-executable BSS headers
        add_ph(5, 0, 0x00200000u, 0u, 0x3000u, 6u);
        for (std::size_t i = 0; i < 50; ++i)
            add_ph(6 + i, 0, 0x01E00000u, 0u, 0x8000u, 7u);       // 50 overlay headers sharing one 32 KiB slot (2 x 16 KiB units)

        const auto wins = recomp::code_windows(elf);
        check(wins.size() == 1 && wins[0] == 0x01E00000u,
              "code_windows: ignores 0-size and out-of-RAM headers and groups duplicate overlay bases");
        const auto img = recomp::Image::load(elf);
        check(img.segments().size() == 2 && img.segments()[0].address == 0x00100000u &&
              img.segments()[1].address == 0x00200000u && img.segments()[1].bytes.size() == 0x3000u,
              "Image::load: skips scratchpad/out-of-RAM headers and merges overlapping zero-file-size BSS segments");
    }
}

void disc_folder_tests() {
    const std::size_t S = disc::kSector;
    auto img = image(20, S);
    std::size_t at = dots(img, 20 * S, 20, 20);
    record(img, at, 30, 19, false, "SYSTEM.CNF;1");
    const char *cnf_text = "BOOT2 = cdrom0:\\X;1";

    const auto dir = std::filesystem::temp_directory_path() / "ps2-disc-folder-test";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "layer0", ec);

    {
        std::ofstream meta(dir / "disc_meta.bin", std::ios::binary);
        meta.write(reinterpret_cast<const char *>(img.data() + 16 * S), static_cast<std::streamsize>(5 * S));
    }
    {
        std::ofstream f(dir / "layer0" / "SYSTEM.CNF", std::ios::binary);
        f.write(cnf_text, 19);
    }
    {
        std::ofstream mf(dir / "disc_manifest.tsv");
        mf << "# ps2-disc-manifest v1\n"
           << "TOTAL_SECTORS\t64\tLAYER1_START\t0\n"
           << "META\t16\t5\t0\n"
           << "FILE\t0\t30\t19\tSYSTEM.CNF\tlayer0/SYSTEM.CNF\n";
    }

    check(disc::open(dir.string()), "disc_folder: valid extracted directory mounts");
    const auto cnf = disc::find("cdrom0:\\SYSTEM.CNF;1");
    check(cnf && cnf->sector == 30 && cnf->size == 19, "disc_folder: SYSTEM.CNF is indexed from disc_meta.bin");
    const auto data = iop::kernel::read_disc_file("cdrom0:\\SYSTEM.CNF;1");
    check(data.size() == 19 && std::memcmp(data.data(), cnf_text, 19) == 0, "disc_folder: extracted file reads back at its LBA");
    std::filesystem::remove_all(dir, ec);
}

void disc_bundle_tests() {
    const std::size_t S = disc::kSector;
    auto img = image(20, S);
    std::size_t at = dots(img, 20 * S, 20, 20);
    record(img, at, 30, 19, false, "SYSTEM.CNF;1");
    const char *cnf_text = "BOOT2 = cdrom0:\\X;1";
    const char *boot_arg = "cdrom0:\\X;1";

    const auto bundle_path = std::filesystem::temp_directory_path() / "ps2-disc-bundle-test.bin";
    std::error_code ec;
    std::filesystem::remove(bundle_path, ec);

    {
        std::vector<std::uint8_t> blob(128, 0x90);  // synthetic runner prefix
        const auto append_bytes = [&](const void *src, std::size_t len) -> std::uint64_t {
            const std::uint64_t off = blob.size();
            const auto *p = static_cast<const std::uint8_t *>(src);
            blob.insert(blob.end(), p, p + len);
            return off;
        };

        const std::uint64_t bundle_start = blob.size();
        const std::uint64_t boot_off = append_bytes(boot_arg, 11);
        const std::uint64_t meta_off = append_bytes(img.data() + 16 * S, 5 * S);
        const std::uint64_t cnf_off = append_bytes(cnf_text, 19);

        const std::uint64_t toc_offset = blob.size();
        const auto add_toc = [&](std::uint8_t kind, std::uint64_t disk_off, std::uint64_t b_off, std::uint64_t len, const std::string &vpath) {
            disc::Ps2BundleTocEntryHeader hdr{};
            hdr.kind = kind;
            hdr.path_len = static_cast<std::uint32_t>(vpath.size());
            hdr.disk_offset = disk_off;
            hdr.bundle_offset = b_off;
            hdr.byte_length = len;
            append_bytes(&hdr, sizeof(hdr));
            append_bytes(vpath.data(), vpath.size());
        };
        add_toc(0, 0, boot_off, 11, "boot_name.txt");
        add_toc(1, 16 * S, meta_off, 5 * S, "__META__");
        add_toc(1, 30 * S, cnf_off, 19, "SYSTEM.CNF");
        const std::uint64_t toc_size = blob.size() - toc_offset;

        disc::Ps2BundleFooter footer{};
        std::memcpy(footer.magic, "PS2PACK1", 8);
        footer.bundle_start = bundle_start;
        footer.toc_offset = toc_offset;
        footer.toc_size = toc_size;
        footer.total_sectors = kSectors;
        footer.layer1_start = 0;
        footer.entry_count = 3;
        std::strcpy(footer.game_id, "testgame");
        append_bytes(&footer, sizeof(footer));

        std::ofstream out(bundle_path, std::ios::binary);
        out.write(reinterpret_cast<const char *>(blob.data()), static_cast<std::streamsize>(blob.size()));
    }

    disc::SelfBundleInfo info{};
    check(disc::detect_self_bundle(&info, bundle_path.string()), "disc_bundle: PS2PACK1 trailer detected");
    check(info.game_id == "testgame" && info.boot_elf_arg == boot_arg, "disc_bundle: game_id and boot_name.txt parsed");
    std::vector<std::uint8_t> asset;
    check(disc::read_bundle_asset("boot_name.txt", asset) && asset.size() == 11, "disc_bundle: asset reads back");
    check(disc::open(disc::kBundleSentinel), "disc_bundle: @bundle mounts as virtual disc");
    const auto data = iop::kernel::read_disc_file("cdrom0:\\SYSTEM.CNF;1");
    check(data.size() == 19 && std::memcmp(data.data(), cnf_text, 19) == 0, "disc_bundle: virtual disc file reads back from bundle");
    std::filesystem::remove(bundle_path, ec);
}

// ---- the tray: a disc change while the game runs (docs/disc-boot.md, "A second disc") ----

void tray_tests() {
    const std::size_t S = disc::kSector;
    iop::reset();  // installs the drive's state (cdvd.cpp), which cd_status reads
    auto a = image(20, S);
    std::size_t at = dots(a, 20 * S, 20, 20);
    record(a, at, 30, 100, false, "A.BIN;1");
    std::memset(a.data() + 30 * S, 0xA5, 100);
    open_image(a, "first.iso");
    check(disc::tray() == disc::Tray::closed && disc::path() == "first.iso", "tray: a mounted image is in a closed tray, and is the one in the drive");
    check(iop::kernel::cd_disk_type() == 0x14 && iop::kernel::cd_disk_ready() == 2 && iop::kernel::cd_tray_open() == false, "tray closed: PS2DVD and ready, as before");
    std::uint8_t buf[2 * S];
    std::memset(buf, 0xFF, sizeof buf);
    check(disc::read(30, 2, buf) && buf[0] == 0xA5, "tray closed: the file's sectors read");

    disc::open_tray();
    check(disc::tray() == disc::Tray::open && disc::path() == "first.iso", "tray open: open, and the image that was in it is still named");
    check(!disc::find("A.BIN").has_value() && !disc::find("cdrom0:\\A.BIN;1", 1).has_value(), "tray open: nothing is found on the disc");
    std::memset(buf, 0xFF, sizeof buf);
    const bool delivered = disc::read(30, 2, buf);
    bool all_zero = true;
    for (std::uint8_t byte : buf) all_zero = all_zero && byte == 0;
    check(!delivered && all_zero, "tray open: a read is not delivered, and leaves zeroes");
    check(iop::kernel::cd_disk_type() == 0x00 && iop::kernel::cd_disk_ready() == 6 && iop::kernel::cd_status() == 0x01 && iop::kernel::cd_tray_open(),
          "tray open: NODISC, not ready, shell open");
    check(iop::kernel::cd_error() == 0x11, "tray open: the drive's error is CDVD_ERR_OPENS");
    std::string program, why;
    std::vector<std::uint8_t> elf;
    check(!disc::read_boot_elf(program, elf, why) && !why.empty(), "tray open: there is no boot program to read");
    for (int i = 0; i < 40; ++i) disc::tick();
    check(disc::tray() == disc::Tray::open, "tray open: ticking does not close it by itself");

    disc::close_tray();
    check(disc::tray() == disc::Tray::detecting && !disc::find("A.BIN").has_value(), "tray closed: the disc is detected first, and not found meanwhile");
    check(iop::kernel::cd_disk_type() == 0x01 && iop::kernel::cd_disk_ready() == 6 && iop::kernel::cd_status() == 0x02 && !iop::kernel::cd_tray_open(),
          "tray closed: DETECT, not ready, spin");
    for (int i = 0; i < 29; ++i) disc::tick();
    check(disc::tray() == disc::Tray::detecting, "tray closed: still detecting half a second minus one frame later");
    disc::tick();
    check(disc::tray() == disc::Tray::closed && disc::find("A.BIN").has_value() && iop::kernel::cd_disk_type() == 0x14 && iop::kernel::cd_disk_ready() == 2,
          "tray closed: detected after 30 frames, PS2DVD and ready again");

    check(!disc::insert("ps2-no-such-disc.iso") && disc::tray() == disc::Tray::closed && disc::path() == "first.iso" && disc::find("A.BIN").has_value(),
          "insert: an image that cannot be opened leaves the tray and the disc as they were");
    disc::open_tray();
    check(!disc::insert("ps2-no-such-disc.iso") && disc::tray() == disc::Tray::open && disc::path() == "first.iso", "insert: with the tray open, a bad image leaves it open");

    // a second disc from a file (what --disc2 gives): put in while the tray is open, the drive detects it, then it is the one in use
    auto b = image(20, S);
    at = dots(b, 20 * S, 20, 20);
    record(b, at, 31, 50, false, "B.BIN;1");
    std::memset(b.data() + 31 * S, 0x5B, 50);
    const auto second = std::filesystem::temp_directory_path() / "ps2-disc-tray-test-second.iso";
    { std::ofstream(second, std::ios::binary).write(reinterpret_cast<const char *>(b.data()), static_cast<std::streamsize>(b.size())); }
    check(disc::insert(second.string()) && disc::tray() == disc::Tray::detecting && disc::path() == second.string(), "insert: the second image is in the drive, being detected");
    check(!disc::find("B.BIN").has_value() && iop::kernel::cd_disk_type() == 0x01, "insert: not found and DETECT until the drive is ready");
    for (int i = 0; i < 30; ++i) disc::tick();
    std::memset(buf, 0xFF, sizeof buf);
    check(disc::tray() == disc::Tray::closed && disc::find("B.BIN").has_value() && !disc::find("A.BIN").has_value(), "insert: detected; the second disc's files, not the first's");
    check(disc::read(31, 1, buf) && buf[0] == 0x5B && disc::read(30, 1, buf) && buf[0] == 0, "insert: the second disc's sectors");
    check(iop::kernel::cd_tray_req(0) == 1 && disc::tray() == disc::Tray::open && iop::kernel::cd_tray_open(), "sceCdTrayReq(open): opens the tray");
    check(iop::kernel::cd_tray_req(1) == 1 && disc::tray() == disc::Tray::detecting, "sceCdTrayReq(close): closes it, detecting");
    check(iop::kernel::cd_tray_req(2) == 1 && disc::tray() == disc::Tray::detecting, "sceCdTrayReq(check): changes nothing");
    disc::set_tray(disc::Tray::open);  // what loading a state made with the tray open does
    check(disc::tray() == disc::Tray::open && iop::kernel::cd_disk_type() == 0x00, "set_tray: a state's open tray");
    disc::set_tray(disc::Tray::closed);
    check(disc::tray() == disc::Tray::closed && disc::find("B.BIN").has_value(), "set_tray: a state's closed tray");
    open_image(a, "first.iso");  // closes the second image's file, so the test's file can go
    check(disc::path() == "first.iso" && disc::find("A.BIN").has_value(), "tray: mounting an image by hand (the tests, the web host) works as before");
    std::error_code ec;
    std::filesystem::remove(second, ec);
}

// ---- real CDVD jobs, save-state streams, and disc operations in recordings ----

constexpr std::uint32_t kEeArgs = 0x1C00000, kEeRecv = 0x1C10000, kEeReadDst = 0x100000, kIopReadDst = 0x10000;

void ee_put32(std::uint32_t at, std::uint32_t value) { std::memcpy(ps2::g_ram + at, &value, sizeof value); }
std::uint32_t ee_get32(std::uint32_t at) {
    std::uint32_t value;
    std::memcpy(&value, ps2::g_ram + at, sizeof value);
    return value;
}

void ee_call(std::uint32_t server, std::uint32_t method, std::uint32_t args, std::uint32_t send_size, std::uint32_t recv, std::uint32_t recv_size) {
    constexpr std::uint32_t kList = 0x1E00000, kPacket = 0x1E00100;
    std::uint32_t packet[14] = {56, 0, 0x8000000Au, 0, 0, 0, 0, 0, method, send_size, recv, recv_size, 0, server ^ 0xACACACACu};
    std::memcpy(ps2::g_ram + kPacket, packet, sizeof packet);
    const std::uint32_t list[8] = {args, 0xDEADBEF0u, send_size, 0, kPacket, 0x0001E000u, sizeof packet, 0};
    std::memcpy(ps2::g_ram + kList, list, sizeof list);
    ps2::sif::set_dma(kList, 2);
}

void tick_drive(int count = 1) {
    for (int i = 0; i < count; ++i) {
        disc::tick();
        iop::kernel::cd_tick();
    }
}

std::vector<std::uint8_t> swap_image(bool second) {
    const std::size_t S = disc::kSector;
    auto img = image(20, S);
    const std::size_t at = dots(img, 20 * S, 20, 20);
    record(img, at, second ? 31 : 30, S, false, second ? "B.BIN;1" : "A.BIN;1");
    std::memset(img.data() + (second ? 31 : 30) * S, second ? 0x5B : 0xA5, S);
    return img;
}

std::map<unsigned, std::uint32_t> cdvd_hle;
std::uint32_t cdvd_module_base = 0;

std::vector<std::uint8_t> cdvd_import_module() {
    const std::uint32_t functions[] = {6, 8, 13, 28, 56, 59, 60};
    std::vector<std::uint8_t> elf(0x1A0);
    std::memcpy(elf.data(), "\177ELF\1\1\1", 7);
    put(elf, 16, std::uint16_t{0xFF80});
    put(elf, 18, std::uint16_t{8});
    put(elf, 20, 1u);
    put(elf, 28, 52u);
    put(elf, 40, std::uint16_t{52});
    put(elf, 42, std::uint16_t{32});
    put(elf, 44, std::uint16_t{2});
    put(elf, 52, 0x70000080u);
    put(elf, 56, 0x80u);
    put(elf, 84, 1u);
    put(elf, 88, 0x100u);
    put(elf, 100, 0xA0u);
    put(elf, 104, 0xA0u);
    put(elf, 0x84, 0x80u);
    put(elf, 0x8C, 0xA0u);
    put(elf, 0x100, 0x41E00000u);
    put(elf, 0x108, 0x101u);
    std::memcpy(elf.data() + 0x10C, "cdvdman", 7);
    for (std::size_t i = 0; i < std::size(functions); ++i) {
        put(elf, 0x114 + 8 * i, 0x03E00008u);
        put(elf, 0x118 + 8 * i, 0x24000000u | functions[i]);
    }
    put(elf, 0x180, 0x03E00008u);
    return elf;
}

bool install_cdvd_calls() {
    iop::reset();
    cdvd_hle.clear();
    const std::uint32_t functions[] = {6, 8, 13, 28, 56, 59, 60};
    const int id = iop::load_module_buffer(cdvd_import_module(), "disc-input-cdvd.irx", "");
    check(id > 0, "CDVD jobs: the synthetic import module loads");
    if (id <= 0) return false;
    const std::uint32_t base = iop::kernel::modules().at(id).base;
    cdvd_module_base = base;
    for (std::size_t i = 0; i < std::size(functions); ++i)
        cdvd_hle[functions[i]] = iop::ram32(base + 0x14 + static_cast<std::uint32_t>(8 * i)) & 0x03FFFFFFu;
    return true;
}

std::uint32_t cd_call(unsigned function, std::vector<std::uint32_t> args = {}) {
    iop::Cpu c{};
    c.r[29] = 0x1F0000;
    for (std::size_t i = 0; i < args.size() && i < 4; ++i) c.r[4 + i] = args[i];
    iop::call_hle(c, cdvd_hle.at(function));
    return c.r[2];
}

bool bytes_are(std::uint32_t at, std::uint8_t value, std::size_t size, bool ee) {
    const std::uint8_t *p = ee ? ps2::g_ram + at : iop::ram_ptr(at);
    for (std::size_t i = 0; i < size; ++i)
        if (p[i] != value) return false;
    return true;
}

void cdvd_job_tests(const std::filesystem::path &first, const std::filesystem::path &second) {
    if (!install_cdvd_calls()) return;
    const std::size_t S = disc::kSector;

    disc::eject();
    const std::uint32_t start = cdvd_module_base + 0x80;
    const std::uint32_t disk_ready = cdvd_module_base + 0x24;
    const std::uint32_t wait_program[] = {
        0x24040000u,                          // addiu a0, zero, 0 (wait)
        0x3C080001u, 0x25087000u,            // lui/addiu t0, 0x17000
        0x0C000000u | (disk_ready >> 2), 0,  // jal disk_ready; nop
        0xAD020000u,                          // sw v0, 0(t0)
        0x03E00008u, 0,                      // jr ra; nop
    };
    std::memcpy(iop::ram_ptr(start), wait_program, sizeof wait_program);
    iop::set_ram32(0x17000, 0x12345678u);
    iop::run(8192);
    check(iop::ram32(0x17000) == 0x12345678u, "IOP disk-ready: mode 0 blocks the guest thread with no medium");
    check(disc::insert(first.string()), "IOP disk-ready: a medium is inserted while the guest waits");
    tick_drive(30);
    iop::run(4'000'000);
    check(iop::ram32(0x17000) == 2, "IOP disk-ready: the guest resumes with READY after detection");

    std::memset(iop::ram_ptr(kIopReadDst), 0xCC, S);
    check(cd_call(6, {30, 1, kIopReadDst, 0}) == 1, "IOP read: accepted while the medium is ready");
    ee_put32(kEeRecv, 0x12345678u);
    ee_call(0x80000593u, 0x0C, kEeArgs, 4, kEeRecv, 4);
    check(ee_get32(kEeRecv) == 0x0A, "EE S command: status during an IOP read on a closed tray is PAUSE, not READ");
    disc::open_tray();
    check(iop::kernel::cd_error() == 0x11, "tray error: open without a new read is OPENS");
    iop::run(4'000'000);
    check(bytes_are(kIopReadDst, 0xCC, S, false) && cd_call(8) == 0x31 && iop::kernel::cd_error() == 0x31,
          "IOP read: pending across open writes nothing and reports TRMOPN to IOP and EE");
    ee_put32(kEeRecv, 0x12345678u);
    ee_call(0x80000593u, 0x04, kEeArgs, 4, kEeRecv, 4);
    iop::run(4'000'000);
    check(ee_get32(kEeRecv) == 0x31, "EE S command: GetError preserves TRMOPN while the tray is open");
    check(cd_call(6, {30, 1, kIopReadDst, 0}) == 0 && cd_call(8) == 0x11, "IOP read: a new read while open is refused with OPENS");
    check(iop::kernel::cd_tray_req(1) == 1 && iop::kernel::cd_disk_type() == 0x01 && iop::kernel::cd_error() == 0x13,
          "tray error: closed but detecting is DETCT and NORDY");
    tick_drive(6);
    check(iop::kernel::cd_disk_type() == 0x03, "detection: single-layer DVD reaches DETCTDVDS after six vblanks");
    tick_drive(24);
    check(disc::path() == first.string() && disc::find("A.BIN") && iop::kernel::cd_disk_ready() == 2 && iop::kernel::cd_error() == 0,
          "guest open/close: the same medium returns and the tray error clears");

    disc::eject();
    check(!disc::is_open() && disc::path().empty() && iop::kernel::cd_disk_type() == 0 && iop::kernel::cd_status() == 0x01,
          "menu eject: the medium is unmounted, not merely hidden by the open tray");
    disc::close_tray();
    tick_drive(30);
    check(disc::tray() == disc::Tray::closed && iop::kernel::cd_disk_type() == 0 && iop::kernel::cd_status() == 0 &&
              iop::kernel::cd_disk_ready() == 6,
          "empty close: a closed tray without a medium is NODISC, stopped and not ready");
    ee_put32(kEeRecv, 0x12345678u);
    ee_call(0x80000593u, 0x0C, kEeArgs, 4, kEeRecv, 4);
    iop::run(4'000'000);
    check(ee_get32(kEeRecv) == 0, "empty close: the EE status command also reports STOP");
    check(cd_call(6, {30, 1, kIopReadDst, 0}) == 0 && cd_call(8) == 0x12, "empty close: a new read is refused with NODISC");

    check(disc::insert(second.string()) && cd_call(6, {31, 1, kIopReadDst, 0}) == 0 && cd_call(8) == 0x13,
          "insert: a new read during detection is refused with NORDY");
    tick_drive(30);
    check(disc::insert(first.string()), "replacement read: the first medium mounts again");
    tick_drive(30);
    std::memset(iop::ram_ptr(kIopReadDst), 0xCC, S);
    check(cd_call(6, {30, 1, kIopReadDst, 0}) == 1, "replacement read: the old-medium job starts");
    disc::eject();
    check(disc::insert(second.string()), "replacement read: the new medium is inserted before the deadline");
    iop::run(4'000'000);
    check(bytes_are(kIopReadDst, 0xCC, S, false) && cd_call(8) == 0x31,
          "replacement read: the job cannot copy or succeed against the new image");
    tick_drive(30);

    std::memset(ps2::g_ram + kEeReadDst, 0xCC, S);
    ee_put32(kEeArgs, 31);
    ee_put32(kEeArgs + 4, 1);
    ee_put32(kEeArgs + 8, kEeReadDst);
    ee_put32(kEeRecv, 0x12345678u);
    ee_call(0x80000595u, 1, kEeArgs, 0x10, kEeRecv, 4);
    for (int i = 0; i < 4 && ee_get32(kEeRecv) != 0; ++i) iop::run(8192);
    check(ee_get32(kEeRecv) == 0, "EE N read: accepted and pending");
    disc::open_tray();
    iop::run(4'000'000);
    check(bytes_are(kEeReadDst, 0xCC, S, true) && iop::kernel::cd_error() == 0x31,
          "EE N read: pending across open writes nothing and reports TRMOPN");

    ee_put32(kEeRecv, 0x12345678u);
    ee_call(0x80000595u, 1, kEeArgs, 0x10, kEeRecv, 4);
    for (int i = 0; i < 4 && ee_get32(kEeRecv) != 0; ++i) iop::run(8192);
    check(ee_get32(kEeRecv) == 0 && bytes_are(kEeReadDst, 0xCC, S, true) && iop::kernel::cd_error() == 0x11,
          "EE N read: a new request while open completes immediately without a read");
    disc::close_tray();
    tick_drive(30);

    ee_put32(kEeArgs, 31);
    ee_put32(kEeArgs + 4, 0);
    ee_put32(kEeArgs + 8, 0);
    ee_put32(kEeArgs + 12, 1);
    ee_put32(kEeRecv, 0x12345678u);
    ee_call(0x80000595u, 9, kEeArgs, 0x10, kEeRecv, 4);
    iop::run(4'000'000);
    check(ee_get32(kEeRecv) == 1, "EE stream: start succeeds with a ready medium");
    ee_put32(kEeArgs + 4, 1);
    ee_put32(kEeArgs + 8, kEeReadDst);
    ee_put32(kEeArgs + 12, 2);
    ee_put32(kEeRecv, 0x12345678u);
    ee_call(0x80000595u, 9, kEeArgs, 0x10, kEeRecv, 4);
    for (int i = 0; i < 4 && ee_get32(kEeRecv) != 0; ++i) iop::run(8192);
    disc::open_tray();
    iop::run(4'000'000);
    check(ee_get32(kEeRecv) == 0 && bytes_are(kEeReadDst, 0xCC, S, true) && iop::kernel::cd_error() == 0x31,
          "EE stream: an interrupted read returns zero and writes nothing");
    ee_put32(kEeArgs + 12, 6);
    ee_put32(kEeRecv, 0x12345678u);
    ee_call(0x80000595u, 9, kEeArgs, 0x10, kEeRecv, 4);
    iop::run(4'000'000);
    check(ee_get32(kEeRecv) == 0, "EE stream: status is empty while the tray is open");
    disc::close_tray();
    tick_drive(30);

    disc::eject();
    ee_put32(kEeArgs, 0);
    ee_put32(kEeRecv, 0x12345678u);
    ee_call(0x8000059Au, 0, kEeArgs, 4, kEeRecv, 4);
    iop::run(8192);
    check(ee_get32(kEeRecv) == 0x12345678u, "disk-ready RPC: mode 0 waits instead of returning NOTREADY");
    check(disc::insert(second.string()), "disk-ready RPC: a medium is inserted while mode 0 waits");
    tick_drive(30);
    iop::run(4'000'000);
    check(ee_get32(kEeRecv) == 2, "disk-ready RPC: the waiting call completes ready after detection");
    disc::open_tray();
    ee_put32(kEeArgs, 1);
    ee_put32(kEeRecv, 0x12345678u);
    ee_call(0x8000059Au, 0, kEeArgs, 4, kEeRecv, 4);
    iop::run(4'000'000);
    check(ee_get32(kEeRecv) == 6, "disk-ready RPC: mode 1 polls and returns NOTREADY");

    check(cd_call(56, {8, 2, 0x18000}) == 1, "IOP stream: initialization succeeds");
    check(cd_call(59, {31, 0}) == 0 && cd_call(8) == 0x11 && cd_call(60) == 0,
          "IOP stream: start fails and status is empty while open");
    disc::close_tray();
    tick_drive(30);
    check(cd_call(59, {31, 0}) == 1 && cd_call(60) == 8, "IOP stream: start/status work again when ready");
    disc::open_tray();
    check(cd_call(60) == 0, "IOP stream: an already active stream reports no buffered sectors while open");
    disc::close_tray();
    tick_drive(30);
}

void state_replay_tests(const std::filesystem::path &first, const std::filesystem::path &second, const std::vector<std::uint8_t> &a) {
    iop::reset();
    const ps2::Options old_options = ps2::g_options;
    ps2::g_options.disc_path = first.string();
    ps2::g_options.disc2_path = second.string();

    check(disc::insert(first.string()), "v11 state: the first image mounts");
    tick_drive(7);
    const std::uint32_t saved_generation = disc::generation();
    ps2::state::Writer saved;
    saved.set_version(11);
    iop::kernel::cdvd_state(saved);
    check(disc::insert(second.string()), "v11 state: another image can be mounted before loading");
    tick_drive(30);
    ps2::state::Reader loaded(saved.out.data(), saved.out.size());
    loaded.set_version(11);
    iop::kernel::cdvd_state(loaded);
    check(disc::path() == first.string() && disc::tray() == disc::Tray::detecting && disc::detect_left() == 23 &&
              disc::generation() == saved_generation,
          "v11 state: path, detecting tray, remaining countdown and generation round trip");
    tick_drive(22);
    check(disc::tray() == disc::Tray::detecting, "v11 state: the restored countdown does not restart");
    tick_drive();
    check(disc::tray() == disc::Tray::closed && disc::find("A.BIN") && iop::kernel::cd_error() == 0,
          "v11 state: the first image becomes ready on the restored final tick");

    ps2::quick::change_disc_at(500);
    ps2::state::Writer pending;
    pending.set_version(11);
    ps2::quick::disc_state_at(pending, 500);
    ps2::quick::change_disc_at(510);  // cancel the timer by inserting now
    ps2::state::Reader restore_pending(pending.out.data(), pending.out.size());
    restore_pending.set_version(11);
    ps2::quick::disc_state_at(restore_pending, 500);
    ps2::state::Writer pending_again;
    pending_again.set_version(11);
    ps2::quick::disc_state_at(pending_again, 500);
    check(pending_again.out == pending.out, "v11 state: pending insert path and frames-left round trip exactly");
    ps2::quick::change_disc_at(510);
    tick_drive(30);

    open_image(a, "ps2-state-image-that-does-not-exist.iso");
    ps2::state::Writer missing;
    missing.set_version(11);
    iop::kernel::cdvd_state(missing);
    check(disc::insert(second.string()), "failed state open: a known-good current image mounts");
    tick_drive(30);
    bool threw = false;
    try {
        ps2::state::Reader failed(missing.out.data(), missing.out.size());
        failed.set_version(11);
        iop::kernel::cdvd_state(failed);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    check(threw && disc::path() == second.string() && disc::tray() == disc::Tray::closed && disc::is_open(),
          "failed state open: load fails and keeps the current image and tray");
    auto invalid_bytes = missing.out;
    invalid_bytes[invalid_bytes.size() - 9] = 0xFF;  // tray byte; detection countdown and generation follow it
    threw = false;
    try {
        ps2::state::Reader invalid(invalid_bytes.data(), invalid_bytes.size());
        invalid.set_version(11);
        iop::kernel::cdvd_state(invalid);
    } catch (const std::runtime_error &) {
        threw = true;
    }
    check(threw && disc::path() == second.string() && disc::tray() == disc::Tray::closed,
          "v11 state: an out-of-range tray byte is rejected before mounting");

    ps2::state::Writer old;
    old.set_version(10);
    iop::kernel::cdvd_state(old);
    ps2::state::Reader old_loaded(old.out.data(), old.out.size());
    old_loaded.set_version(10);
    iop::kernel::cdvd_state(old_loaded);
    check(disc::path() == first.string() && disc::tray() == disc::Tray::closed && disc::find("A.BIN"),
          "v10 state: loading remounts the boot disc_path instead of keeping Disc 2");

    const std::filesystem::path recording = std::filesystem::temp_directory_path() / "ps2-disc-swap-test.inputs";
    check(disc::insert(first.string()), "recording: the initial image mounts");
    tick_drive(30);
    ps2::g_options.record_path = recording.string();
    ps2::record_begin_run();
    ps2::quick::change_disc_at(100);
    ps2::quick::change_disc_at(110);
    ps2::quick::change_disc_at(120);
    disc::open_tray();
    ps2::quick::change_disc_at(130);
    ps2::quick::record_stop();
    std::ifstream in(recording);
    const std::string text{std::istreambuf_iterator<char>(in), {}};
    in.close();
    check(text.find("swap 100\n") != std::string::npos && text.find("insert 110 2\n") != std::string::npos &&
              text.find("insert 120 1\n") != std::string::npos && text.find("insert 130 2\n") != std::string::npos,
          "recording: delayed and immediate inserts are all explicit with their image selection");
    check(text.find("swap 120\n") == std::string::npos && text.find("swap 130\n") == std::string::npos,
          "recording: insert-only actions do not invent extra ejects");
    {
        std::ofstream append(recording, std::ios::app);
        append << "p1 100 0000 128 128 128 128 255 255 1\n";  // replay_begin requires at least one pad sample
    }
    check(disc::insert(first.string()), "replay: the initial image mounts");
    tick_drive(30);
    ps2::g_options.record_path.clear();
    ps2::g_options.replay_path = recording.string();
    check(ps2::replay_begin(), "replay: the recorded swap/insert lines parse");
    ps2::quick::replay_disc_at(100);
    check(disc::tray() == disc::Tray::open && !disc::is_open(), "replay: swap performs the recorded menu eject");
    ps2::quick::replay_disc_at(110);
    ps2::state::Writer no_timer;
    no_timer.set_version(11);
    ps2::quick::disc_state_at(no_timer, 110);
    std::uint64_t timer_left = 1;
    std::memcpy(&timer_left, no_timer.out.data() + 8, sizeof timer_left);
    check(disc::path() == second.string() && disc::tray() == disc::Tray::detecting && timer_left == 0,
          "replay: insert mounts Disc 2 directly without a duplicate implicit timer");
    ps2::quick::replay_disc_at(120);
    check(disc::path() == first.string() && disc::tray() == disc::Tray::detecting, "replay: insert 1 selects the boot image");
    ps2::quick::replay_disc_at(130);
    check(disc::path() == second.string() && disc::tray() == disc::Tray::detecting, "replay: a game-open insert is not lost");
    tick_drive(30);

    ps2::g_options = old_options;
    open_image(a, "state-test-cleanup.iso");
    std::error_code ec;
    std::filesystem::remove(recording, ec);
}

void disc_swap_regression_tests() {
    const auto a = swap_image(false), b = swap_image(true);
    const auto first = std::filesystem::temp_directory_path() / "ps2-disc-swap-test-first.iso";
    const auto second = std::filesystem::temp_directory_path() / "ps2-disc-swap-test-second.iso";
    { std::ofstream(first, std::ios::binary).write(reinterpret_cast<const char *>(a.data()), static_cast<std::streamsize>(a.size())); }
    { std::ofstream(second, std::ios::binary).write(reinterpret_cast<const char *>(b.data()), static_cast<std::streamsize>(b.size())); }
    cdvd_job_tests(first, second);
    state_replay_tests(first, second, a);
    open_image(a, "swap-test-cleanup.iso");
    std::error_code ec;
    std::filesystem::remove(first, ec);
    std::filesystem::remove(second, ec);
}

}

int main() {
    disc_tests();
    tray_tests();
    disc_swap_regression_tests();
    disc_folder_tests();
    disc_bundle_tests();
    irx_tests();
    elf_tests();
    boot_disc_tests();
    std::printf("disc input: %d failed of %d checks\n", failed, checks);
    return failed ? 1 : 0;
}
