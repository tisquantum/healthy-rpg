// Native Joy-Cons over Bluetooth (runtime/joycon.c): the left and the right Joy-Con read straight from their HID
// reports, with the Ring-Con on the right one's rail. ov_input.c and ov_ringcon.c take a Joy-Con from here whenever
// one is connected and fall back to the gamepad and the emulated ring otherwise.
#pragma once
#include <stdint.h>

#include "input.h"

enum { JOYCON_LEFT = 0, JOYCON_RIGHT = 1 };

// RFA_JOYCON (default 1): the driver owns the Joy-Cons, and SDL is told to leave them alone. Read once at start.
int joycon_enabled(void);
// boot.c: start the thread that finds the Joy-Cons and reads them. Does nothing with RFA_JOYCON=0.
void joycon_init(void);
// The Joy-Con on that side is connected and set up. Any thread.
int joycon_ready(int side);
// That Joy-Con's buttons as npad bits (B_* of input_map.h, plus its SL and SR at bits 24..27, the left's at 24 and 25,
// the right's at 26 and 27) and its stick, -32767..32767 with up +y, after its calibration. 0 when not ready.
int joycon_pad(int side, uint64_t *buttons, int32_t *x, int32_t *y);
// Its six-axis samples, newest first, in nn::hid's axes (as motion_read). 0 when not ready or no recent sample.
int joycon_motion(int side, MotionState *out, int max, uint64_t now_ns);
// The game's vibration value for that Joy-Con: amplitudes 0..1 and frequencies in Hz, as nn::hid::VibrationValue.
// Played as the Joy-Con's own HD rumble; a value not renewed within 250 ms goes silent.
void joycon_rumble(int side, float amp_low, float freq_low, float amp_high, float freq_high);
// The Ring-Con on the right Joy-Con: JOYCON_RING_NONE without a right Joy-Con (the ring is emulated then),
// JOYCON_RING_ABSENT with a right Joy-Con and nothing on its rail, JOYCON_RING_ON with a ring sending readings.
enum { JOYCON_RING_NONE, JOYCON_RING_ABSENT, JOYCON_RING_ON };
int joycon_ring_state(void);
// One of the game's ring commands (nn::hidbus::SendAndReceive's bytes) carried to the real ring; the ring's reply,
// status word first, goes to out. Its length, or -1 without a ring or an answer. Blocks up to a second.
int joycon_ring_command(const uint8_t *in, int n, uint8_t *out, int cap);
// The ring's latest raw flex reading, in the units its own calibration is in.
int joycon_ring_raw(void);
// The right Joy-Con's IR camera, for the game's heart-rate measurement (ov_irsensor.c). Any thread.
int joycon_ir_available(void);   // a native right Joy-Con is connected and RFA_IR is on
void joycon_ir_run(int on);      // start or stop the camera; the Ring-Con pauses while it runs
// One camera frame: its sequence number (1 up), when it arrived (kern_now_ns) and its brightness, the sum of its 300
// pixels (0..76500), which falls a little with each heartbeat as blood fills the thumb on the lens.
typedef struct { uint64_t seq, t_ns; uint32_t value; } JoyconIrSample;
int joycon_ir_samples(uint64_t after, JoyconIrSample *out, int max);   // frames after seq `after`, oldest first
uint64_t joycon_ir_latest(void);   // the newest frame's sequence number, 0 before the first
// The ring's flex as the emulated ring takes it: -1 a full pull to 1 a full squeeze, 0 at rest. 0 when no ring.
float joycon_ring_force(void);
// ringfit.exe --joycon-status: finds and reads the Joy-Cons and the Ring-Con as the game does and prints one line about
// them ten times a second or more often, for the launcher's picture (launcher/ringview.py). Returns when stdin closes.
int joycon_status_main(void);
