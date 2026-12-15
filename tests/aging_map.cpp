#include "aging_map.hpp"
#include <cstdio>
#include <cstdint>
int main() {
    int bad = 0;
    auto check = [&](bool ok, const char *what) { if (!ok) { std::printf("FAIL %s\n", what); ++bad; } };
    ps2::AgingMap<std::uint64_t, std::uint64_t> m(4);
    for (std::uint64_t k = 0; k < 4; ++k) m.put(k, k * 10);
    check(m.size() == 4 && *m.find(2) == 20, "fill");
    m.put(4, 40);                       // limit: 0..3 become old, 4 starts the new table
    check(m.size() == 5, "aged, nothing dropped");
    check(m.find(1) && *m.find(1) == 10, "old entry found and moved back");
    for (std::uint64_t k = 5; k < 8; ++k) m.put(k, k * 10);   // new table full: 4,1,5,6 -> next put ages again
    m.put(8, 80);
    check(!m.find(0) && !m.find(2) && !m.find(3), "unused for a generation: dropped");
    check(m.find(1) && *m.find(1) == 10 && m.find(4), "used ones kept");
    check(m.size() <= 8, "at most twice the limit");
    ++m[100]; ++m[100];
    check(*m.find(100) == 2, "operator[] counts");
    m.put(1, 11);
    check(*m.find(1) == 11, "overwrite");
    std::printf(bad ? "%d failures\n" : "all AgingMap checks passed\n", bad);
    return bad;
}
