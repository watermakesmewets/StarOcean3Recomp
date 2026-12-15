#pragma once

// The control port (--control <port>, or PS2_CONTROL_PORT): a local TCP line protocol for a program that plays the game (the SO3 ML
// player, games/so3/ml-play). It presses pad buttons and sticks for a number of frames, asks for F5/F8/F9, reads the frame counter
// and speed, and takes the picture on the screen, all without the window having focus and without --frames-dir (which would move the
// game onto the window thread). Bound to 127.0.0.1 only. Protocol: docs/control-port.md.

#include <cstdint>

namespace ps2::gs { struct DisplayRegs; }

namespace ps2::control {

bool start(int port);                         // false when the port cannot be opened (logged)
bool on();                                    // a client may be connected
void frame_tick();                            // emulation thread, every vblank: applies the held buttons/sticks
void on_present(const gs::DisplayRegs &regs); // drawing thread, every present: serves picture requests
void vblank_end();                            // emulation thread, end of vblank (frame posted): waits while paused

}  // namespace ps2::control
