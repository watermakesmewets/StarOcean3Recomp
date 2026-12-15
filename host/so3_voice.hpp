// Star Ocean: Till the End of Time (SLUS_204.88) external voice-pack playback & so3mclib sync hook.
//
// Reads <pack_root>/manifest.tsv (PS2_SO3_VOICE_PACK, or <game_dir>/voice_pack, or games/so3/voice_pack).
// Gracefully no-ops with zero overhead if no manifest.tsv is present (unless PS2_SO3_VOICE_DEBUG=1).
//
// Threading model:
//   - init()       : called once on startup before emulation begins.
//   - poll()       : called once per vblank on the emulation thread (race-free EE RAM access).
//   - set_paused() : called from emulation/window thread around quick-menu hold (lock-free).
//   - reset()      : called on save-state load / frame jump (stops playback & clears page key).
//   - mix()        : called on the SDL audio callback thread (48000 Hz stereo int16, try_to_lock).
//   - stop()       : called on shutdown.
#pragma once

#include <cstddef>
#include <cstdint>

namespace ps2::so3_voice {

void init();
void poll(std::uint8_t *ee_ram, std::uint16_t pad0_buttons, bool paused, std::uint64_t frame);
void mix(std::int16_t *stereo_samples, std::size_t frames);
void set_paused(bool paused);
void reset();
void stop();

}  // namespace ps2::so3_voice
