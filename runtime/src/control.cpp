// The control port: see control.hpp and docs/control-port.md.
#include "control.hpp"

#include "gs/gs.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
static constexpr socket_t kBad = INVALID_SOCKET;
static void close_socket(socket_t s) { closesocket(s); }
#elif !defined(__EMSCRIPTEN__)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
static constexpr socket_t kBad = -1;
static void close_socket(socket_t s) { ::close(s); }
#endif

namespace ps2::control {
namespace {

constexpr const char *kButtons[16] = {"select", "l3", "r3", "start", "up", "right", "down", "left",
                                      "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"};

std::atomic<bool> g_on{false};

// Held input, written by the connection thread, applied by the emulation thread at each vblank.
std::mutex g_lock;
std::uint64_t g_until[16] = {};    // a button is down while frames_run() < g_until[bit]
std::uint8_t g_axis[4] = {0x80, 0x80, 0x80, 0x80};  // rx ry lx ly
std::uint64_t g_axis_until[4] = {};
bool g_was_active = false;          // the port held something at the last vblank (so it lets go exactly once)

// Speed: emulated frames and presented pictures per second, measured over the last second.
std::atomic<std::uint64_t> g_presents{0};
std::atomic<double> g_fps{0.0}, g_pps{0.0};

// Picture requests: the drawing thread takes the picture at its next present.
std::mutex g_shot_lock;
std::condition_variable g_shot_cv;
bool g_shot_wanted = false, g_shot_done = false, g_shot_ok = false;
std::vector<std::uint32_t> g_shot;
std::uint32_t g_shot_w = 0, g_shot_h = 0;

// Pause: the emulation thread waits at the end of its vblank (after the frame went to the drawing thread), so a program can think
// while the game stands still. `step N` lets N frames run and pauses again. The last picture before the pause is kept for snap.
std::mutex g_pause_lock;
std::condition_variable g_pause_cv;
bool g_paused = false;          // asked for
bool g_holding = false;         // the emulation thread is waiting now
std::uint64_t g_steps = 0;      // frames to run before waiting again
bool g_cache_wanted = false, g_cache_ok = false;
std::vector<std::uint32_t> g_cache;
std::uint32_t g_cache_w = 0, g_cache_h = 0;

int bit_of(const std::string &name) {
    for (int i = 0; i < 16; ++i)
        if (name == kButtons[i]) return i;
    return -1;
}

std::uint32_t frames_of_ms(double ms) { return static_cast<std::uint32_t>(std::max(1.0, ms * 60.0 / 1000.0 + 0.5)); }

std::uint8_t axis_value(double v) {
    v = std::clamp(v, -1.0, 1.0);
    return static_cast<std::uint8_t>(std::lround(127.5 + v * 127.5));
}

#if !defined(__EMSCRIPTEN__)
bool send_all(socket_t s, const void *data, std::size_t n) {
    const char *p = static_cast<const char *>(data);
    while (n) {
        const int k = ::send(s, p, static_cast<int>(std::min<std::size_t>(n, 1 << 20)), 0);
        if (k <= 0) return false;
        p += k;
        n -= static_cast<std::size_t>(k);
    }
    return true;
}
bool send_line(socket_t s, const std::string &line) { return send_all(s, (line + "\n").data(), line.size() + 1); }

// One command line -> the reply (one line; "snap" sends its pixels after the line itself).
bool serve(socket_t s, const std::string &line) {
    std::istringstream in(line);
    std::string cmd;
    in >> cmd;
    const std::uint64_t now = frames_run();
    if (cmd.empty()) return true;
    if (cmd == "ping") return send_line(s, "ok pong");
    if (cmd == "status") {
        char b[160];
        std::snprintf(b, sizeof b, "ok frame=%llu fps=%.1f pictures=%.1f", static_cast<unsigned long long>(now), g_fps.load(), g_pps.load());
        return send_line(s, b);
    }
    if (cmd == "press" || cmd == "hold" || cmd == "release") {
        // press <a+b+c> [ms=100]   hold <a+b>   release <a+b|all>
        std::string names;
        double ms = 100;
        in >> names;
        if (cmd == "press") in >> ms;
        std::vector<int> bits;
        if (!(cmd == "release" && names == "all")) {
            std::size_t start = 0;
            while (start <= names.size()) {
                const auto plus = names.find('+', start);
                const int bit = bit_of(names.substr(start, plus == std::string::npos ? std::string::npos : plus - start));
                if (bit < 0) return send_line(s, "err unknown button in '" + names + "' (select l3 r3 start up right down left l2 r2 l1 r1 triangle circle cross square)");
                bits.push_back(bit);
                if (plus == std::string::npos) break;
                start = plus + 1;
            }
        } else {
            for (int i = 0; i < 16; ++i) bits.push_back(i);
        }
        std::lock_guard<std::mutex> hold(g_lock);
        for (int bit : bits)
            g_until[bit] = cmd == "press" ? now + 1 + frames_of_ms(ms) : cmd == "hold" ? UINT64_MAX : 0;
        return send_line(s, "ok");
    }
    if (cmd == "stick") {
        // stick <l|r> <x -1..1> <y -1..1> [ms]   (y -1 = up; no ms = until the next stick command)
        std::string which;
        double x = 0, y = 0, ms = -1;
        in >> which >> x >> y;
        if (!(in >> ms)) ms = -1;
        if (which != "l" && which != "r") return send_line(s, "err stick l|r x y [ms]");
        const int ax = which == "l" ? 2 : 0;
        std::lock_guard<std::mutex> hold(g_lock);
        g_axis[ax] = axis_value(x);
        g_axis[ax + 1] = axis_value(y);
        const std::uint64_t until = ms < 0 ? UINT64_MAX : now + 1 + frames_of_ms(ms);
        g_axis_until[ax] = g_axis_until[ax + 1] = (std::abs(x) < 1e-6 && std::abs(y) < 1e-6) ? 0 : until;
        return send_line(s, "ok");
    }
    if (cmd == "key") {
        std::string k;
        in >> k;
        if (k == "save" || k == "f5") quick_request(QuickKey::save);
        else if (k == "load" || k == "f8") quick_request(QuickKey::load);
        else if (k == "report" || k == "f9") quick_request(QuickKey::report);
        else if (k == "disc") quick_request(QuickKey::disc);  // change disc (the F1 menu's "Change disc": --disc <-> --disc2)
        else return send_line(s, "err key save|load|report|disc");
        {
            std::lock_guard<std::mutex> hold(g_pause_lock);
            if (g_paused && g_steps == 0) {  // paused: run a few frames so the request is served, then stand still again
                g_steps = 4;
                g_cache_ok = false;
                g_pause_cv.notify_all();
            }
        }
        return send_line(s, "ok");
    }
    if (cmd == "wait") {
        // wait <frames>: returns once the game has run that many more frames (max 600, 20 s wall clock)
        long n = 1;
        in >> n;
        const std::uint64_t target = now + static_cast<std::uint64_t>(std::clamp(n, 1L, 600L));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (frames_run() < target && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        char b[64];
        std::snprintf(b, sizeof b, "ok frame=%llu", static_cast<unsigned long long>(frames_run()));
        return send_line(s, b);
    }
    if (cmd == "snap") {
        // snap [width=640]: the picture on the screen, box-scaled to that width; reply "ok <w> <h> <bytes>" then raw RGB bytes
        long want_w = 640;
        in >> want_w;
        // one picture request at a time: two clients asking at once would share one present, and the second got an empty picture
        static std::mutex snap_serial;
        std::lock_guard<std::mutex> one_at_a_time(snap_serial);
        std::vector<std::uint32_t> px;
        std::uint32_t w = 0, h = 0;
        bool from_cache = false;
        {
            std::unique_lock<std::mutex> hold(g_pause_lock);
            if (g_holding && g_cache_ok) {  // paused: the picture of the frame it stopped on
                px = g_cache;
                w = g_cache_w;
                h = g_cache_h;
                from_cache = true;
            }
        }
        if (!from_cache) {
            std::unique_lock<std::mutex> hold(g_shot_lock);
            g_shot_done = false;
            g_shot_wanted = true;
            if (!g_shot_cv.wait_for(hold, std::chrono::milliseconds(1500), [] { return g_shot_done; }) || !g_shot_ok) {
                g_shot_wanted = false;
                return send_line(s, "err no picture (game not drawing?)");
            }
            px.swap(g_shot);
            w = g_shot_w;
            h = g_shot_h;
        }
        if (!w || !h || px.size() < static_cast<std::size_t>(w) * h) return send_line(s, "err no picture (game not drawing?)");
        const std::uint32_t ow = static_cast<std::uint32_t>(std::clamp<long>(want_w, 16, static_cast<long>(w)));
        const std::uint32_t oh = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(static_cast<std::uint64_t>(h) * ow / w));
        std::vector<std::uint8_t> out(static_cast<std::size_t>(ow) * oh * 3);
        for (std::uint32_t y = 0; y < oh; ++y) {
            const std::uint32_t y0 = y * h / oh, y1 = std::max(y0 + 1, (y + 1) * h / oh);
            for (std::uint32_t x = 0; x < ow; ++x) {
                const std::uint32_t x0 = x * w / ow, x1 = std::max(x0 + 1, (x + 1) * w / ow);
                std::uint32_t r = 0, g = 0, b = 0, n = 0;
                for (std::uint32_t yy = y0; yy < y1; ++yy)
                    for (std::uint32_t xx = x0; xx < x1; ++xx) {
                        const std::uint32_t p = px[static_cast<std::size_t>(yy) * w + xx];
                        r += p & 0xFF;
                        g += (p >> 8) & 0xFF;
                        b += (p >> 16) & 0xFF;
                        ++n;
                    }
                std::uint8_t *o = &out[(static_cast<std::size_t>(y) * ow + x) * 3];
                o[0] = static_cast<std::uint8_t>(r / n);
                o[1] = static_cast<std::uint8_t>(g / n);
                o[2] = static_cast<std::uint8_t>(b / n);
            }
        }
        char b[96];
        std::snprintf(b, sizeof b, "ok %u %u %zu", ow, oh, out.size());
        return send_line(s, b) && send_all(s, out.data(), out.size());
    }
    if (cmd == "pause" || cmd == "resume" || cmd == "step") {
        long n = 1;
        if (cmd == "step") in >> n;
        std::unique_lock<std::mutex> hold(g_pause_lock);
        if (cmd == "resume") {
            g_paused = false;
            g_steps = 0;
            g_pause_cv.notify_all();
            return send_line(s, "ok");
        }
        g_paused = true;
        g_steps = cmd == "step" ? static_cast<std::uint64_t>(std::clamp(n, 1L, 3600L)) : 0;
        g_cache_ok = false;
        g_pause_cv.notify_all();
        // wait until the emulation thread stands still on the new frame and its picture is kept (or give up after 20 s)
        const bool ok = g_pause_cv.wait_for(hold, std::chrono::seconds(20), [] { return g_holding && g_steps == 0 && g_cache_ok; });
        char b[64];
        std::snprintf(b, sizeof b, "%s frame=%llu", ok ? "ok" : "ok late", static_cast<unsigned long long>(frames_run()));
        return send_line(s, b);
    }
    if (cmd == "peek" || cmd == "dump") {
        // peek <hex addr> <len<=4096>: hex bytes of EE RAM; dump <hex addr> <len>: "ok N" + N raw bytes (a RAM search)
        std::string a;
        long n = 4;
        in >> a >> n;
        const std::uint64_t addr = std::strtoull(a.c_str(), nullptr, 16) & 0x1FFFFFFFull;
        const long cap = cmd == "peek" ? 4096L : static_cast<long>(kRamSize);
        if (n < 1 || n > cap || addr + static_cast<std::uint64_t>(n) > kRamSize) return send_line(s, "err range (EE RAM is 32 MiB)");
        if (cmd == "dump") {
            std::vector<std::uint8_t> copy(g_ram + addr, g_ram + addr + n);
            return send_line(s, "ok " + std::to_string(n)) && send_all(s, copy.data(), copy.size());
        }
        static const char *hex = "0123456789abcdef";
        std::string out = "ok ";
        for (long i = 0; i < n; ++i) {
            const std::uint8_t v = g_ram[addr + static_cast<std::uint64_t>(i)];
            out += hex[v >> 4];
            out += hex[v & 15];
        }
        return send_line(s, out);
    }
    return send_line(s, "err unknown command '" + cmd + "' (ping status press hold release stick key wait snap pause resume step peek dump)");
}

void connection(socket_t s) {
    std::string buf;
    char chunk[4096];
    for (;;) {
        const int k = ::recv(s, chunk, sizeof chunk, 0);
        if (k <= 0) break;
        buf.append(chunk, static_cast<std::size_t>(k));
        std::size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!serve(s, line)) {
                close_socket(s);
                return;
            }
        }
    }
    close_socket(s);
    // a dropped client lets go of everything it held, and the game runs on
    {
        std::lock_guard<std::mutex> hold(g_lock);
        for (auto &u : g_until) u = 0;
        for (auto &u : g_axis_until) u = 0;
    }
    std::lock_guard<std::mutex> hold(g_pause_lock);
    g_paused = false;
    g_steps = 0;
    g_pause_cv.notify_all();
}
#endif

}  // namespace

bool start(int port) {
#if defined(__EMSCRIPTEN__)
    (void)port;
    return false;
#else
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
#endif
    socket_t ls = ::socket(AF_INET, SOCK_STREAM, 0);
    if (ls == kBad) return false;
    int yes = 1;
    ::setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&yes), sizeof yes);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<std::uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // this PC only
    if (::bind(ls, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0 || ::listen(ls, 4) != 0) {
        std::fprintf(stderr, "[control] cannot listen on 127.0.0.1:%d (in use?)\n", port);
        close_socket(ls);
        return false;
    }
    g_on = true;
    std::fprintf(stderr, "[control] listening on 127.0.0.1:%d (docs/control-port.md)\n", port);
    std::thread([ls] {
        for (;;) {
            socket_t c = ::accept(ls, nullptr, nullptr);
            if (c == kBad) continue;
            int one = 1;
            ::setsockopt(c, IPPROTO_TCP, 1 /* TCP_NODELAY */, reinterpret_cast<const char *>(&one), sizeof one);
            std::fprintf(stderr, "[control] client connected\n");
            std::thread(connection, c).detach();
        }
    }).detach();
    return true;
#endif
}

bool on() { return g_on.load(std::memory_order_relaxed); }

void frame_tick() {
    static const bool started = [] {
        int port = g_options.control_port;
        if (!port) {
            const char *e = std::getenv("PS2_CONTROL_PORT");
            port = e ? std::atoi(e) : 0;
        }
        return port > 0 && port < 65536 && start(port);
    }();
    if (!started) return;
    {
        // this frame is the one the game will stand still on: ask the drawing thread to keep its picture before the frame is posted
        std::lock_guard<std::mutex> hold(g_pause_lock);
        if (g_paused && g_steps <= 1) g_cache_wanted = true;
    }
    const std::uint64_t now = frames_run();
    {
        // speed over the last second of wall clock
        static auto t0 = std::chrono::steady_clock::now();
        static std::uint64_t f0 = now, p0 = 0;
        const auto t = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(t - t0).count();
        if (dt >= 1.0) {
            const std::uint64_t p = g_presents.load(std::memory_order_relaxed);
            g_fps = (now - f0) / dt;
            g_pps = (p - p0) / dt;
            t0 = t;
            f0 = now;
            p0 = p;
        }
    }
    std::uint16_t mask = 0;
    std::uint8_t axes[4] = {0x80, 0x80, 0x80, 0x80};
    bool active = false;
    {
        std::lock_guard<std::mutex> hold(g_lock);
        for (int i = 0; i < 16; ++i)
            if (now < g_until[i]) mask |= static_cast<std::uint16_t>(1u << i);
        for (int a = 0; a < 4; ++a)
            if (now < g_axis_until[a]) axes[a] = g_axis[a];
        active = mask != 0 || axes[0] != 0x80 || axes[1] != 0x80 || axes[2] != 0x80 || axes[3] != 0x80;
        if (!active && !g_was_active) return;  // nothing held now or just before: the player's own pad is left alone
        g_was_active = active;
    }
    set_pad_buttons(mask, 0);
    for (int a = 0; a < 4; ++a) set_pad_axis(a, axes[a], 0);
}

void vblank_end() {
    if (!g_on.load(std::memory_order_relaxed)) return;
    std::unique_lock<std::mutex> hold(g_pause_lock);
    if (!g_paused) return;
    if (g_steps > 0 && --g_steps > 0) return;
    // stand still only once the drawing thread has kept a picture: it presents a frame when the next one arrives, so the game
    // runs on a frame or two until then (the kept picture is at most that old)
    if (!g_cache_ok) {
        g_cache_wanted = true;
        return;
    }
    g_holding = true;
    g_pause_cv.notify_all();
    while (g_paused && g_steps == 0) {
        g_pause_cv.wait_for(hold, std::chrono::milliseconds(20));
        if (g_options.keep_alive) {  // the game on the window thread: keep taking window messages
            hold.unlock();
            g_options.keep_alive();
            hold.lock();
        }
    }
    g_holding = false;
}

void on_present(const gs::DisplayRegs &regs) {
    if (!g_on.load(std::memory_order_relaxed)) return;
    g_presents.fetch_add(1, std::memory_order_relaxed);
    bool cache = false;
    {
        std::lock_guard<std::mutex> hold(g_pause_lock);
        cache = g_cache_wanted;
    }
    if (cache) {
        std::vector<std::uint32_t> px;
        std::uint32_t w = 0, h = 0;
        const bool ok = gs::display(regs, px, w, h) && w && h;
        std::lock_guard<std::mutex> hold(g_pause_lock);
        g_cache.swap(px);
        g_cache_w = w;
        g_cache_h = h;
        g_cache_ok = ok;
        g_cache_wanted = false;
        g_pause_cv.notify_all();
    }
    {
        std::lock_guard<std::mutex> hold(g_shot_lock);
        if (!g_shot_wanted) return;
        g_shot_wanted = false;
    }
    std::vector<std::uint32_t> px;
    std::uint32_t w = 0, h = 0;
    const bool ok = gs::display(regs, px, w, h) && w && h;
    {
        std::lock_guard<std::mutex> hold(g_shot_lock);
        g_shot.swap(px);
        g_shot_w = w;
        g_shot_h = h;
        g_shot_ok = ok;
        g_shot_done = true;
    }
    g_shot_cv.notify_all();
}

}  // namespace ps2::control

namespace ps2 {
bool control_paused() {
    std::lock_guard<std::mutex> hold(control::g_pause_lock);
    return control::g_holding;
}
}  // namespace ps2
