#include "kernel.hpp"

#include "ps2/disc.hpp"
#include "ps2/os.hpp"

#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <cstdlib>
#include <ctime>
#include <map>
#include <memory>
#include <stdexcept>

namespace ps2::iop {

// libs.cpp: a guest size that reaches past the end of memory is said there (rate-limited).
void bad_span(const char *what, std::uint32_t address, std::uint64_t size, const char *outcome);

namespace kernel {

namespace {

// More sectors than fit in the IOP's 2 MiB are cut to 2 MiB: the memory is mirrored, so more would only write over the same bytes
// again, and a bad count must not ask the host for a buffer of up to 8 TB.
std::uint32_t iop_sectors(const char *what, std::uint32_t dst, std::uint32_t sectors) {
    constexpr std::uint32_t kMost = kRamSize / disc::kSector;
    if (sectors <= kMost) return sectors;
    bad_span(what, dst, std::uint64_t{sectors} * disc::kSector, "cut to 2 MiB");
    return kMost;
}

std::uint32_t arg(const Cpu &c, int i) { return i < 4 ? c.r[4 + i] : read32(c.r[29] + 16u + static_cast<std::uint32_t>(i - 4) * 4u); }

void def(const char *library, std::uint32_t index, const char *name, std::function<void(Cpu &)> body) {
    register_hle(library, index, [library, name, body = std::move(body)](Cpu &c) {
        trace_hle(library, name, c);
        body(c);
    });
}

struct CdState {
    bool busy = false;
    std::uint32_t callback = 0;
    std::uint32_t error = 0;
    std::vector<int> sync_waiters;
    std::map<int, std::uint64_t> ready_waiters;  // sceCdDiskReady(0): thread id -> IOP-cycle deadline
    // The running read, for sceCdGetReadPos only (not in save states: after loading one, the position of a read in flight reads as 0).
    std::uint64_t read_start = 0;
    std::uint32_t read_sectors = 0;
    // What sceCdSC (#50) keeps for its callers, with the values cdvdman starts with (ps2sdk cdvdman.c, AFL-2.0).
    std::uint32_t stream_flag = 0;
    std::int32_t sync_timeout = 15000;    // milliseconds
    std::int32_t stream_timeout = 5000;   // milliseconds
    std::int32_t read_timeout = 0;
    std::int32_t spin_control = 0;
    std::int32_t ee_call = 0;             // the EE's N command that runs (cdvdfsv tells it with code 0xFFFFFFF6)
} g_cd;

// The disc stream of the IOP library (sceCdSt*). A game's own IOP module (Robotech: Battlecry's vcIOPFile) streams music and
// files with it: sceCdStInit, sceCdStStart at a sector, then sceCdStRead into its own buffer. Here the stream is virtual: a
// read takes the next sectors straight from the disc, and the "ring buffer" always counts as full.
struct StreamState {
    std::uint32_t buffer_sectors = 0;  // sceCdStInit: the ring buffer's size
    std::uint32_t bank_sectors = 0;
    std::uint32_t buffer_address = 0;
    std::uint32_t position = 0;        // the next sector sceCdStRead delivers
    bool active = false;
} g_st;

// PS2_TRACE_CD=1 prints every stream call (sceCdSt*) of the IOP.
bool trace_cd() {
    static const bool on = std::getenv("PS2_TRACE_CD") != nullptr;
    return on;
}

std::uint8_t bcd(int v) { return static_cast<std::uint8_t>(((v / 10) << 4) | (v % 10)); }

void finish_read() {
    g_cd.busy = false;
    g_cd.read_sectors = 0;
    for (int id : g_cd.sync_waiters)
        if (Thread *t = thread(id)) wake(*t, 0);
    if (!g_cd.sync_waiters.empty()) reschedule();
    g_cd.sync_waiters.clear();
    if (g_cd.callback) call_guest(g_cd.callback, 1);
}

// How long a read takes: a start (seek) and a time per 2 KiB sector. 400 + 250 us/sector is about a PS2 drive (8 MB/s).
// PS2_CD_SEEK_US / PS2_CD_SECTOR_US make loads faster on a PC (a game that waits for its reads waits less).
std::uint64_t read_cycles(std::uint32_t sectors) {
    static const std::uint64_t seek = usec_to_cycles(std::getenv("PS2_CD_SEEK_US") ? std::strtoul(std::getenv("PS2_CD_SEEK_US"), nullptr, 10) : 400);
    static const std::uint64_t per = usec_to_cycles(std::getenv("PS2_CD_SECTOR_US") ? std::strtoul(std::getenv("PS2_CD_SECTOR_US"), nullptr, 10) : 250);
    return seek + static_cast<std::uint64_t>(sectors) * per;
}

bool start_read(std::uint32_t lsn, std::uint32_t sectors, std::uint32_t buffer, std::uint32_t mode, bool ee_memory);

// The drive's clock as the S command 0x08 answers it (ps2sdk sceCdCLOCK): status 0 (read fine), second, minute, hour, 0, day, month,
// year, each a BCD byte, in Japan time (UTC+9) as the console's clock chip keeps it. Month is written without its top bit. The whole date
// is shifted to Japan time, not only the hour: from 15:00 to 24:00 UTC the day there is already the next one (GTA III's save of
// 2026-10-29 19:01 UTC was stamped 10-29 04:01 instead of 10-30 04:01).
void write_clock(std::uint32_t p) {
    const std::time_t t = static_cast<std::time_t>(rtc_seconds() + 9 * 3600);
    const std::tm *tm = std::gmtime(&t);
    write8(p + 0, 0);
    write8(p + 1, bcd(tm->tm_sec));
    write8(p + 2, bcd(tm->tm_min));
    write8(p + 3, bcd(tm->tm_hour));
    write8(p + 4, 0);
    write8(p + 5, bcd(tm->tm_mday));
    write8(p + 6, bcd(tm->tm_mon + 1));
    write8(p + 7, bcd(tm->tm_year % 100));
}

}

std::vector<std::uint8_t> read_disc_file(const std::string &path) {
    const auto entry = disc::find(path);
    if (!entry || entry->directory) return {};
    // The size comes from the image: a damaged one can say almost 4 GiB, which would wrap the sector count below and then grow the
    // vector to 4 GiB. What is read whole is a module or a small text file; the IOP has 2 MiB of memory.
    constexpr std::uint32_t kMaxFile = 64u << 20;
    if (entry->size > kMaxFile) {
        std::fprintf(stderr, "[disc] %s: %u bytes is too large to load whole (damaged image?)\n", path.c_str(), entry->size);
        return {};
    }
    std::vector<std::uint8_t> data((entry->size + disc::kSector - 1) / disc::kSector * disc::kSector);
    disc::read(entry->sector, static_cast<std::uint32_t>(data.size() / disc::kSector), data.data());
    data.resize(entry->size);
    return data;
}

namespace {

bool start_read(std::uint32_t lsn, std::uint32_t sectors, std::uint32_t buffer, std::uint32_t, bool) {
    if (g_cd.busy || !cd_read_start()) return false;
    sectors = iop_sectors("sceCdRead", buffer, sectors);
    g_cd.busy = true;
    g_cd.read_start = now();
    g_cd.read_sectors = sectors;
    disc::ready(lsn, sectors);
    schedule(now() + read_cycles(sectors), Job{kJobCdRead, lsn, sectors, buffer, disc::generation()});
    return true;
}

}

void install_cdvd() {
    g_cd = CdState{};
    g_st = StreamState{};
    register_job(kJobCdRead, [](const Job &j) {
        if (cd_read_interrupted(j.d)) {
            finish_read();
            return;
        }
        if (!disc::ready(j.a, j.b)) {
            schedule(now() + usec_to_cycles(1000), j);
            return;
        }
        std::vector<std::uint8_t> data(static_cast<std::size_t>(j.b) * disc::kSector);
        disc::read(j.a, j.b, data.data());
        for (std::size_t i = 0; i < data.size(); ++i) write8(j.c + static_cast<std::uint32_t>(i), data[i]);
        finish_read();
    });
    register_job(kJobCdReady, [](const Job &) {
        bool woke = false;
        for (auto it = g_cd.ready_waiters.begin(); it != g_cd.ready_waiters.end();) {
            const std::uint32_t answer = cd_disk_ready() == 2 ? 2u : now() >= it->second ? 6u : 0u;
            if (!answer) { ++it; continue; }
            if (Thread *t = thread(it->first)) {
                wake(*t, answer);
                woke = true;
            }
            it = g_cd.ready_waiters.erase(it);
        }
        if (woke) reschedule();
        if (!g_cd.ready_waiters.empty()) schedule(now() + usec_to_cycles(1000), Job{kJobCdReady});
    });
    register_hle_library("cdvdman", 0x0101);
    def("cdvdman", 4, "sceCdInit", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 5, "sceCdStandby", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 6, "sceCdRead", [](Cpu &c) {
        if (g_trace_hle) std::fprintf(stderr, "[cdvd] read lsn %u count %u to 0x%08X\n", arg(c, 0), arg(c, 1), arg(c, 2));
        c.r[2] = start_read(arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), false) ? 1u : 0u;
    });
    def("cdvdman", 7, "sceCdSeek", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 8, "sceCdGetError", [](Cpu &c) { c.r[2] = cd_error(); });
    def("cdvdman", 10, "sceCdSearchFile", [](Cpu &c) {
        const std::string name = ram_string(arg(c, 1), 256);
        const auto entry = disc::find(name);
        if (!entry) { c.r[2] = 0; return; }
        const std::uint32_t p = arg(c, 0);
        write32(p, entry->sector);
        write32(p + 4, entry->size);
        const std::string base = name.substr(name.find_last_of("\\/") == std::string::npos ? 0 : name.find_last_of("\\/") + 1);
        for (std::uint32_t i = 0; i < 16; ++i) write8(p + 8 + i, i < base.size() ? static_cast<std::uint8_t>(base[i]) : 0);
        c.r[2] = 1;
    });
    def("cdvdman", 11, "sceCdSync", [](Cpu &c) {
        if (arg(c, 0) == 1 || arg(c, 0) == 17) { c.r[2] = g_cd.busy ? 1u : 0u; return; }
        c.r[2] = 0;
        if (!g_cd.busy || !current()) return;
        g_cd.sync_waiters.push_back(current()->id);
        block(c, kWaitHle, 0);
    });
    // The drive's answers follow the tray (disc.hpp): NODISC while open, DETCT then DETCTDVDS/DETCTDVDD while spinning,
    // and PS2DVD when ready (or NODISC/STOP when a closed tray is empty).
    def("cdvdman", 12, "sceCdGetDiskType", [](Cpu &c) { c.r[2] = cd_disk_type(); });
    def("cdvdman", 13, "sceCdDiskReady", [](Cpu &c) {
        if (arg(c, 0) != 0 || cd_disk_ready() == 2) { c.r[2] = cd_disk_ready(); return; }
        Thread *t = current();
        const std::uint64_t deadline = now() + usec_to_cycles(static_cast<std::uint64_t>(cd_ready_timeout_ms()) * 1000);
        if (!t || in_interrupt() || deadline <= now()) { c.r[2] = 6; return; }
        const bool first = g_cd.ready_waiters.empty();
        g_cd.ready_waiters[t->id] = deadline;
        c.r[2] = 6;
        block(c, kWaitHle, 0);
        if (first) schedule(now() + usec_to_cycles(1000), Job{kJobCdReady});
    });
    def("cdvdman", 14, "sceCdTrayReq", [](Cpu &c) {  // (mode 0 = open, 1 = close, 2 = check; *traychk = 1 when the tray is open)
        c.r[2] = cd_tray_req(arg(c, 0));
        if (arg(c, 1)) write32(arg(c, 1), cd_tray_open() ? 1u : 0u);
    });
    def("cdvdman", 15, "sceCdStop", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 22, "sceCdRI", [](Cpu &c) {
        for (std::uint32_t i = 0; i < 8; ++i) write8(arg(c, 0) + i, 0);
        if (arg(c, 1)) write32(arg(c, 1), 0);
        c.r[2] = 1;
    });
    def("cdvdman", 24, "sceCdReadClock", [](Cpu &c) {
        write_clock(arg(c, 0));
        c.r[2] = 1;
    });
    // #44 sceCdGetReadPos (ps2sdk iop/cdvd/cdvdman/src/exports.tab and cdvdman.c, AFL-2.0): how many bytes of the running sceCdRead have
    // reached memory; 0 when no read runs. The disc here is read in one piece when the read's time is up, so the answer grows evenly with
    // the time the read takes (whole sectors of 0x800 bytes, always below the total while it runs).
    def("cdvdman", 44, "sceCdGetReadPos", [](Cpu &c) {
        c.r[2] = 0;
        if (!g_cd.busy || !g_cd.read_sectors) return;
        const std::uint64_t whole = read_cycles(g_cd.read_sectors), spent = now() > g_cd.read_start ? now() - g_cd.read_start : 0;
        const std::uint64_t done = std::min<std::uint64_t>(g_cd.read_sectors - 1, spent * g_cd.read_sectors / std::max<std::uint64_t>(whole, 1));
        c.r[2] = static_cast<std::uint32_t>(done * disc::kSector);
    });
    // #50 sceCdSC and #51 sceCdRC (ps2sdk iop/cdvd/cdvdman/src/exports.tab and cdvdman.c, AFL-2.0; the retail modules of the games keep the
    // same two entries).
    // sceCdSC(code, param) is cdvdman's back door for the other IOP modules of the disc system (cdvdstm, cdvdfsv, mcman, a game's own):
    // `code` is a negative number that picks a value to read or set, `param` is a pointer to an int for some of them. The answers of the
    // codes a disc in a working drive gives are here; a code that cdvdman does not know answers 0, as it does. Not answered (they hand out
    // pointers into cdvdman's own variables, or event flags this driver does not create): 0xFFFFFFF0, 0xFFFFFFF2, 0xFFFFFFF5 (the
    // interrupt event flag's id, what the stream module cdvdstm asks for when it starts, public issue 57), 0xFFFFFFE7 (the S command's flag)
    // and 0xFFFFFFE9 (the second layer's sector change). They read 0, and a WaitEventFlag on 0 fails at once instead of waiting, which
    // suits a drive that is always ready.
    def("cdvdman", 50, "sceCdSC", [](Cpu &c) {
        const std::uint32_t code = arg(c, 0), param = arg(c, 1);
        c.r[2] = 0;
        switch (code) {
        case 0xFFFFFFFFu: case 0: case 1: case 2:  // the last error goes to *param; codes 0 to 2 also set the stream flag, -1 reads it
            if (param) write32(param, cd_error() & 0xFF);
            if (code != 0xFFFFFFFFu) g_cd.stream_flag = code;
            c.r[2] = g_cd.stream_flag;
            break;
        case 0xFFFFFFFEu:  // set the last error from the byte at *param
            if (param) { g_cd.error = read8(param); c.r[2] = g_cd.error; }
            break;
        case 0xFFFFFFFDu: c.r[2] = g_cd.busy ? 1u : 0u; break;  // a read is running
        case 0xFFFFFFFCu: c.r[2] = 0; break;                    // the disc's key is not set (no copy-protected disc here)
        case 0xFFFFFFF8u: if (param) g_cd.spin_control = static_cast<std::int32_t>(read32(param)); c.r[2] = 1; break;
        case 0xFFFFFFF7u: c.r[2] = 0x0226; break;               // cdvdman's version, 2.38 (IRX_ID("cdvd_driver", 2, 38))
        case 0xFFFFFFF6u:                                       // cdvdfsv: the EE's N command that runs now, 0 when none
            if (param) { g_cd.ee_call = static_cast<std::int32_t>(read32(param)); c.r[2] = static_cast<std::uint32_t>(g_cd.ee_call); }
            break;
        case 0xFFFFFFF4u: c.r[2] = 1; break;                    // the disc's kind fits the drive's mode: always
        case 0xFFFFFFF3u: c.r[2] = 1; break;                    // set the drive's mode from the boot mode (nothing to set)
        case 0xFFFFFFF1u: c.r[2] = static_cast<std::uint32_t>(g_cd.sync_timeout); break;
        case 0xFFFFFFEFu: c.r[2] = static_cast<std::uint32_t>(g_cd.stream_timeout); break;
        case 0xFFFFFFEEu: if (param) g_cd.read_timeout = static_cast<std::int32_t>(read32(param)); break;
        case 0xFFFFFFEAu: c.r[2] = 1; break;                    // the disc's layer information was read
        case 0xFFFFFFE6u: if (param) write32(param, 0); break;  // no power-off callback (sceCdPOffCallback); its user data is 0
        default: break;
        }
    });
    // sceCdRC(clock) is sceCdReadClock without the top bit of the month cleared (ps2sdk cdvdman.h: both send S command 0x08; in the newer
    // modules sceCdReadClock cleans that bit and sceCdRC gives the drive's bytes as they are). The clock chip's month byte has it clear, so
    // both answer alike. Returns 1 when the clock was read. mcman calls it (mcman_getmcrtime, ps2sdk mcman main.c) for the time it stamps
    // on every directory entry it writes: up to 64 times until the answer is not 0, then it reads the bytes. With the call missing (answer
    // 0) the card got a time from whatever the stack held (GTA III's save and Robotech's card format).
    def("cdvdman", 51, "sceCdRC", [](Cpu &c) {
        if (!arg(c, 0)) { c.r[2] = 0; return; }
        write_clock(arg(c, 0));
        c.r[2] = 1;
    });
    // #64 sceCdRM(name, status) reads the console's model name, e.g. "SCPH-39001", into 16 bytes (two S commands 0x17 of 8 bytes each),
    // sets *status to 0 and returns 1 (ps2sdk iop/cdvd/cdvdman exports.tab, cdvdman.c, libcdvd-common.h; AFL-2.0). Unreal Tournament's
    // i.LINK module PSX2ILI calls it when it starts (public issue 91). The answer is one fixed retail model.
    def("cdvdman", 64, "sceCdRM", [](Cpu &c) {
        static const char kModel[16] = "SCPH-39001";
        for (std::uint32_t i = 0; i < 16; ++i) write8(arg(c, 0) + i, static_cast<std::uint8_t>(kModel[i]));
        if (arg(c, 1)) write32(arg(c, 1), 0);
        c.r[2] = 1;
    });
    def("cdvdman", 28, "sceCdStatus", [](Cpu &c) { c.r[2] = cd_status(); });
    def("cdvdman", 37, "sceCdCallback", [](Cpu &c) { c.r[2] = g_cd.callback; g_cd.callback = arg(c, 0); });
    def("cdvdman", 38, "sceCdPause", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 39, "sceCdBreak", [](Cpu &c) { c.r[2] = 1; });
    // The stream functions, numbered in the alphabetical order of the library's export table (Init, Read, Seek, Start, Stat, Stop).
    def("cdvdman", 56, "sceCdStInit", [](Cpu &c) {
        g_st = StreamState{};
        if (trace_cd()) std::fprintf(stderr, "[cd] StInit buffer %u bank %u at 0x%08X\n", arg(c, 0), arg(c, 1), arg(c, 2));
        g_st.buffer_sectors = arg(c, 0);
        g_st.bank_sectors = arg(c, 1);
        g_st.buffer_address = arg(c, 2);
        c.r[2] = 1;
    });
    def("cdvdman", 57, "sceCdStRead", [](Cpu &c) {
        // (sectors, destination in IOP memory, mode 0 = wait / 1 = do not wait, error out): returns the sectors delivered
        const std::uint32_t dst = arg(c, 1), error = arg(c, 3);
        const std::uint32_t sectors = iop_sectors("sceCdStRead", dst, arg(c, 0));
        if (trace_cd()) std::fprintf(stderr, "[cd] StRead %u sectors from %u to 0x%08X mode %u\n", sectors, g_st.position, dst, arg(c, 2));
        const std::uint32_t medium_error = cd_medium_error();
        if (medium_error) cd_read_start();
        if (error) write32(error, medium_error);
        if (!g_st.active || sectors == 0 || (dst & 0x1FFFFFFFu) >= kRamSize || medium_error) { c.r[2] = 0; return; }
        std::vector<std::uint8_t> data(static_cast<std::size_t>(sectors) * disc::kSector);
        disc::read(g_st.position, sectors, data.data());
        for (std::size_t i = 0; i < data.size(); ++i) write8(dst + static_cast<std::uint32_t>(i), data[i]);
        g_st.position += sectors;
        c.r[2] = sectors;
    });
    def("cdvdman", 58, "sceCdStSeek", [](Cpu &c) {
        if (trace_cd()) std::fprintf(stderr, "[cd] StSeek %u (was at %u)\n", arg(c, 0), g_st.position);
        g_st.position = arg(c, 0);
        disc::ready(g_st.position, g_st.buffer_sectors ? g_st.buffer_sectors : 16u);
        c.r[2] = 1;
    });
    def("cdvdman", 59, "sceCdStStart", [](Cpu &c) {
        if (trace_cd()) std::fprintf(stderr, "[cd] StStart %u (was at %u)\n", arg(c, 0), g_st.position);
        if (!cd_read_start()) { c.r[2] = 0; return; }
        g_st.position = arg(c, 0);
        g_st.active = true;
        disc::ready(g_st.position, g_st.buffer_sectors ? g_st.buffer_sectors : 16u);
        c.r[2] = 1;
    });
    def("cdvdman", 60, "sceCdStStat", [](Cpu &c) {
        c.r[2] = g_st.active && cd_disk_ready() == 2 ? g_st.buffer_sectors : 0u;
        if (trace_cd()) std::fprintf(stderr, "[cd] StStat -> %u (position %u)\n", c.r[2], g_st.position);
    });
    def("cdvdman", 61, "sceCdStStop", [](Cpu &c) {
        if (trace_cd()) std::fprintf(stderr, "[cd] StStop at %u\n", g_st.position);
        g_st.active = false;
        c.r[2] = 1;
    });
    def("cdvdman", 74, "sceCdPowerOff", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 75, "sceCdMmode", [](Cpu &c) { c.r[2] = 1; });
    def("cdvdman", 78, "sceCdPOffCallback", [](Cpu &c) { c.r[2] = 0; });
    def("cdvdman", 83, "sceCdReadDvdDualInfo", [](Cpu &c) {
        write32(arg(c, 0), disc::layer1_start() ? 1u : 0u);
        write32(arg(c, 1), disc::layer1_start());
        c.r[2] = 1;
    });
    def("cdvdman", 84, "sceCdLayerSearchFile", [](Cpu &c) {  // (file, path, layer)
        const std::string name = ram_string(arg(c, 1), 256);
        const auto entry = disc::find(name, static_cast<int>(arg(c, 2)));
        if (!entry) { c.r[2] = 0; return; }
        write32(arg(c, 0), entry->sector);
        write32(arg(c, 0) + 4, entry->size);
        c.r[2] = 1;
    });
}

bool cd_busy() { return g_cd.busy; }

// What the drive says about the disc and the tray, for cdvdman's IOP functions and for cdvdfsv's EE commands (the same drive).
std::uint32_t cd_disk_type() {
    switch (disc::tray()) {
    case disc::Tray::open: return 0x00;
    case disc::Tray::detecting:
        if (disc::detect_left() > 24) return 0x01;  // the first six vblanks: CDVD_TYPE_DETCT
        return disc::layer1_start() ? 0x04u : 0x03u;  // CDVD_TYPE_DETCTDVDD / DETCTDVDS
    case disc::Tray::closed: return disc::is_open() ? 0x14u : 0x00u;
    }
    return 0x00;
}

std::uint32_t cd_disk_ready() { return disc::tray() == disc::Tray::closed && disc::is_open() ? 2u : 6u; }

std::uint32_t cd_status() {
    switch (disc::tray()) {
    case disc::Tray::open: return 0x01;
    case disc::Tray::detecting: return 0x02;
    case disc::Tray::closed:
        if (!disc::is_open()) return 0x00;  // CDVD_STAT_STOP
        return g_cd.busy ? 0x06u : 0x0Au;
    }
    return 0x00;
}

std::uint32_t cd_tray_req(std::uint32_t param) {  // sceCdTrayReq's mode: 0 opens the tray, 1 closes it; the answer is 1
    if (param == 0) disc::open_tray();
    else if (param == 1) disc::close_tray();
    return 1;
}

bool cd_tray_open() { return disc::tray() == disc::Tray::open; }

std::uint32_t cd_medium_error() {
    if (disc::tray() == disc::Tray::open) return 0x11;       // CDVD_ERR_OPENS
    if (disc::tray() == disc::Tray::detecting) return 0x13;  // CDVD_ERR_NORDY
    return disc::is_open() ? 0u : 0x12u;                     // CDVD_ERR_NODISC
}

bool cd_read_start() {
    g_cd.error = cd_medium_error();
    return g_cd.error == 0;
}

bool cd_read_interrupted(std::uint32_t generation) {
    g_cd.error = generation != disc::generation() ? 0x31u : cd_medium_error();  // TRMOPN when the medium changed under the read
    return g_cd.error != 0;
}

std::uint32_t cd_error() {
    if (g_cd.error == 0x31) return g_cd.error;  // an interrupted read reports TRMOPN even while the tray is still open
    if (disc::tray() != disc::Tray::closed) return cd_medium_error();
    return g_cd.error;
}

std::uint32_t cd_ready_timeout_ms() { return static_cast<std::uint32_t>(std::max(g_cd.sync_timeout, 0)); }

void cd_tick() {
    if (disc::tray() != disc::Tray::closed) return;
    if (g_cd.error == 0x11 || g_cd.error == 0x12 || g_cd.error == 0x13 || g_cd.error == 0x31)
        g_cd.error = disc::is_open() ? 0u : 0x12u;
}

}

std::int32_t load_module(const std::string &path, const std::string &args, std::function<void(int, int)> done) {
    std::vector<std::uint8_t> data;
    std::string lower = path;
    for (char &ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (lower.rfind("cdrom", 0) == 0) data = kernel::read_disc_file(path);
    if (data.empty() && lower.rfind("rom0:", 0) != 0) {
        // one word more for the log: a file that is not on the disc (a wrong name, or an image that lacks it) is not the same problem as
        // one that is there but has no bytes (a damaged image), and a name that is not a disc path (cdrom...) is read from nowhere
        const auto entry = lower.rfind("cdrom", 0) == 0 ? disc::find(path) : std::nullopt;
        const char *why = lower.rfind("cdrom", 0) != 0 ? "not a disc path" : !entry || entry->directory ? "file not found" : entry->size == 0 ? "file is empty" : "file could not be read";
        std::fprintf(stderr, "[iop] cannot read module %s: %s\n", path.c_str(), why);
    }
    return load_module_buffer(data, path, args, std::move(done));
}

}

namespace ps2::iop::kernel {

namespace {

// A save state keeps the disc as a full path: one written while the run's folder made "games/so3/disc.iso" meaningful must still
// load from another folder (the launcher starts in the worktree, scripts elsewhere).
std::string full_disc_path(const std::string &p) {
    if (p.empty()) return p;
    std::error_code error;
    const std::filesystem::path a = std::filesystem::absolute(os::path(p), error);
    return error ? p : os::utf8(a.lexically_normal());
}

bool same_disc_file(const std::string &a, const std::string &b) {
    if (a.empty() || b.empty()) return a == b;
    if (a == b) return true;
    std::error_code error;
    const auto pa = std::filesystem::absolute(os::path(a), error).lexically_normal();
    const auto pb = std::filesystem::absolute(os::path(b), error).lexically_normal();
    if (!error && pa == pb) return true;
    return std::filesystem::equivalent(pa, pb, error) && !error;  // the same image under another name or case
}

// The disc a loaded state asks for: its path when that still exists, else this run's boot or second disc with the same file name
// (an older state with a relative path, or images moved to another folder).
std::string state_disc(const std::string &stored) {
    std::error_code error;
    if (stored.empty() || std::filesystem::exists(os::path(stored), error)) return stored;
    const auto lower = [](std::string t) {
        for (char &c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return t;
    };
    const std::string name = lower(os::utf8(os::path(stored).filename()));
    for (const std::string *candidate : {&g_options.disc_path, &g_options.disc2_path})
        if (!candidate->empty() && lower(os::utf8(os::path(*candidate).filename())) == name) {
            std::fprintf(stderr, "[cdvd] state disc %s not found, using %s (same file name)\n", stored.c_str(), candidate->c_str());
            return *candidate;
        }
    // A state made on another PC names its discs differently ("disc2.iso" there, "... (Disc 2).iso" here): match by the disc number
    // in the name ("disc2", "disc 2", "(disc 2)"; a name without one is disc 1).
    const auto disc_number = [](const std::string &n) {
        const auto at = n.find("disc");
        if (at == std::string::npos) return 1;
        for (std::size_t i = at + 4; i < n.size() && i < at + 8; ++i) {
            if (std::isdigit(static_cast<unsigned char>(n[i]))) return n[i] - '0';
            if (n[i] != ' ' && n[i] != '_' && n[i] != '-' && n[i] != '(') break;
        }
        return 1;
    };
    const int want = disc_number(name);
    for (const std::string *candidate : {&g_options.disc_path, &g_options.disc2_path})
        if (!candidate->empty() && disc_number(lower(os::utf8(os::path(*candidate).filename()))) == want) {
            std::fprintf(stderr, "[cdvd] state disc %s not found, using %s (disc %d)\n", stored.c_str(), candidate->c_str(), want);
            return *candidate;
        }
    return stored;
}

}  // namespace

void cdvd_state(ps2::state::Stream &s) {
    s.tag("cdvd");
    s.pod(g_cd.busy);
    s.pod(g_cd.callback);
    s.pod(g_cd.error);
    s.vec(g_cd.sync_waiters);
    if (s.version() >= 6) s.pod(g_st);
    if (s.version() >= 11) s.map(g_cd.ready_waiters);
    else if (s.loading()) g_cd.ready_waiters.clear();
    if (s.version() < 11) {
        if (s.loading()) {
            if (disc::path() != g_options.disc_path) {
                if (g_options.disc_path.empty()) disc::eject();
                else if (!disc::open(g_options.disc_path)) throw std::runtime_error("the boot disc of this state could not be opened: " + g_options.disc_path);
            }
            disc::restore_tray(disc::Tray::closed, 0, 0);  // jobs in older states predate generations and have Job::d == 0
            cd_tick();
        }
        return;
    }
    s.tag("disc");
    std::string path = s.loading() ? std::string() : full_disc_path(disc::path());
    std::uint8_t tray = static_cast<std::uint8_t>(disc::tray());
    std::int32_t detect_left = disc::detect_left();
    std::uint32_t generation = disc::generation();
    s.str(path);
    s.pod(tray);
    s.pod(detect_left);
    s.pod(generation);
    if (!s.loading()) return;
    if (tray > static_cast<std::uint8_t>(disc::Tray::detecting)) throw std::runtime_error("invalid tray state in save state");
    if (detect_left < 0 || detect_left > 30 || (tray != static_cast<std::uint8_t>(disc::Tray::detecting) && detect_left != 0))
        throw std::runtime_error("invalid disc detection countdown in save state");
    path = state_disc(path);
    if (!same_disc_file(path, disc::path())) {
        if (path.empty()) disc::eject();
        else if (!disc::open(path)) throw std::runtime_error("the disc of this state could not be opened: " + path);
    }
    disc::restore_tray(static_cast<disc::Tray>(tray), detect_left, generation);
    cd_tick();
}

}
