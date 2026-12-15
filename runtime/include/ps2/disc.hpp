#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace ps2::disc {

inline constexpr std::uint32_t kSector = 2048;

struct Entry {
    std::uint32_t sector;
    std::uint32_t size;
    bool directory;
};

using Reader = std::function<std::size_t(std::uint64_t offset, void *out, std::size_t size)>;
using Probe = std::function<bool(std::uint64_t offset, std::size_t size)>;

bool open(const std::string &path);
bool open(const std::string &name, std::uint64_t size, Reader reader, Probe probe = {});
bool is_open();
bool read(std::uint32_t sector, std::uint32_t count, void *out);
bool ready(std::uint32_t sector, std::uint32_t count);

// The tray: a disc change while the game runs (docs/disc-boot.md). open_tray is the guest's tray request and keeps the medium;
// eject is the menu's removal of that medium. insert mounts an image and closes the tray, and the drive reports "detecting" for
// 30 vblanks. While the tray is not closed, read and find fail. insert keeps the old image and tray when the new one cannot be
// opened. path is the mounted image as it was given to open, "" with none. generation changes whenever a pending read must not
// complete against the current drive contents. restore_tray is for a save state, after its image has mounted successfully.
enum class Tray : std::uint8_t { closed = 0, open = 1, detecting = 2 };
void open_tray();
void eject();
void close_tray();
bool insert(const std::string &path);
void set_tray(Tray tray);
void restore_tray(Tray tray, int detection_frames, std::uint32_t generation);
Tray tray();
const std::string &path();
std::uint32_t generation();
int detect_left();
void tick();
std::optional<Entry> find(const std::string &path);  // layer 0's file system first, as cdvdman's sceCdSearchFile
std::optional<Entry> find(const std::string &path, int layer);  // sceCdLayerSearchFile: layer 1's entry when it has one
std::uint32_t layer1_start();
std::uint64_t sector_count();

// Read SYSTEM.CNF's BOOT2 file from the open ISO without extracting it. Returns its guest path and exact ELF bytes.
// Host allocation limits: 64 KiB for SYSTEM.CNF and 128 MiB for the ELF (including non-loadable/debug data).
// On failure outputs are cleared and why explains the problem.
bool read_boot_elf(std::string &program, std::vector<std::uint8_t> &elf, std::string &why);

}
