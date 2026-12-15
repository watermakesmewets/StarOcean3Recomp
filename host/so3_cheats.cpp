#include "so3_cheats.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <functional>

namespace ps2::so3_cheats {
namespace {

constexpr std::uint32_t kRamSize = 32u * 1024u * 1024u;

// Every address and offset in this file was measured in savestate dumps read 8 bytes early (the dump's EE RAM starts at file
// offset 0x5C4, the analysis used 0x5BC), so each one is the real address + 8 and every in-object offset is the real one + 8.
// The public functions look at EE RAM through view(): view(ram)[a] == ram[a - 8], which makes all of them right at once.
// Checked against SLUS_204.88: the code at 0x101000 matches the ELF only at dump offset 0x5C4, and the game's own trophy code
// (0x40ec18: bits at *(list + 8)) agrees with this file's list + 0x1B0 / block + 8 only through view().
constexpr std::uint32_t kViewShift = 8u;
std::uint8_t *view(std::uint8_t *ram) { return ram ? ram - kViewShift : nullptr; }
const std::uint8_t *view(const std::uint8_t *ram) { return ram ? ram - kViewShift : nullptr; }

// Party / FOL block (SLUS_204.88)
constexpr std::uint32_t kFolPtrAddr = 0x001CA220u;
constexpr std::uint32_t kFolOff = 0x3Cu;
constexpr std::uint32_t kFolHashStart = 0x2Eu;
constexpr std::uint32_t kFolChkOff = 0xACu;
constexpr std::uint32_t kFolSeedOff = 0xAEu;
constexpr std::uint32_t kFolHashLen = kFolChkOff - kFolHashStart;  // 126 bytes
constexpr std::uint32_t kFolXor = 0x7CE3C7F7u;
constexpr std::uint32_t kFolMax = 99999999u;

// Character record (0xC4 bytes): the party roster holds 8, a battle actor holds its own copy at actor + 8.
constexpr std::uint32_t kPartyPtrAddr = 0x001CA224u;
constexpr std::uint32_t kPartyBaseOff = 8u;
constexpr std::uint32_t kCharStride = 0xC4u;  // 196 bytes
constexpr int kMaxPartySlots = 8;
constexpr std::uint32_t kMaxCharId = 10u;
constexpr std::uint32_t kStatXor = 0x7DE3F7E3u;
constexpr std::uint32_t kExpMax = 999999999u;
constexpr std::uint32_t kHpCap = 99999u;
constexpr std::uint32_t kMpCap = 9999u;

constexpr std::uint32_t kOffId = 0x00u;
constexpr std::uint32_t kOffExpAux = 0x08u;
constexpr std::uint32_t kOffExp = 0x0Cu;
constexpr std::uint32_t kOffHp = 0x10u;  // base, max, current (u32 each)
constexpr std::uint32_t kOffMp = 0x1Cu;  // base, max, current
constexpr std::uint32_t kOffChkExp = 0x88u;
constexpr std::uint32_t kOffChkHp = 0x8Cu;
constexpr std::uint32_t kOffChkMp = 0x90u;
constexpr std::uint32_t kOffSalt = 0xA8u;  // 168

// Party skill points (SP) structs (SLUS_204.88)
constexpr std::uint32_t kSkillPtrAddr = 0x001CA228u;
constexpr std::uint32_t kSkillBaseOff = 8u;
constexpr std::uint32_t kSkillStride = 0x114u;  // 276 bytes
constexpr std::uint32_t kSkillOffSp = 0x18u;    // +24 (s16 ^ 0x7E93)
constexpr std::uint32_t kSkillOffCp = 0x1Au;    // +26 (s16 ^ 0x7E93)
constexpr std::uint32_t kSkillOffChk = 0xF4u;   // +244
constexpr std::uint32_t kSkillOffSalt = 0x10Cu; // +268
constexpr std::uint16_t kSkillXor16 = 0x7E93u;
constexpr std::int16_t kSpMax = 9999;
constexpr std::int16_t kCpMax = 15;  // every late-game save sits at 15

// Live battle (SLUS_204.88)
constexpr std::uint32_t kBattleMgrPtrAddr = 0x001B6470u;
constexpr std::uint32_t kBattlePartyTableOff = 0x20u;
constexpr std::uint32_t kBattlePartyActorsOff = 0x24u;  // 3 active party actors
constexpr int kMaxBattleParty = 3;
constexpr std::uint32_t kActorStatOff = 8u;
constexpr std::uint32_t kActorMaxFuryOff = 0x2Cu;
constexpr std::uint32_t kActorCurFuryOff = 0x30u;
constexpr std::uint32_t kFury100Bits = 0x44C80000u;  // 1600.0f == 100% Fury
constexpr std::uint32_t kFury99Bits = 0x44C60000u;   // 1584.0f == 99%: full attacks, but not the 100% guard that stops a character

// Bonus Battle Gauge (SLUS_204.88)
constexpr std::uint32_t kBonusPtrAddr = 0x001CA230u;
constexpr std::uint32_t kBonusOffXor = 20114u;       // 0x4E92
constexpr std::uint32_t kBonusGaugeBias = 689u;
constexpr std::uint32_t kBonusGaugeMax = 6400u;      // 100% full
constexpr std::uint32_t kBonusFlagsXorA = 0x006319F6u;
constexpr std::uint32_t kBonusFlagsXorB = 0x0072EF77u;
constexpr std::uint32_t kBonusFlagsChkXor = 0x0011F681u;  // A ^ B
constexpr std::uint32_t kBonusAllFlags = 0x0Fu;           // 3x EXP + 2x FOL + HP/MP + 2x SP

// Inventory table (SLUS_204.88)
constexpr std::uint32_t kInvPtrAddr = 0x001B6500u;   // gp - 31480
constexpr std::uint32_t kDefPtrAddr = 0x001B64F8u;   // gp - 31488
constexpr std::uint32_t kInvBodyOff = 8u;
constexpr std::uint32_t kInvDllOff = 48000u;         // 3000 * 4 bytes {s16 prev, s16 next}
constexpr std::uint32_t kInvHdrOff = 60000u;         // 750 * 12 bytes per-item headers
constexpr std::uint32_t kInvNormCntOff = 0x10000u + 5924u;  // normal item slot count (max 2900)
constexpr int kMaxItemDefs = 750;
constexpr std::uint32_t kDefStride = 32u;
constexpr std::uint32_t kDefPriceOff = 8u;
constexpr std::uint32_t kDefCatOff = 19u;
constexpr std::uint8_t kCatDummy = 0x80u;            // placeholder entries: no price, never owned
constexpr int kFirstNormSlot = 101;                  // 1-based (slots 1..100 are key items)
constexpr int kLastNormSlot = 3000;
constexpr int kMaxNormItems = 2900;
constexpr int kMaxItemStack = 20;
constexpr std::uint8_t kSlotUsed = 0x40u;            // slot byte 13
constexpr std::uint8_t kHdrBattleList = 0x20u;       // header byte 11: the item is in the battle item list, byte 10 counts it too

std::atomic<bool> g_enabled{false};
std::atomic<bool> g_inf_hp_mp{false};
std::atomic<bool> g_inf_fury{false};
std::atomic<bool> g_fury_99{false};
std::atomic<bool> g_max_bonus{false};
std::atomic<bool> g_fol_lock{false};
std::atomic<bool> g_bonus_on_battle{false};
bool g_was_in_battle = false;
bool g_bonus_pending = false;

const char *const kOff = "Cheats are for Star Ocean 3 only.";

std::uint16_t rd16(const std::uint8_t *ram, std::uint32_t addr) {
    std::uint16_t v = 0;
    std::memcpy(&v, ram + addr, sizeof(v));
    return v;
}

std::uint32_t rd32(const std::uint8_t *ram, std::uint32_t addr) {
    std::uint32_t v = 0;
    std::memcpy(&v, ram + addr, sizeof(v));
    return v;
}

void wr16(std::uint8_t *ram, std::uint32_t addr, std::uint16_t v) {
    std::memcpy(ram + addr, &v, sizeof(v));
}

void wr32(std::uint8_t *ram, std::uint32_t addr, std::uint32_t v) {
    std::memcpy(ram + addr, &v, sizeof(v));
}

bool in_ram(std::uint32_t addr, std::uint32_t size) { return addr >= 0x00100000u && addr < kRamSize && size <= kRamSize - addr; }

// Exact mirror of SLUS_204.88 function 0x00457470.
std::uint16_t party_checksum(std::uint16_t seed, const std::uint8_t *buf, std::uint32_t len) {
    std::uint32_t h = seed;
    for (std::uint32_t i = 0; i < len; ++i) {
        h = (h * 0x0019660Du + 0x3C6EF35Fu) + (static_cast<std::uint32_t>(buf[i]) << 8);
    }
    return static_cast<std::uint16_t>(h & 0xFFFFu);
}

bool valid_fol_base(const std::uint8_t *ram, std::uint32_t &out_base) {
    if (!ram) return false;
    const std::uint32_t base = rd32(ram, kFolPtrAddr);
    if (!in_ram(base, 0x100u)) return false;
    const std::uint16_t got = rd16(ram, base + kFolChkOff);
    const std::uint16_t seed = rd16(ram, base + kFolSeedOff);
    if (party_checksum(seed, ram + base + kFolHashStart, kFolHashLen) != got) return false;
    out_base = base;
    return true;
}

std::string fmt_commas(std::uint32_t n) {
    std::string s = std::to_string(n);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<std::size_t>(i), 1, ',');
    return s;
}

std::string members(int n) { return std::to_string(n) + " party member" + (n == 1 ? "" : "s"); }

bool set_fol_internal(std::uint8_t *ram, std::uint32_t new_fol, std::uint32_t &written_out) {
    std::uint32_t base = 0;
    if (!valid_fol_base(ram, base)) return false;
    const std::uint32_t clamped = std::min(new_fol, kFolMax);
    wr32(ram, base + kFolOff, clamped ^ kFolXor);
    const std::uint16_t seed = rd16(ram, base + kFolSeedOff);
    const std::uint16_t chk = party_checksum(seed, ram + base + kFolHashStart, kFolHashLen);
    wr16(ram, base + kFolChkOff, chk);
    written_out = clamped;
    return true;
}

// --- character records ---

bool live_record(const std::uint8_t *ram, std::uint32_t c) {
    if (!in_ram(c, kCharStride)) return false;
    const std::uint32_t id = rd32(ram, c + kOffId);
    return id >= 1u && id <= kMaxCharId && rd32(ram, c + kOffSalt) != 0;
}

// HP and MP: three raw u32 (base, max, current) and a checksum (current ^ (base + max)) ^ salt.
bool triple_ok(const std::uint8_t *ram, std::uint32_t c, std::uint32_t off, std::uint32_t chk_off) {
    const std::uint32_t salt = rd32(ram, c + kOffSalt);
    return rd32(ram, c + chk_off) == ((rd32(ram, c + off + 8u) ^ (rd32(ram, c + off) + rd32(ram, c + off + 4u))) ^ salt);
}

void write_triple(std::uint8_t *ram, std::uint32_t c, std::uint32_t off, std::uint32_t chk_off, std::uint32_t base_raw,
                  std::uint32_t max_raw, std::uint32_t cur_raw) {
    const std::uint32_t salt = rd32(ram, c + kOffSalt);
    wr32(ram, c + off, base_raw);
    wr32(ram, c + off + 4u, max_raw);
    wr32(ram, c + off + 8u, cur_raw);
    wr32(ram, c + chk_off, (cur_raw ^ (base_raw + max_raw)) ^ salt);
}

// current = max; true when the group was valid
bool refill_triple(std::uint8_t *ram, std::uint32_t c, std::uint32_t off, std::uint32_t chk_off) {
    if (!triple_ok(ram, c, off, chk_off)) return false;
    const std::uint32_t max_raw = rd32(ram, c + off + 4u);
    const std::uint32_t max_v = max_raw ^ kStatXor;
    if (max_v == 0 || max_v > kHpCap) return false;
    if (rd32(ram, c + off + 8u) != max_raw) write_triple(ram, c, off, chk_off, rd32(ram, c + off), max_raw, max_raw);
    return true;
}

bool raise_triple(std::uint8_t *ram, std::uint32_t c, std::uint32_t off, std::uint32_t chk_off, std::uint32_t cap) {
    if (!triple_ok(ram, c, off, chk_off)) return false;
    const std::uint32_t v = cap ^ kStatXor;
    write_triple(ram, c, off, chk_off, v, v, v);
    return true;
}

bool exp_ok(const std::uint8_t *ram, std::uint32_t c) {
    const std::uint32_t salt = rd32(ram, c + kOffSalt);
    return rd32(ram, c + kOffChkExp) == (salt ^ (rd32(ram, c + kOffExp) ^ (rd32(ram, c + kOffExpAux) + salt)));
}

void write_exp(std::uint8_t *ram, std::uint32_t c, std::uint32_t exp) {
    const std::uint32_t salt = rd32(ram, c + kOffSalt);
    const std::uint32_t raw = exp ^ kStatXor;
    wr32(ram, c + kOffExp, raw);
    wr32(ram, c + kOffChkExp, salt ^ (raw ^ (rd32(ram, c + kOffExpAux) + salt)));
}

// Calls fn on each live roster record and, in battle, on each fighter's copy; returns how many roster members fn accepted.
int for_each_record(std::uint8_t *ram, const std::function<bool(std::uint32_t)> &fn) {
    if (!ram) return 0;
    int roster = 0;
    const std::uint32_t party = rd32(ram, kPartyPtrAddr);
    if (in_ram(party, kPartyBaseOff + kMaxPartySlots * kCharStride)) {
        for (int i = 0; i < kMaxPartySlots; ++i) {
            const std::uint32_t c = party + kPartyBaseOff + static_cast<std::uint32_t>(i) * kCharStride;
            if (live_record(ram, c) && fn(c)) ++roster;
        }
    }
    const std::uint32_t bm = rd32(ram, kBattleMgrPtrAddr);
    if (bm != 0 && in_ram(bm, 0x40u)) {
        const std::uint32_t pt = rd32(ram, bm + kBattlePartyTableOff);
        if (in_ram(pt, kBattlePartyActorsOff + kMaxBattleParty * 4u)) {
            for (int i = 0; i < kMaxBattleParty; ++i) {
                const std::uint32_t actor = rd32(ram, pt + kBattlePartyActorsOff + static_cast<std::uint32_t>(i) * 4u);
                if (!in_ram(actor, kActorStatOff + kCharStride)) continue;
                const std::uint32_t c = actor + kActorStatOff;
                if (live_record(ram, c)) fn(c);
            }
        }
    }
    return roster;
}

int refill_hp_mp_count(std::uint8_t *ram) {
    return for_each_record(ram, [ram](std::uint32_t c) {
        const bool hp = refill_triple(ram, c, kOffHp, kOffChkHp);
        const bool mp = refill_triple(ram, c, kOffMp, kOffChkMp);
        return hp || mp;
    });
}

int apply_infinite_fury(std::uint8_t *ram, std::uint32_t value = kFury100Bits) {
    if (!ram) return 0;
    const std::uint32_t bm = rd32(ram, kBattleMgrPtrAddr);
    if (bm == 0 || !in_ram(bm, 0x40u)) return 0;
    const std::uint32_t pt = rd32(ram, bm + kBattlePartyTableOff);
    if (!in_ram(pt, kBattlePartyActorsOff + kMaxBattleParty * 4u)) return 0;
    int updated = 0;
    for (int i = 0; i < kMaxBattleParty; ++i) {
        const std::uint32_t actor = rd32(ram, pt + kBattlePartyActorsOff + static_cast<std::uint32_t>(i) * 4u);
        if (!in_ram(actor, kActorStatOff + kActorCurFuryOff + 4u)) continue;
        const std::uint32_t stat = actor + kActorStatOff;
        if (rd32(ram, stat + kActorMaxFuryOff) != kFury100Bits) continue;
        wr32(ram, stat + kActorCurFuryOff, value);
        ++updated;
    }
    return updated;
}

bool apply_max_bonus_gauge(std::uint8_t *ram) {
    if (!ram) return false;
    const std::uint32_t base = rd32(ram, kBonusPtrAddr);
    if (!in_ram(base, 16u)) return false;
    const std::uint32_t w0 = rd32(ram, base + 8u);
    const std::uint32_t w1 = rd32(ram, base + 12u);
    const std::uint32_t node = w0 + 8u + (w1 ^ kBonusOffXor);
    if (!in_ram(node, 24u)) return false;
    const std::uint32_t n0 = rd32(ram, node + 0u);
    const std::uint32_t n20 = rd32(ram, node + 20u);
    if ((n0 ^ kBonusFlagsChkXor) != n20) return false;
    const std::uint32_t salt = rd32(ram, node + 4u);
    wr32(ram, node + 12u, (kBonusGaugeMax + kBonusGaugeBias) ^ salt);
    wr32(ram, node + 0u, kBonusAllFlags ^ kBonusFlagsXorA);
    wr32(ram, node + 20u, kBonusAllFlags ^ kBonusFlagsXorB);
    return true;
}

bool in_battle(const std::uint8_t *ram) {
    const std::uint32_t bm = rd32(ram, kBattleMgrPtrAddr);
    if (bm == 0 || !in_ram(bm, 0x40u)) return false;
    return in_ram(rd32(ram, bm + kBattlePartyTableOff), kBattlePartyActorsOff + kMaxBattleParty * 4u);
}

// --- skill block (SP / CP) ---

std::uint32_t skill_chk(std::int16_t sp_raw, std::int16_t cp_raw, std::uint32_t salt) {
    return (static_cast<std::uint32_t>(static_cast<std::int32_t>(sp_raw)) ^
            (static_cast<std::uint32_t>(static_cast<std::int32_t>(cp_raw)) + salt)) ^
           salt;
}

// sets SP (want_sp >= 0) and/or CP (want_cp >= 0) on every party member; returns how many were changed
int set_skill_points(std::uint8_t *ram, int want_sp, int want_cp) {
    if (!ram) return 0;
    const std::uint32_t skill = rd32(ram, kSkillPtrAddr);
    const std::uint32_t party = rd32(ram, kPartyPtrAddr);
    if (!in_ram(skill, kSkillBaseOff + kMaxPartySlots * kSkillStride)) return 0;
    if (!in_ram(party, kPartyBaseOff + kMaxPartySlots * kCharStride)) return 0;
    int updated = 0;
    for (int i = 0; i < kMaxPartySlots; ++i) {
        // the skill block's slots follow the roster's: an empty roster slot (id 0) is left alone
        if (!live_record(ram, party + kPartyBaseOff + static_cast<std::uint32_t>(i) * kCharStride)) continue;
        const std::uint32_t c = skill + kSkillBaseOff + static_cast<std::uint32_t>(i) * kSkillStride;
        const std::uint32_t salt = rd32(ram, c + kSkillOffSalt);
        if (salt == 0) continue;
        std::int16_t sp = static_cast<std::int16_t>(rd16(ram, c + kSkillOffSp));
        std::int16_t cp = static_cast<std::int16_t>(rd16(ram, c + kSkillOffCp));
        if (rd32(ram, c + kSkillOffChk) != skill_chk(sp, cp, salt)) continue;
        if (want_sp >= 0) sp = static_cast<std::int16_t>(static_cast<std::uint16_t>(want_sp) ^ kSkillXor16);
        if (want_cp >= 0) cp = static_cast<std::int16_t>(static_cast<std::uint16_t>(want_cp) ^ kSkillXor16);
        wr16(ram, c + kSkillOffSp, static_cast<std::uint16_t>(sp));
        wr16(ram, c + kSkillOffCp, static_cast<std::uint16_t>(cp));
        wr32(ram, c + kSkillOffChk, skill_chk(sp, cp, salt));
        ++updated;
    }
    return updated;
}

// --- inventory ---

std::uint16_t inv_slot_checksum(const std::uint8_t *slot) {
    const std::uint16_t w0 = rd16(slot, 0u);
    const std::uint16_t w1 = rd16(slot, 2u);
    const std::uint16_t w2 = rd16(slot, 4u);
    const std::uint16_t w3 = rd16(slot, 6u);
    const std::uint16_t w4 = rd16(slot, 8u);
    const std::uint16_t w5 = rd16(slot, 10u);
    const std::uint32_t sh = (static_cast<std::uint32_t>(slot[13]) >> 3) & 3u;
    const std::uint32_t a = static_cast<std::uint32_t>(w0) + w2 + w4;
    const std::uint32_t b = static_cast<std::uint32_t>(w1) + w3 + w5;
    return static_cast<std::uint16_t>(((a ^ b) ^ (33743u << sh)) & 0xFFFFu);
}

struct Inventory {
    std::uint8_t *ram = nullptr;
    std::uint32_t inv = 0, def = 0;
    std::uint16_t norm_cnt = 0;
    int next_free = kFirstNormSlot;

    bool open(std::uint8_t *r) {
        ram = r;
        if (!ram) return false;
        const std::uint32_t p_inv = rd32(ram, kInvPtrAddr);
        def = rd32(ram, kDefPtrAddr);
        if (!in_ram(p_inv, kInvBodyOff + kInvNormCntOff + 4u) || !in_ram(def, kMaxItemDefs * kDefStride)) return false;
        inv = p_inv + kInvBodyOff;
        norm_cnt = rd16(ram, inv + kInvNormCntOff);
        return norm_cnt <= kMaxNormItems;
    }
    std::uint32_t slot_addr(int slot) const { return inv + static_cast<std::uint32_t>(slot - 1) * 16u; }
    std::uint32_t hdr_addr(int id) const { return inv + kInvHdrOff + static_cast<std::uint32_t>(id) * 12u; }
    std::uint32_t def_addr(int id) const { return def + static_cast<std::uint32_t>(id) * kDefStride; }
    bool full() const { return norm_cnt >= kMaxNormItems; }

    // a free normal slot, or 0
    int take_free() {
        while (next_free <= kLastNormSlot && (ram[slot_addr(next_free) + 13u] & kSlotUsed) != 0) ++next_free;
        return next_free <= kLastNormSlot ? next_free++ : 0;
    }

    // fills `slot` with the 16 bytes in `bytes` and puts it at the head of item `id`'s list
    void link(int id, int slot, const std::uint8_t *bytes) {
        const std::uint32_t hdr = hdr_addr(id);
        std::memcpy(ram + slot_addr(slot), bytes, 16u);
        const std::int16_t old_head = static_cast<std::int16_t>(rd16(ram, hdr + 0u));
        wr16(ram, hdr + 0u, static_cast<std::uint16_t>(slot));
        const std::uint32_t dll_new = inv + kInvDllOff + static_cast<std::uint32_t>(slot - 1) * 4u;
        wr16(ram, dll_new + 0u, 0u);
        wr16(ram, dll_new + 2u, static_cast<std::uint16_t>(old_head > 0 && old_head <= kLastNormSlot ? old_head : 0));
        if (old_head > 0 && old_head <= kLastNormSlot) {
            wr16(ram, inv + kInvDllOff + static_cast<std::uint32_t>(old_head - 1) * 4u + 0u, static_cast<std::uint16_t>(slot));
        }
        ram[hdr + 8u] = static_cast<std::uint8_t>(ram[hdr + 8u] + 1u);
        if (ram[hdr + 11u] & kHdrBattleList) ram[hdr + 10u] = static_cast<std::uint8_t>(ram[hdr + 10u] + 1u);
        ++norm_cnt;
    }

    void close() { wr16(ram, inv + kInvNormCntOff, norm_cnt); }
};

}  // namespace

void set_enabled(bool on) { g_enabled.store(on, std::memory_order_relaxed); }

bool enabled() { return g_enabled.load(std::memory_order_relaxed); }

static bool read_fol_view(const std::uint8_t *ram, std::uint32_t &out_fol) {
    std::uint32_t base = 0;
    if (!enabled() || !valid_fol_base(ram, base)) return false;
    out_fol = rd32(ram, base + kFolOff) ^ kFolXor;
    return true;
}

bool read_fol(const std::uint8_t *ram, std::uint32_t &out_fol) { return read_fol_view(view(ram), out_fol); }

std::string fol_label(const std::uint8_t *ram) {
    ram = view(ram);
    if (!enabled()) return kOff;
    std::uint32_t fol = 0;
    if (!read_fol_view(ram, fol)) return "Load a save first";
    return fmt_commas(fol) + " FOL";
}

std::string add_fol(std::uint8_t *ram, std::uint32_t delta) {
    ram = view(ram);
    if (!enabled()) return kOff;
    std::uint32_t cur = 0;
    if (!read_fol_view(ram, cur)) return "Load a save first (party data not active).";
    const std::uint64_t next = static_cast<std::uint64_t>(cur) + delta;
    std::uint32_t written = 0;
    if (!set_fol_internal(ram, next > kFolMax ? kFolMax : static_cast<std::uint32_t>(next), written)) {
        return "Could not update FOL.";
    }
    return "FOL set to " + fmt_commas(written) + ".";
}

std::string max_fol(std::uint8_t *ram) {
    ram = view(ram);
    if (!enabled()) return kOff;
    std::uint32_t written = 0;
    if (!set_fol_internal(ram, kFolMax, written)) return "Load a save first (party data not active).";
    return "FOL maxed to " + fmt_commas(written) + ".";
}

std::string refill_party_hp_mp(std::uint8_t *ram) {
    ram = view(ram);
    if (!enabled()) return kOff;
    const int n = refill_hp_mp_count(ram);
    if (n <= 0) return "Load a save first (no active party members).";
    return "Refilled HP and MP for " + members(n) + ".";
}

std::string max_party_hp_mp(std::uint8_t *ram) {
    ram = view(ram);
    if (!enabled()) return kOff;
    const int n = for_each_record(ram, [ram](std::uint32_t c) {
        const bool hp = raise_triple(ram, c, kOffHp, kOffChkHp, kHpCap);
        const bool mp = raise_triple(ram, c, kOffMp, kOffChkMp, kMpCap);
        return hp || mp;
    });
    if (n <= 0) return "Load a save first (no active party members).";
    return "HP 99,999 and MP 9,999 for " + members(n) + ".";
}

std::string add_party_exp(std::uint8_t *ram, std::uint32_t delta) {
    ram = view(ram);
    if (!enabled()) return kOff;
    const int n = for_each_record(ram, [ram, delta](std::uint32_t c) {
        if (!exp_ok(ram, c)) return false;
        const std::uint64_t next = static_cast<std::uint64_t>(rd32(ram, c + kOffExp) ^ kStatXor) + delta;
        write_exp(ram, c, next > kExpMax ? kExpMax : static_cast<std::uint32_t>(next));
        return true;
    });
    if (n <= 0) return "Load a save first (no active party members).";
    return "Added +" + fmt_commas(delta) + " EXP to " + members(n) + ".";
}

std::string max_party_level(std::uint8_t *ram) {
    ram = view(ram);
    if (!enabled()) return kOff;
    const int n = for_each_record(ram, [ram](std::uint32_t c) {
        if (!exp_ok(ram, c)) return false;
        write_exp(ram, c, kExpMax);
        return true;
    });
    if (n <= 0) return "Load a save first (no active party members).";
    return "EXP maxed for " + members(n) + ": level 255 after the next battle.";
}

std::string max_party_sp(std::uint8_t *ram) {
    ram = view(ram);
    if (!enabled()) return kOff;
    const int n = set_skill_points(ram, kSpMax, -1);
    if (n <= 0) return "Load a save first (no active party members).";
    return "Maxed SP (9,999) for " + members(n) + ".";
}

std::string max_party_cp(std::uint8_t *ram) {
    ram = view(ram);
    if (!enabled()) return kOff;
    const int n = set_skill_points(ram, -1, kCpMax);
    if (n <= 0) return "Load a save first (no active party members).";
    return "Maxed CP (15) for " + members(n) + ".";
}

std::string boost_owned_items(std::uint8_t *ram) {
    ram = view(ram);
    if (!enabled()) return kOff;
    Inventory v;
    if (!v.open(ram)) return "Load a save first (inventory not active).";
    int boosted_types = 0;
    int added_items = 0;
    for (int id = 0; id < kMaxItemDefs && !v.full(); ++id) {
        const std::uint32_t hdr = v.hdr_addr(id);
        const std::int16_t head = static_cast<std::int16_t>(rd16(ram, hdr + 0u));
        if (ram[hdr + 8u] == 0 || ram[hdr + 9u] != 0 || head < kFirstNormSlot || head > kLastNormSlot) continue;
        // Only consumables, attack items, synthesis materials and berries (not weapons 0x00, armor 0x10, accessories 0x20).
        const std::uint8_t cat = ram[v.def_addr(id) + kDefCatOff];
        if (cat != 0x30u && cat != 0x40u && cat != 0x50u && cat != 0x60u) continue;
        std::uint8_t tmpl[16];
        std::memcpy(tmpl, ram + v.slot_addr(head), 16u);
        if ((tmpl[13] & kSlotUsed) == 0 || inv_slot_checksum(tmpl) != rd16(tmpl, 14u)) continue;
        int added_here = 0;
        while (ram[hdr + 8u] < kMaxItemStack && !v.full()) {
            const int slot = v.take_free();
            if (slot == 0) break;
            v.link(id, slot, tmpl);
            ++added_here;
        }
        added_items += added_here;
        if (added_here > 0) ++boosted_types;
    }
    v.close();
    if (added_items == 0) return "All owned consumables and materials are already at max 20.";
    return "Boosted " + std::to_string(boosted_types) + " item types (+" + std::to_string(added_items) + " items) to max 20.";
}

namespace {
constexpr std::uint32_t kTrophyListOff = 0x1B0u;  // from *(0x001CA220)
constexpr std::uint32_t kTrophyCount = 300u;
constexpr std::uint32_t kTrophyBytes = 38u;
// A save that was never linked to a Battle Trophy file (id 0) is linked to this id, the one games/so3/plan/tools/btl/so3_btlcol.py
// gives the file it makes on a card that has none. Linked = the id plus two flags the game sets when it loads or makes the file
// (0x40ec18, 0x40fb18 op 8): game + 0x25 bit 0x40 and game + 0x18D = 1, game = *(0x001CA218) (this file's view: base + 0x2D / + 0x195).
constexpr std::uint32_t kTrophyLinkId = 0x534F3343u;
constexpr std::uint32_t kLinkFlagOff = 0x2Du, kLinkFlag2Off = 0x195u;

// The game's check value for its trophy list (SLUS_204.88 0x457678): checked before every Battle Trophy save
std::uint32_t trophy_check(const std::uint8_t *bits, std::uint32_t seed, std::uint32_t card_id) {
    std::uint32_t s0 = seed, sum = 0;
    for (std::uint32_t i = 0; i < kTrophyCount; ++i) {
        const std::uint32_t bit = (bits[i >> 3] >> (i & 7)) & 1u;
        const std::uint32_t s3 = bit ^ (s0 & 1u);
        s0 = s0 * 0x0019660Du + 0x3C6EF35Fu;
        sum += s3 * s0;
        s0 = s0 * s0 + 0xD45666F2u;
    }
    return sum + (card_id ^ s0);
}
}  // namespace

std::string unlock_all_trophies(std::uint8_t *ram) {
    ram = view(ram);
    if (!enabled()) return kOff;
    std::uint32_t base = 0;
    if (!valid_fol_base(ram, base)) return "Load a save first (game data not active).";
    const std::uint32_t list = base + kTrophyListOff;
    if (!in_ram(list, 0x20u) || rd32(ram, list) != kTrophyCount || rd32(ram, list + 4u) != kTrophyBytes)
        return "Battle Trophy list not found.";
    const std::uint32_t bits = rd32(ram, list + 8u) + 8u;
    if (!in_ram(bits, kTrophyBytes)) return "Battle Trophy list not found.";
    std::uint32_t card_id = rd32(ram, list + 0x14u);
    const std::uint32_t seed = rd32(ram, list + 0x18u);
    if (trophy_check(ram + bits, seed, card_id) != rd32(ram, list + 0x1Cu)) return "Battle Trophy list does not check out; left alone.";
    // linked = the game's own flag (a new game gives the list a random id but leaves it unlinked until a file is loaded or made)
    const bool linked_before = (ram[base + kLinkFlagOff] & 0x40u) != 0 && ram[base + kLinkFlag2Off] != 0 && card_id != 0;
    if (!linked_before) {
        card_id = kTrophyLinkId;
        wr32(ram, list + 0x14u, card_id);
        ram[base + kLinkFlagOff] = static_cast<std::uint8_t>(ram[base + kLinkFlagOff] | 0x40u);
        ram[base + kLinkFlag2Off] = 1;
    }
    int had = 0;
    for (std::uint32_t i = 0; i < kTrophyCount; ++i) had += (ram[bits + (i >> 3)] >> (i & 7)) & 1;
    for (std::uint32_t i = 0; i < kTrophyCount / 8; ++i) ram[bits + i] = 0xFF;
    ram[bits + kTrophyCount / 8] |= static_cast<std::uint8_t>((1u << (kTrophyCount % 8)) - 1u);
    wr32(ram, list + 0x1Cu, trophy_check(ram + bits, seed, card_id));
    const std::string where = linked_before ? " Saved to your Battle Trophy file at your next save."
                                            : " Linked to Battle Trophy file 534F3343 (so3_btlcol.py puts it on the card); kept at your next save.";
    if (had == static_cast<int>(kTrophyCount) && linked_before) return "All 300 Battle Trophies were already earned.";
    return "Battle Trophies: " + std::to_string(had) + " -> 300." + where;
}

std::string give_all_items(std::uint8_t *ram) {
    ram = view(ram);
    if (!enabled()) return kOff;
    Inventory v;
    if (!v.open(ram)) return "Load a save first (inventory not active).";
    int added = 0;
    bool ran_out = false;
    for (int id = 0; id < kMaxItemDefs; ++id) {
        const std::uint32_t hdr = v.hdr_addr(id);
        if (rd16(ram, hdr + 2u) != static_cast<std::uint16_t>(id)) continue;  // the header names its own item
        if (rd16(ram, hdr + 0u) != 0 || ram[hdr + 8u] != 0 || ram[hdr + 9u] != 0) continue;  // owned already
        const std::uint32_t d = v.def_addr(id);
        if (ram[d + kDefCatOff] == kCatDummy || rd32(ram, d + kDefPriceOff) == 0) continue;  // placeholders, story items
        if (v.full()) {
            ran_out = true;
            break;
        }
        const int slot = v.take_free();
        if (slot == 0) {
            ran_out = true;
            break;
        }
        // A fresh item: id in bits 0..9, then two 10-bit fields straight from its definition (def bits 212..221 and 224..233);
        // no factors, slot byte 13 = in use. Checked against every owned slot in 7 savestates (207 of 208 item types match;
        // the odd one is a synthesized item that carries its own factors).
        const std::uint32_t f1 = (rd32(ram, d + 24u) >> 20) & 0x3FFu;
        const std::uint32_t f2 = rd32(ram, d + 28u) & 0x3FFu;
        std::uint8_t bytes[16] = {};
        const std::uint32_t w = static_cast<std::uint32_t>(id) | (f1 << 10) | (f2 << 20);
        std::memcpy(bytes, &w, 4u);
        bytes[13] = kSlotUsed;
        const std::uint16_t chk = inv_slot_checksum(bytes);
        std::memcpy(bytes + 14, &chk, 2u);
        v.link(id, slot, bytes);
        ++added;
    }
    v.close();
    if (added == 0) return ran_out ? "Inventory is full." : "You already own every item.";
    return "Added " + std::to_string(added) + " new items" + (ran_out ? " (inventory is full now)." : ".");
}

bool infinite_hp_mp() { return g_inf_hp_mp.load(std::memory_order_relaxed); }

void set_infinite_hp_mp(bool on) { g_inf_hp_mp.store(on, std::memory_order_relaxed); }

bool infinite_fury() { return g_inf_fury.load(std::memory_order_relaxed); }

void set_infinite_fury(bool on) {
    g_inf_fury.store(on, std::memory_order_relaxed);
    if (on) g_fury_99.store(false, std::memory_order_relaxed);  // one Fury lock at a time
}

bool fury_99() { return g_fury_99.load(std::memory_order_relaxed); }

void set_fury_99(bool on) {
    g_fury_99.store(on, std::memory_order_relaxed);
    if (on) g_inf_fury.store(false, std::memory_order_relaxed);
}

bool max_bonus_gauge() { return g_max_bonus.load(std::memory_order_relaxed); }

void set_max_bonus_gauge(bool on) { g_max_bonus.store(on, std::memory_order_relaxed); }

bool fol_lock() { return g_fol_lock.load(std::memory_order_relaxed); }

void set_fol_lock(bool on) { g_fol_lock.store(on, std::memory_order_relaxed); }

bool bonus_on_battle() { return g_bonus_on_battle.load(std::memory_order_relaxed); }

void set_bonus_on_battle(bool on) { g_bonus_on_battle.store(on, std::memory_order_relaxed); }

namespace {
// PS2_SO3_CHEAT_TEST=<cheat>@<vblank>[,<cheat>@<vblank>...]: runs a cheat with no key press, for tests (a hidden window run with
// --save-state shows what the game kept). Cheats: trophies, fol, hp, maxhp, exp, level, sp, cp, boost, items.
void test_hook(std::uint8_t *ram) {
    static const std::string spec = [] { const char *e = std::getenv("PS2_SO3_CHEAT_TEST"); return std::string(e ? e : ""); }();
    if (spec.empty()) return;
    static unsigned long long n = 0;
    ++n;
    std::size_t pos = 0;
    while (pos < spec.size()) {
        const std::size_t comma = spec.find(',', pos), end = comma == std::string::npos ? spec.size() : comma;
        const std::string item = spec.substr(pos, end - pos);
        pos = end + 1;
        const std::size_t at = item.find('@');
        if (at == std::string::npos || std::strtoull(item.c_str() + at + 1, nullptr, 10) != n) continue;
        const std::string name = item.substr(0, at);
        std::string note = "unknown cheat";
        if (name.rfind("code", 0) == 0 && name.size() == 5 && name[4] >= '0' && name[4] < '0' + kCodeCheatCount) {
            set_code_cheat(name[4] - '0', true);
            note = "code cheat on";
        } else if (name == "trophies") note = unlock_all_trophies(ram);
        else if (name == "fol") note = max_fol(ram);
        else if (name == "hp") note = refill_party_hp_mp(ram);
        else if (name == "maxhp") note = max_party_hp_mp(ram);
        else if (name == "exp") note = add_party_exp(ram, 100000u);
        else if (name == "level") note = max_party_level(ram);
        else if (name == "sp") note = max_party_sp(ram);
        else if (name == "cp") note = max_party_cp(ram);
        else if (name == "boost") note = boost_owned_items(ram);
        else if (name == "items") note = give_all_items(ram);
        std::fprintf(stderr, "[cheats] test %s at vblank %llu: %s\n", name.c_str(), n, note.c_str());
    }
}
}  // namespace

namespace {
// --- Code cheats: CodeBreaker codes for the US disc (almarsguides.com, decrypted with cb2util's CB v7 crypto under the codes' own
// enable code). Each patches an instruction of a code window the game loads (battle engine, shops, menus); the dispatcher sees the
// changed words and the window is translated again with the patch (ee_live.cpp, cached in ee-live after the first time). Every line
// sits behind the code's own E-condition (a 16-bit word of the same window), so nothing is written while another window is there.
// Real EE addresses (not view()). Turning one off writes back the words it replaced.
struct CodeLine {
    std::uint32_t a, v;
};
struct CodeCheat {
    const char *name;
    CodeLine lines[4];
    int count;
};
const CodeCheat kCodeCheats[kCodeCheatCount] = {
    {"save anywhere", {{0xE001FFFFu, 0x002D1458u}, {0x102D1462u, 0x00001000u}}, 2},
    {"enemies start with 1 HP", {{0xE001082Au, 0x001E64C8u}, {0x201E6410u, 0x00000000u}}, 2},
    {"all items cost 1 Fol", {{0xE0013023u, 0x002FA0F8u}, {0x202FA120u, 0x24030001u}}, 2},
    {"full EXP for every member", {{0xE0011026u, 0x002530C0u}, {0x202530E4u, 0x00000000u}}, 2},
    {"infinite item use in battle", {{0xE001882Du, 0x00274670u}, {0x2027468Cu, 0x00000000u}}, 2},
};
std::atomic<bool> g_code_on[kCodeCheatCount];
struct Saved {
    std::uint32_t addr, size, original, patched;
};
std::vector<Saved> g_code_saved[kCodeCheatCount];

void apply_code(std::uint8_t *ram, int k) {
    const CodeCheat &cc = kCodeCheats[k];
    int skip = 0;
    for (int i = 0; i < cc.count; ++i) {
        const std::uint32_t a = cc.lines[i].a, v = cc.lines[i].v, type = a >> 28, addr = a & 0x01FFFFFFu;
        if (skip > 0) {
            --skip;
            continue;
        }
        if (type == 0xE) {  // E0nnvvvv taaaaaaa: the next nn lines only when the halfword at a is (t 0) / is not (t 1) vvvv
            const std::uint32_t at = v & 0x01FFFFFFu, cond = v >> 28, want = a & 0xFFFFu, n = (a >> 16) & 0xFFu;
            if (!in_ram(at, 2)) return;
            const bool eq = rd16(ram, at) == want;
            if ((cond == 0 && !eq) || (cond == 1 && eq) || cond > 1) skip = static_cast<int>(n);
            continue;
        }
        const std::uint32_t size = type == 1 ? 2u : type == 2 ? 4u : 0u;
        if (!size || !in_ram(addr, size)) continue;
        const std::uint32_t now = size == 2 ? rd16(ram, addr) : rd32(ram, addr), want = size == 2 ? (v & 0xFFFFu) : v;
        if (now == want) continue;
        // remember what was there (once per address and content), to put it back when the cheat goes off
        bool known = false;
        for (Saved &s : g_code_saved[k])
            if (s.addr == addr) known = true, s.original = now;
        if (!known) g_code_saved[k].push_back({addr, size, now, want});
        if (size == 2) wr16(ram, addr, static_cast<std::uint16_t>(want));
        else wr32(ram, addr, want);
        std::fprintf(stderr, "[cheats] code cheat \"%s\": %08X %08X -> %08X\n", cc.name, addr, now, want);
    }
}

void undo_code(std::uint8_t *ram, int k) {
    for (const Saved &s : g_code_saved[k]) {
        if (!in_ram(s.addr, s.size)) continue;
        const std::uint32_t now = s.size == 2 ? rd16(ram, s.addr) : rd32(ram, s.addr);
        if (now != s.patched) continue;  // the game loaded something else there since
        if (s.size == 2) wr16(ram, s.addr, static_cast<std::uint16_t>(s.original));
        else wr32(ram, s.addr, s.original);
    }
    g_code_saved[k].clear();
}
std::atomic<unsigned> g_code_undo{0};  // bit k: cheat k went off, put its words back
}  // namespace

bool code_cheat(int k) { return k >= 0 && k < kCodeCheatCount && g_code_on[k].load(std::memory_order_relaxed); }
void set_code_cheat(int k, bool on) {
    if (k < 0 || k >= kCodeCheatCount) return;
    g_code_on[k].store(on, std::memory_order_relaxed);
    if (!on) g_code_undo.fetch_or(1u << k, std::memory_order_relaxed);
    std::fprintf(stderr, "[cheats] code cheat \"%s\" %s\n", kCodeCheats[k].name, on ? "on" : "off");
}

void tick(std::uint8_t *ram) {
    if (!ram || !enabled()) return;
    if (const unsigned u = g_code_undo.exchange(0, std::memory_order_relaxed))
        for (int k = 0; k < kCodeCheatCount; ++k)
            if ((u >> k & 1u) && !g_code_on[k].load(std::memory_order_relaxed)) undo_code(ram, k);
    for (int k = 0; k < kCodeCheatCount; ++k)
        if (g_code_on[k].load(std::memory_order_relaxed)) apply_code(ram, k);
    test_hook(ram);
    ram = view(ram);
    if (g_inf_hp_mp.load(std::memory_order_relaxed)) refill_hp_mp_count(ram);
    if (g_inf_fury.load(std::memory_order_relaxed)) apply_infinite_fury(ram);
    else if (g_fury_99.load(std::memory_order_relaxed)) apply_infinite_fury(ram, kFury99Bits);
    if (g_max_bonus.load(std::memory_order_relaxed)) apply_max_bonus_gauge(ram);
    if (g_fol_lock.load(std::memory_order_relaxed)) {
        std::uint32_t fol = 0, written = 0;
        if (read_fol_view(ram, fol) && fol != kFolMax) set_fol_internal(ram, kFolMax, written);
    }
    const bool battle = in_battle(ram);
    if (battle && !g_was_in_battle) g_bonus_pending = true;
    if (!battle) g_bonus_pending = false;
    g_was_in_battle = battle;
    if (g_bonus_pending && g_bonus_on_battle.load(std::memory_order_relaxed) && apply_max_bonus_gauge(ram)) g_bonus_pending = false;
}

}  // namespace ps2::so3_cheats
