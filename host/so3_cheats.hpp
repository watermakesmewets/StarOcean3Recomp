#pragma once

// Star Ocean: Till the End of Time native in-game cheats (Disc 1 SLUS_204.88 and Disc 2 SLUS_208.91 load the same program, so
// every address below holds on both discs). Operates directly on live EE RAM with the game's XOR encoding and anti-tamper
// checksums kept valid:
//   - FOL:         base = *(u32*)(0x001CA220), value at +0x3C ^ 0x7CE3C7F7, u16 LCG checksum at +0xAC (seed +0xAE)
//   - Character:   0xC4-byte record. Party roster = *(u32*)(0x001CA224) + 8, 8 slots; a battle actor holds its own copy at
//                  actor + 8. id u32 +0x00 (1..10, 0 = empty slot), level u16 +0x04 ^ 0x7E93, u32 stats ^ 0x7DE3F7E3, salt +0xA8:
//                  EXP +0x0C (aux +0x08, chk +0x88), HP base/max/current +0x10/+0x14/+0x18 (chk +0x8C),
//                  MP base/max/current +0x1C/+0x20/+0x24 (chk +0x90), Fury floats +0x28/+0x2C/+0x30
//   - Skill SP/CP: base = *(u32*)(0x001CA228) + 8, 8 slots * 0x114, SP at +0x18 ^ 0x7E93, CP at +0x1A ^ 0x7E93, chk +0xF4, salt +0x10C
//   - Battle:      BM = *(u32*)(0x001B6470) (0 outside battle), party table = *(BM + 0x20), actors at +0x24/+0x28/+0x2C
//   - Bonus Gauge: base = *(u32*)(0x001CA230) + 8, node = w0 + 8 + (w1 ^ 20114),
//                  gauge = (*(node+12) ^ *(node+4)) - 689 (max 6400), flags at +0/+20 (0x0F = all 4 bonuses)
//   - Trophies:    list = *(u32*)(0x001CA220) + 0x1B0: count u32 +0 (300), bytes u32 +4 (38), block u32 +8 (bits at block + 8,
//                  bit i = trophy i earned), card id +0x14, seed +0x18, check +0x1C (300-step LCG over the bits, see trophy_check);
//                  the game clears the list when the check is wrong. Battle Trophy file BASLUS-20488BTLCOL: card id +0, the same
//                  38 bytes + seed + check at +0x4B4, then 300 thumbnail records of 0xF10 bytes from +0x4E2
//   - Inventory:   inv = *(u32*)(0x001B6500) + 8, def = *(u32*)(0x001B64F8) (750 x 32 B, category +19, price +8),
//                  3000x16B slots + 4B DLL at +48000 + 12B headers at +60000 (head s16 +0, count +8, equipped +9,
//                  battle-list count +10 when flag +11 & 0x20)

#include <cstdint>
#include <string>

namespace ps2::so3_cheats {

// The window turns the cheats on only for Star Ocean 3; everything below does nothing (and says so) when off.
void set_enabled(bool on);
bool enabled();

// Read current party FOL; returns false when no active save is loaded in EE RAM.
bool read_fol(const std::uint8_t *ram, std::uint32_t &out_fol);

// Format FOL with thousands separators, or "Load a save first" if unavailable.
std::string fol_label(const std::uint8_t *ram);

// Add `delta` FOL (clamped to 99,999,999). Returns a short status note for the quick menu.
std::string add_fol(std::uint8_t *ram, std::uint32_t delta);

// Set party FOL to 99,999,999. Returns a short status note for the quick menu.
std::string max_fol(std::uint8_t *ram);

// Refill current HP and MP to max for every party member (and the fighters, in battle).
std::string refill_party_hp_mp(std::uint8_t *ram);

// Raise base, max and current HP to 99,999 and MP to 9,999 for every party member (and the fighters, in battle).
std::string max_party_hp_mp(std::uint8_t *ram);

// Add `delta` EXP (clamped to 999,999,999) to every party member.
std::string add_party_exp(std::uint8_t *ram, std::uint32_t delta);

// Fill every party member's EXP to 999,999,999: the game levels each one up to 255, with the stat gains, at the end of the next battle.
std::string max_party_level(std::uint8_t *ram);

// Set Skill Points (SP) to 9,999 for every party member.
std::string max_party_sp(std::uint8_t *ram);

// Set CP to its cap of 15 for every party member.
std::string max_party_cp(std::uint8_t *ram);

// Boost all owned consumables and synthesis materials to max stack (20).
std::string boost_owned_items(std::uint8_t *ram);

// Add one of every real item the party does not own yet (weapons, armor, accessories, items, materials).
std::string give_all_items(std::uint8_t *ram);

// Earn all 300 Battle Trophies (the game's own list in EE RAM, with its check value kept valid). The game writes them to the
// memory card's Battle Trophy file the next time it saves; a card without that file keeps them for this session only.
std::string unlock_all_trophies(std::uint8_t *ram);

// Continuous toggles (applied once per vblank when enabled).
bool infinite_hp_mp();
void set_infinite_hp_mp(bool on);

bool infinite_fury();
void set_infinite_fury(bool on);
// Fury held at 99% instead (at 100% a character guards and stands still); turning one Fury lock on turns the other off.
bool fury_99();
void set_fury_99(bool on);

bool max_bonus_gauge();
void set_max_bonus_gauge(bool on);

bool fol_lock();             // keeps FOL at 99,999,999
void set_fol_lock(bool on);

bool bonus_on_battle();      // fills the Bonus Gauge (all four bonuses) once at the start of every battle
void set_bonus_on_battle(bool on);

// Code cheats (game code patched through its own CodeBreaker codes, applied every vblank while on): 0 save anywhere,
// 1 enemies start with 1 HP, 2 all shop items cost 1 Fol, 3 full EXP for every member, 4 infinite item use in battle.
constexpr int kCodeCheatCount = 5;
bool code_cheat(int k);
void set_code_cheat(int k, bool on);

void tick(std::uint8_t *ram);

}  // namespace ps2::so3_cheats
