// A fixed module inside an aligned code window already covers that window for background translation.
#include "ps2/ee_live.hpp"
#include "ps2/generated.hpp"
#include "ps2/system.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

int main() {
    constexpr std::uint32_t window = 0x01000000, window_size = 0x14000;
    constexpr std::uint32_t base = window + 0x380, size = 0x13080, entry = 0x40;
    constexpr std::uint32_t magic = 0x336F574D, code = 0x03E00008;
    std::vector<std::uint16_t> entries(size / 4);
    entries[entry / 4] = 1;
    const ps2::UnitInfo unit{0, size, nullptr, entries.data()};
    const std::uint32_t checks[] = {0, magic, entry, code};
    const ps2::ModuleInfo module{"fixed", base, size, checks, 2, &unit, 1};
    const ps2::UnitInfo none{};
    std::memset(ps2::g_ram + window, 0, window_size);
    std::memcpy(ps2::g_ram + base, &magic, 4);
    std::memcpy(ps2::g_ram + base + entry, &code, 4);
    ps2::register_units(&none, 0);
    ps2::register_modules(&module, 1);

    int failed = 0;
    const auto expect = [&](bool condition, const char *what) {
        std::printf("  %s %s\n", condition ? "ok  " : "FAIL", what);
        failed += !condition;
    };
    expect(ps2::has_code(base + entry), "ordinary dispatch serves the fixed module entry");
    expect(ps2::window_covered(base, size), "a module covers its own exact range");
    expect(ps2::window_covered(base + entry, 0x100), "a module covers a range inside it");
    expect(ps2::window_covered(window, window_size), "an aligned window containing the module is covered");
    expect(!ps2::window_covered(window, 0x400), "a partial overlap at the module start is not covered");
    expect(!ps2::window_covered(base + size - 0x80, 0x100), "a partial overlap at the module end is not covered");

    const std::uint32_t changed = code + 1;
    std::memcpy(ps2::g_ram + base + entry, &changed, 4);
    expect(!ps2::window_covered(window, window_size), "a failed module check still rejects coverage");
    std::memcpy(ps2::g_ram + base + entry, &code, 4);
    expect(ps2::window_covered(window, window_size), "coverage recovers when the module image is restored");

    expect(!ps2::window_covered(window, window_size + 0x4000), "a trailing extra 16 KiB unit past the module is not reverse-covered");
    expect(!ps2::window_covered(window - 0x4000, window_size + 0x4000), "a lead of 16 KiB or more before the module is not reverse-covered");
    expect(!ps2::window_covered(window + 0x100, window_size), "an unaligned reverse-containment base is not covered");
    expect(!ps2::window_covered(window, window_size + 0x100), "an unaligned reverse-containment size is not covered");
    expect(!ps2::window_covered(window, 0x400), "a sub-unit reverse-containment size is not covered");

    if (failed) {
        std::printf("dispatch window coverage: %d checks FAILED\n", failed);
        return 1;
    }
    std::printf("dispatch window coverage: PASS\n");
    return 0;
}
