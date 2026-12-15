// A changed weak-entry head rejects only that entry, not the whole fixed-address module.
#include "ps2/ee_live.hpp"
#include "ps2/generated.hpp"
#include "ps2/system.hpp"

#include <cstdio>
#include <cstring>

int main() {
    constexpr std::uint32_t base = 0x01000000, size = 0x1000, strong = 0x40, weak = 0x80;
    constexpr std::uint32_t magic = 0x12345678, strong_word = 0x03E00008, weak_word = 0x24020001;
    std::uint16_t entries[size / 4] = {};
    entries[strong / 4] = 1;
    entries[weak / 4] = 2;
    const ps2::UnitInfo unit{0, size, nullptr, entries};
    const std::uint32_t checks[] = {0, magic, strong, strong_word};
    const ps2::ModuleInfo module{"fixed", base, size, checks, 2, &unit, 1};
    const std::uint32_t soft_words[] = {weak, 1, weak, weak_word};
    const ps2::SoftChecks soft[] = {{soft_words, 4}};
    const ps2::UnitInfo none{};
    ps2::register_units(&none, 0);
    std::memset(ps2::g_ram + base, 0, size);
    std::memcpy(ps2::g_ram + base, &magic, 4);
    std::memcpy(ps2::g_ram + base + strong, &strong_word, 4);
    std::memcpy(ps2::g_ram + base + weak, &weak_word, 4);
    ps2::register_modules(&module, 1, soft);
    if (!ps2::has_code(base + strong) || !ps2::has_code(base + weak)) {
        std::printf("dispatch window soft: initial entries were not registered\n");
        return 1;
    }
    const std::uint32_t changed = weak_word + 1;
    std::memcpy(ps2::g_ram + base + weak, &changed, 4);
    if (ps2::has_code(base + weak) || !ps2::has_code(base + strong)) {
        std::printf("dispatch window soft: weak mismatch did not drop only the weak entry\n");
        return 1;
    }
    std::memcpy(ps2::g_ram + base + weak, &weak_word, 4);
    if (!ps2::has_code(base + strong) || !ps2::has_code(base + weak)) {
        std::printf("dispatch window soft: entries did not recover\n");
        return 1;
    }
    std::printf("dispatch window soft: PASS\n");
    return 0;
}
