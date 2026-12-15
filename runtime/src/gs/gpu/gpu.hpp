#pragma once

#include "../gs.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ps2::gs::gpu {

enum class Mode { off, mirror, primary };

struct DisplaySource {
    std::uint32_t fbp, fbw, psm, dbx, dby, width, height;
    bool halved;
    bool field;
    DisplayOverlay overlay;
};

struct SurfaceTarget {
    enum Kind { X11, Wayland, Canvas, Win32, Metal } kind;
    void *display;
    std::uint64_t window;
    void *surface;
    const char *selector;
    std::uint32_t width, height;
};

extern Mode g_current_mode;  // set by init(); read through mode() on every shape, so it is not a call
inline Mode mode() { return g_current_mode; }
bool init(Mode m);
void draw(const State &s, const Vertex *v, int count);
void image_begin(const State &s);
void image_data(const std::uint8_t *data, std::size_t bytes);
void local_copy(const State &s);
void load_clut(std::uint64_t tex0, std::uint64_t texclut);
// The key the .png override system (PS2_TEX_OVERRIDES) looks the texture at this base pointer up by, worked out from the texture's
// own content by gs.cpp (texhd::key_of) before each textured shape. Once called, upload keys no longer replace it.
void set_draw_tex_key(std::uint32_t dbp, std::uint64_t key);
bool has_tex_override(std::uint64_t key);
void add_generated_override(std::uint64_t key, std::uint32_t base_w, std::uint32_t base_h, const std::string &name,
                            std::uint32_t hd_w, std::uint32_t hd_h, std::vector<std::uint32_t> *words);
// A 4x crop of a FIS source PNG (or a full runtime sheet with the source placed in it), registered as a generated override.
// A palette variant of a FIS source (the same indices drawn through another CLUT): for every palette entry the source uses, its
// colour in the source's own palette and in the palette the game draws with now (RGB, 0x00BBGGRR). The 4x image is re-tinted.
struct FisTint {
    std::vector<std::uint32_t> src, dst;
    // the palette entry of every 1x texel of the replaced region (an index into src/dst), ids_w x ids_h: a 4x pixel only picks among
    // the entries of the texels around it (a palette with near-equal colours would otherwise send it to the wrong entry)
    std::vector<std::uint8_t> ids;
    std::uint32_t ids_w = 0, ids_h = 0;
    std::uint64_t ids_hash = 0;
    // src/dst also carry each entry's alpha (0..255) in the top byte: a variant whose palette makes an entry clear (tree leaves
    // drawn from an opaque sheet's indices) gets that transparency too, not the source PNG's
    bool alpha = false;
    // the palette's colours are the source's own and only its transparency is applied: the 4x colours stay as they are
    bool alpha_only = false;
};
// One FIS source found inside a texture that holds parts of several (a patchwork sheet): where it sits (1x texels), its tint, and
// which of its 8 x 8 texel blocks are really there (blocks_w x blocks_h, 1 = paste; empty = all of it).
struct FisPart {
    std::string source_path;
    std::uint32_t x = 0, y = 0;
    FisTint tint;
    std::vector<std::uint8_t> blocks;
    std::uint32_t blocks_w = 0, blocks_h = 0;
};
// A patchwork sheet: the 1x texture enlarged 4x (nearest) with the found blocks of every source's 4x image (re-tinted) pasted at their place.
void add_fis_composite(std::uint64_t key, std::uint32_t base_w, std::uint32_t base_h, const std::vector<std::uint8_t> &base_rgba,
                       const std::vector<FisPart> &parts);
void add_fis_override(std::uint64_t key, std::uint32_t base_w, std::uint32_t base_h, const std::string &source_path,
                      std::uint32_t x, std::uint32_t y, bool crop, const std::vector<std::uint8_t> *base_rgba, const FisTint *tint = nullptr);
void flush();
void texflush();
void wait_idle();
void download(std::uint8_t *memory, std::uint32_t offset = 0, std::uint32_t bytes = kMemorySize);
bool download_async(std::uint8_t *memory, std::uint32_t offset, std::uint32_t bytes, std::uint32_t serial);
bool finish_download(std::uint32_t serial);
// The depth round trip: trip_save copies graphics memory offset..offset+bytes (every sample) into one of
// kTripSlots copies, trip_restore puts it back in place of the upload under way (false, and nothing done, unless that upload has had
// no data yet), trip_read gives the copy's bytes as a download would have. trip_supported: the compute path only, not PS2_GPU_HW.
inline constexpr std::uint32_t kTripSlots = 4;
bool trip_supported();
void trip_save(std::uint32_t slot, std::uint32_t offset, std::uint32_t bytes);
bool trip_restore(std::uint32_t slot, std::uint32_t offset, std::uint32_t bytes);
void trip_read(std::uint32_t slot, std::uint32_t bytes, std::uint8_t *out);
void read_state(std::vector<std::uint32_t> &vram, std::uint32_t &scale, std::vector<std::uint32_t> &clut);
void write_state(const std::vector<std::uint32_t> &vram, std::uint32_t scale, const std::vector<std::uint32_t> &clut);
bool display(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool display_async(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool attach_surface(const SurfaceTarget &target);
void resize_surface(std::uint32_t width, std::uint32_t height);
bool has_surface();
bool present(const DisplaySource &src);
std::uint32_t scale();
void set_scale(std::uint32_t s);
double busy_ms();
void stats();

}
