// Adapted from MacNativeGames games/totk/runtime/input.c and hid_feedback.c @ b75be8cf (MIT, Copyright (c) 2026
// MacNativeGames contributors).
// nn::hid overrides: one connected controller fed by input_poll (gamepad and keyboard,
// runtime/input_win.c; nothing pressed with RFA_INPUT=none). Docked (default) it is a full-key controller as player 1 (id 0, style bit 0); with
// RFA_OPERATION_MODE=handheld it is the handheld controller (id 0x20, style bit 1) and player 1 is not connected,
// which is the controller the game reads in that mode. Mouse and keyboard report no input. The controller has two
// vibration devices (left, right) played on the gamepad's motors (RFA_RUMBLE=0: none) and a six-axis sensor fed by
// the gamepad's gyro and accelerometer (RFA_MOTION=0, live: reads at rest). State layouts follow libnx HID.
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "gfx.h"
#include "host.h"
#include "input.h"
#include "input_map.h"
#include "joycon.h"
#include "ov.h"
#include "platform/platform.h"

typedef struct { int64_t sampling; uint64_t buttons; int32_t lx, ly, rx, ry; uint32_t attributes, pad; } NpadState;
typedef struct { int64_t sampling; int32_t x, y, dx, dy, wx, wy; uint32_t buttons, attributes; } MouseState;
typedef struct { int64_t sampling; uint32_t modifiers, attributes; uint64_t keys[4]; } KeyboardState;
typedef struct { int8_t players; uint8_t pad[3]; uint32_t selected; } ControllerSupportResult;
_Static_assert(sizeof(NpadState) == 40 && sizeof(MouseState) == 40 && sizeof(KeyboardState) == 48, "hid state ABI");
_Static_assert(sizeof(ControllerSupportResult) == 8, "controller support result ABI");

// NpadStyleTag bits and the NpadAttribute bits of a state. A Joy-Con pair reports both halves connected.
enum { STYLE_FULL_KEY = 1, STYLE_HANDHELD = 2, STYLE_JOY_DUAL = 4, STYLE_JOY_LEFT = 8, STYLE_JOY_RIGHT = 0x10,
       ATTR_CONNECTED = 1, ATTR_LEFT_CONNECTED = 4, ATTR_RIGHT_CONNECTED = 0x10 };

static PlatMutex lock = PLAT_MUTEX_INIT;
static uint32_t styles = STYLE_FULL_KEY;
static int enabled, allowed = 1, mouse_ready, keyboard_ready;
// SetNpadJoyAssignmentModeSingle on the pad: 0 while it is a pair, else the style of the one Joy-Con the game asked
// for. Ring Fit Adventure sets its controller to a single right Joy-Con (the one in the Ring-Con) and then asks for
// the assignment again and again; answering "a pair" every time leaves it waiting for the single one. One word each,
// read without the lock like `styles`.
static uint32_t joy_single_style;
// The leg strap's Joy-Con. Ring Fit Adventure plays with two single Joy-Cons, the right one (controller id 0) in the
// Ring-Con and the left one (id 1, the second player's id) in the leg strap, and its Attachment Guide waits for a
// button on each before it goes on. The host has one controller, so the left Joy-Con is the same hardware answered a
// second time: present once the game has made id 0 a single right Joy-Con and listed id 1 among its supported ids.
#define LEFT_PAD_ID 1u
static int allowed_left;   // SetSupportedNpadIdType listed LEFT_PAD_ID (under the lock)
// The left Joy-Con's assignment mode. Making id 0 a single Joy-Con moves the other half of the pair to an id of its
// own, single as well; Ring Fit Adventure then sets that id back to dual, where a lone left Joy-Con reports as a pair
// with only its left half connected. Its setup flow (ConSupWait, main+0xfc380) calls SetNpadJoyAssignmentModeDual on
// id 1 every frame until GetNpadJoyAssignment says dual, and goes on to the Ring-Con calibration only then.
static uint32_t left_dual;

static int left_pad_on(void) {
    return enabled && allowed_left && __atomic_load_n(&joy_single_style, __ATOMIC_RELAXED) == STYLE_JOY_RIGHT;
}
// The style the left Joy-Con reports as: one Joy-Con while its id is single, a pair with the left half alone in dual.
static uint32_t left_style(void) {
    return __atomic_load_n(&left_dual, __ATOMIC_RELAXED) ? STYLE_JOY_DUAL : STYLE_JOY_LEFT;
}
static int64_t sample;

static uint32_t pad_id(void) { return ov_handheld() ? 0x20u : 0u; }

// The style the host's controller reports, from the set the game says it supports (SetSupportedNpadStyleSet). A game
// that never offers full-key would show "connect a controller" forever against a Pro Controller: Ring Fit Adventure
// offers handheld and the three Joy-Con styles (0x1e), because it is played with a Joy-Con in the leg strap and one
// in the Ring-Con. A pair comes first, then a Pro Controller, then handheld. Read without the lock: one word, which
// only SetSupportedNpadStyleSet writes.
static uint32_t pad_style(void) {
    uint32_t s = __atomic_load_n(&styles, __ATOMIC_RELAXED);
    if (ov_handheld()) return s & STYLE_HANDHELD ? STYLE_HANDHELD : STYLE_JOY_DUAL;
    uint32_t single = __atomic_load_n(&joy_single_style, __ATOMIC_RELAXED);
    if (single && s & single) return single;
    if (s & STYLE_JOY_DUAL) return STYLE_JOY_DUAL;
    if (s & STYLE_FULL_KEY) return STYLE_FULL_KEY;
    if (s & STYLE_HANDHELD) return STYLE_HANDHELD;
    return STYLE_FULL_KEY;
}

static const char *style_name(uint32_t style) {
    return style == STYLE_HANDHELD ? "handheld" : style == STYLE_JOY_DUAL ? "Joy-Con pair"
         : style == STYLE_JOY_LEFT ? "left Joy-Con" : style == STYLE_JOY_RIGHT ? "right Joy-Con" : "full-key";
}

static const uint32_t *need_id(Cpu *c, int i, const char *fn) {
    const uint32_t *id = arg_p(c, i);
    if (!id) rt_fatal("nn::hid::%s: null controller id", fn);
    return id;
}

// void InitializeNpad()
static void ov_initialize_npad(Cpu *c) {
    (void)c;
    plat_mutex_lock(&lock);
    enabled = 1;
    plat_mutex_unlock(&lock);
    rt_log("hid: controllers initialized: one connected %s (the game supports styles %#x)", style_name(pad_style()),
           __atomic_load_n(&styles, __ATOMIC_RELAXED));
}

// void SetSupportedNpadIdType(const NpadIdType *ids, size_t count)
static void ov_supported_ids(Cpu *c) {
    const uint32_t *ids = arg_p(c, 0);
    uint64_t n = arg_x(c, 1);
    if (n > 10 || (!ids && n)) rt_fatal("nn::hid::SetSupportedNpadIdType: invalid id list (%llu ids)", (unsigned long long)n);
    int ok = 0, left = 0;
    for (uint64_t i = 0; i < n; i++) ok |= ids[i] == pad_id(), left |= ids[i] == LEFT_PAD_ID;
    plat_mutex_lock(&lock);
    allowed = ok;
    allowed_left = left;
    plat_mutex_unlock(&lock);
}

// void SetSupportedNpadStyleSet(NpadStyleSet styles)
static void ov_supported_styles(Cpu *c) {
    uint32_t set = (uint32_t)arg_x(c, 0);
    plat_mutex_lock(&lock);
    int changed = set != styles;
    styles = set;
    plat_mutex_unlock(&lock);
    // Which styles the game will accept decides what the host's one controller reports as, and with it whether the
    // game sees a Joy-Con rail to look for a Ring-Con on: logged on every change, because a game that asks only for
    // full-key never opens the bus (ov_ringcon.c).
    if (changed) rt_log("hid: the game accepts styles %#x; the controller reports as %s", set, style_name(pad_style()));
}

// NpadStyleSet GetNpadStyleSet(const NpadIdType &id)
static void ov_style_set(Cpu *c) {
    uint32_t id = *need_id(c, 0, "GetNpadStyleSet");
    plat_mutex_lock_shared(&lock);
    uint32_t v = enabled && allowed && id == pad_id() ? styles & pad_style() : 0;
    if (id == LEFT_PAD_ID && left_pad_on()) v = styles & left_style();
    plat_mutex_unlock_shared(&lock);
    // Which controllers the game asks about, once per id: a game that wants a controller the host does not have
    // reports styles 0 for it, and Ring Fit's Ring-Con bring-up needs every controller it tracks to be a pair.
    if (rt_knob("PAD_LOG", "0")) {
        static uint32_t seen[8];
        static unsigned n;
        unsigned i = 0;
        for (; i < n; i++)
            if (seen[i] == id) break;
        if (i == n && n < 8) {
            seen[n++] = id;
            rt_log("hid: the game asks about controller %#x: styles %#x", id, v);
        }
    }
    ret_x(c, v);
}

// The host's sticks, L and left stick click as the player's body (pose_ring, leg_fill): the right stick turns the
// Ring-Con, the left stick pushed forward or L jogs, the left stick click squats. Written on every poll of the
// controller, read by the six-axis answers.
static volatile int32_t body_rx, body_ry, body_ly;
static volatile uint32_t body_jog, body_squat;

// A right Joy-Con on its own has one stick and no D-pad, and Ring Fit Adventure, which plays with one in the Ring-Con,
// moves through its menus with that stick. The host's left stick and D-pad steer it, with the stick direction bits
// (16..23, right stick at 20) to match; the host's right stick tilts the Ring-Con instead (pose_ring).
static void right_joycon_stick(NpadState *s) {
    enum { FULL = 32767, DIR = 16384 };
    uint64_t b = s->buttons;
    __atomic_store_n(&body_rx, s->rx, __ATOMIC_RELAXED);
    __atomic_store_n(&body_ry, s->ry, __ATOMIC_RELAXED);
    __atomic_store_n(&body_ly, s->ly, __ATOMIC_RELAXED);
    __atomic_store_n(&body_jog, (uint32_t)(b >> B_L & 1), __ATOMIC_RELAXED);
    __atomic_store_n(&body_squat, (uint32_t)(b >> B_STICK_L & 1), __ATOMIC_RELAXED);
    int32_t dx = (b >> B_RIGHT & 1) - (b >> B_LEFT & 1), dy = (b >> B_UP & 1) - (b >> B_DOWN & 1);
    int32_t x = s->lx, y = s->ly;
    int64_t r = (int64_t)x * x + (int64_t)y * y;
    if ((dx || dy) && (int64_t)FULL * FULL > r) x = dx * FULL, y = dy * FULL;
    s->rx = x, s->ry = y;
    b &= ~(0xfull << B_SR_LEFT | 1ull << B_LEFT | 1ull << B_UP | 1ull << B_RIGHT | 1ull << B_DOWN);
    if (x < -DIR) b |= 1ull << B_SR_LEFT;
    if (y > DIR) b |= 1ull << B_SR_UP;
    if (x > DIR) b |= 1ull << B_SR_RIGHT;
    if (y < -DIR) b |= 1ull << B_SR_DOWN;
    s->buttons = b;
}

// SetNpadJoyHoldType: 1 horizontal, 0 vertical (the SDK's default). A single Joy-Con held sideways reports its stick
// turned with it, so that up is towards its rail (native_merge).
static volatile int32_t hold_horizontal;

// The stick direction bits of a stick (B_SL_* for the left stick, B_SR_* for the right: first is the LEFT bit).
static uint64_t stick_dirs(int32_t x, int32_t y, int first) {
    enum { DIR = 16384 };
    uint64_t b = 0;
    if (x < -DIR) b |= 1ull << first;
    if (y > DIR) b |= 1ull << (first + 1);
    if (x > DIR) b |= 1ull << (first + 2);
    if (y < -DIR) b |= 1ull << (first + 3);
    return b;
}

// A native Joy-Con (joycon.c) on top of what the host's controls gave: its buttons ORed in and its stick in place of
// the host's when it is pushed further, the left Joy-Con's as the left stick and the right one's as the right stick.
// single: the Joy-Con is a controller of its own, whose stick turns with it in the horizontal hold (the right one's
// rail on top puts its top end to the right, the left one's to the left).
static void native_merge(NpadState *s, int side, int single) {
    uint64_t b;
    int32_t x, y;
    if (!joycon_pad(side, &b, &x, &y)) return;
    if (single && __atomic_load_n(&hold_horizontal, __ATOMIC_RELAXED)) {
        int32_t vx = x, vy = y;
        if (side == JOYCON_RIGHT) x = vy, y = -vx;
        else x = -vy, y = vx;
    }
    int32_t *sx = side == JOYCON_RIGHT ? &s->rx : &s->lx, *sy = side == JOYCON_RIGHT ? &s->ry : &s->ly;
    if ((int64_t)x * x + (int64_t)y * y > (int64_t)*sx * *sx + (int64_t)*sy * *sy) *sx = x, *sy = y;
    s->buttons |= b | stick_dirs(*sx, *sy, side == JOYCON_RIGHT ? B_SR_LEFT : B_SL_LEFT);
}

// int GetNpadStates(<State> *out, int count, const NpadIdType &id): the newest state only. want: the style of the
// overload, 0 for the Joy-Con overloads (never connected).
static void npad_states(Cpu *c, uint32_t want) {
    NpadState *out = arg_p(c, 0);
    int max = (int)arg_x(c, 1);
    uint32_t id = *need_id(c, 2, "GetNpadStates");
    if (max <= 0) { ret_x(c, 0); return; }
    if (!out) rt_fatal("nn::hid::GetNpadStates: null output");
    plat_mutex_lock(&lock);
    NpadState s = {.sampling = ++sample};
    int live = want && enabled && allowed && id == pad_id() && want == pad_style() && (styles & want);
    int left = id == LEFT_PAD_ID && want == left_style() && left_pad_on() && (styles & want);
    plat_mutex_unlock(&lock);
    if (rt_knob("PAD_LOG", "0")) {   // each (overload, controller) the game reads, the first time, and whether it was live
        static uint32_t seen[16];
        static unsigned n;
        uint32_t key = want << 8 | id;
        unsigned i = 0;
        for (; i < n; i++)
            if (seen[i] == key) break;
        if (i == n && n < 16) {
            seen[n++] = key;
            rt_log("hid: GetNpadStates(%s, controller %#x): %s", style_name(want), id, live || left ? "live" : "not connected");
        }
    }
    if (live || left) {
        s.attributes = ATTR_CONNECTED | (left ? ATTR_LEFT_CONNECTED
                                       : want == STYLE_JOY_DUAL ? ATTR_LEFT_CONNECTED | ATTR_RIGHT_CONNECTED
                                       : want == STYLE_JOY_LEFT ? ATTR_LEFT_CONNECTED
                                       : want == STYLE_JOY_RIGHT ? ATTR_RIGHT_CONNECTED : 0);
        if (live) input_mouse_ring(want == STYLE_JOY_RIGHT);
        input_poll(&s.buttons, &s.lx, &s.ly, &s.rx, &s.ry);
        if (live && want == STYLE_JOY_RIGHT) right_joycon_stick(&s);
        // The real Joy-Cons where they are connected: the left one is the leg strap's controller (or the left half of
        // a pair), the right one the Ring-Con's.
        if (left || (live && want == STYLE_JOY_LEFT)) native_merge(&s, JOYCON_LEFT, 1);
        else if (live && want == STYLE_JOY_RIGHT) native_merge(&s, JOYCON_RIGHT, 1);
        else if (live) native_merge(&s, JOYCON_LEFT, 0), native_merge(&s, JOYCON_RIGHT, 0);
        if (live) {
            quicksave_guest(c);   // quick save and load call into the game here, between two of its own calls
            vk_reflex_marker(6, vk_reflex_frame());   // VK_LATENCY_MARKER_INPUT_SAMPLE_NV
        }
    }
    *out = s;
    ret_x(c, 1);
}
static void ov_states_full_key(Cpu *c) { npad_states(c, STYLE_FULL_KEY); }
static void ov_states_handheld(Cpu *c) { npad_states(c, STYLE_HANDHELD); }
static void ov_states_joy_dual(Cpu *c) { npad_states(c, STYLE_JOY_DUAL); }
static void ov_states_joy_left(Cpu *c) { npad_states(c, STYLE_JOY_LEFT); }
static void ov_states_joy_right(Cpu *c) { npad_states(c, STYLE_JOY_RIGHT); }

// void SetNpadJoyHoldType(NpadJoyHoldType type)
static void ov_hold_type(Cpu *c) {
    int64_t t = (int32_t)arg_x(c, 0);
    if (t < 0 || t > 1) rt_fatal("nn::hid::SetNpadJoyHoldType: invalid hold type %lld", (long long)t);
    if (__atomic_exchange_n(&hold_horizontal, (int32_t)t, __ATOMIC_RELAXED) != t || rt_knob("PAD_LOG", "0"))
        rt_log("hid: SetNpadJoyHoldType(%s)", t ? "horizontal" : "vertical");
}

// void DisconnectNpad(const NpadIdType &id): only the controller in use (handheld mode disconnects player 1)
static void ov_disconnect(Cpu *c) {
    uint32_t id = *need_id(c, 0, "DisconnectNpad");
    if (id != pad_id()) return;
    plat_mutex_lock(&lock);
    allowed = 0;
    plat_mutex_unlock(&lock);
}

// Result ShowControllerSupport(ControllerSupportResultInfo *out, const ControllerSupportArg &arg): the one controller
// is already connected, so the applet returns at once with one player on it.
static void ov_controller_support(Cpu *c) {
    ControllerSupportResult *out = arg_p(c, 0);
    if (out) *out = (ControllerSupportResult){.players = 1, .selected = pad_id()};
    ret_x(c, 0);
}

static void ov_initialize_mouse(Cpu *c) {
    (void)c;
    plat_mutex_lock(&lock);
    mouse_ready = 1;
    plat_mutex_unlock(&lock);
}

static void ov_initialize_keyboard(Cpu *c) {
    (void)c;
    plat_mutex_lock(&lock);
    keyboard_ready = 1;
    plat_mutex_unlock(&lock);
}

// int GetMouseStates(MouseState *out, int count): a mouse that is not connected
static void ov_mouse_states(Cpu *c) {
    MouseState *out = arg_p(c, 0);
    int max = (int)arg_x(c, 1);
    if (max <= 0) { ret_x(c, 0); return; }
    if (!out) rt_fatal("nn::hid::GetMouseStates: null output");
    plat_mutex_lock(&lock);
    if (!mouse_ready) rt_fatal("nn::hid::GetMouseStates before InitializeMouse");
    *out = (MouseState){.sampling = ++sample};
    plat_mutex_unlock(&lock);
    ret_x(c, 1);
}

// void GetKeyboardState(KeyboardState *out): a keyboard with no key down
static void ov_keyboard_state(Cpu *c) {
    KeyboardState *out = arg_p(c, 0);
    if (!out) rt_fatal("nn::hid::GetKeyboardState: null output");
    plat_mutex_lock(&lock);
    if (!keyboard_ready) rt_fatal("nn::hid::GetKeyboardState before InitializeKeyboard");
    *out = (KeyboardState){.sampling = ++sample};
    plat_mutex_unlock(&lock);
}

// ---- vibration and six-axis sensor (MacNativeGames hid_feedback.c)
// Handles are the SDK's (nn::hid::utility, sdk+0x4a6e00 and sdk+0x4a6ab0): byte 0 the style index (3 full-key,
// 4 handheld), byte 1 the controller id, byte 2 the device (vibration 0 left / 1 right, six-axis 2). Every call under
// the public functions goes through nn::hid::detail (sdk's PLT), answered here instead of by the hid service, including
// the batches VibrationTarget queues through detail::EnqueueVibrationValue into detail::SendVibrationValues.
// VibrationValue {amplitude low, frequency low, amplitude high, frequency high}: 0..1 and Hz, neutral 0/160/0/320.
typedef struct { float amp_low, freq_low, amp_high, freq_high; } VibrationValue;
typedef struct { uint32_t type, position; } VibrationDeviceInfo;   // type 1 linear resonant actuator; position 1 left, 2 right
_Static_assert(sizeof(VibrationValue) == 16 && sizeof(VibrationDeviceInfo) == 8, "vibration ABI");

// The style index in byte 0 of a vibration or six-axis handle, and the device index in byte 2: full-key and handheld
// carry one sensor (device 2), a pair carries the left (0) and the right (1).
enum { STYLE_INDEX_FULL_KEY = 3, STYLE_INDEX_HANDHELD = 4, STYLE_INDEX_JOY_DUAL = 5, STYLE_INDEX_JOY_LEFT = 6,
       STYLE_INDEX_JOY_RIGHT = 7, SIX_AXIS_DEVICE = 2, RUMBLE_MS = 250 };
#define RUMBLE_STALE_NS 250000000ull     // a side the game has not updated for 250 ms is silent
#define RUMBLE_REFRESH_NS 50000000ull    // an unchanged value is sent again every 50 ms (its 250 ms start over)
#define RUMBLE_MIN_GAP_NS 10000000ull    // a changed value at most every 10 ms (the game streams every few ms)
static const VibrationValue vib_neutral = {0, 160, 0, 320};

static int env_zero(const char *name) {
    const char *e = cfg_get(name);
    return e && !strcmp(e, "0");
}

static void once(volatile int32_t *flag, const char *fmt, uint32_t v) {
    if (!plat_xchg32(flag, 1)) rt_log(fmt, v);
}

// RFA_RUMBLE_STRENGTH (percent, 0..300, default 130; 0 = off) and RFA_RUMBLE_CURVE (exponent on the amplitude, 0.2..1.5,
// default 0.6). HD rumble is strong at low amplitude, an ERM motor hardly turns there, so weak values are lifted by the
// curve (0.1 -> 0.25) and the strength scales the result (saturating at 65535; 0.66 and up reach full drive at 130 %).
// Both are live settings (the menu): read again whenever cfg_version changes.
static float rumble_strength = 1.3f, rumble_curve = 0.6f;
static volatile int32_t rumble_cfg_logged;
static unsigned rumble_cfg_seen = ~0u;
static float cfg_float(const char *name, float lo, float hi) {
    double v = cfg_double(name);
    return (float)(v < lo ? lo : v > hi ? hi : v);
}
static void rumble_cfg(void) {
    unsigned v = cfg_version();
    if (v == rumble_cfg_seen) return;
    rumble_cfg_seen = v;
    rumble_strength = cfg_float("RFA_RUMBLE_STRENGTH", 0, 300) / 100;
    rumble_curve = cfg_float("RFA_RUMBLE_CURVE", 0.2f, 1.5f);
    int trig = input_rumble_triggers_enabled();
    if (!plat_xchg32(&rumble_cfg_logged, 1))
        rt_log("hid: rumble strength %.0f%%, curve %.2f, triggers %s", rumble_strength * 100, rumble_curve, trig ? "on" : "off");
}
static uint16_t motor(float a) { return rumble_motor(a, rumble_curve, rumble_strength); }

static uint32_t pad_style_index(void) {
    switch (pad_style()) {
    case STYLE_HANDHELD: return STYLE_INDEX_HANDHELD;
    case STYLE_JOY_DUAL: return STYLE_INDEX_JOY_DUAL;
    case STYLE_JOY_LEFT: return STYLE_INDEX_JOY_LEFT;
    case STYLE_JOY_RIGHT: return STYLE_INDEX_JOY_RIGHT;
    default: return STYLE_INDEX_FULL_KEY;
    }
}

// The SDK's id check (utility functions): players 1-8, other (0x10) and handheld (0x20); the public functions abort
// on another id.
static uint32_t handle_id(Cpu *c, const char *fn) {
    uint32_t id = *need_id(c, 2, fn);
    if (id >= 8 && id != 0x10 && id != 0x20) rt_fatal("nn::hid::%s: invalid controller id %#x", fn, id);
    return id;
}

// int GetVibrationDeviceHandles(VibrationDeviceHandle *out, int count, const NpadIdType &id, NpadStyleSet style):
// utility::GetVibrationDeviceHandles' table, the first style bit in its order; none with RFA_RUMBLE=0.
static void ov_vibration_handles(Cpu *c) {
    uint32_t *out = arg_p(c, 0), style = (uint32_t)arg_x(c, 3);
    int max = (int)arg_x(c, 1);
    uint32_t id = handle_id(c, "GetVibrationDeviceHandles");
    if (!out || max <= 0 || __builtin_popcount(style) != 1)
        rt_fatal("nn::hid::GetVibrationDeviceHandles: invalid arguments (count %d, styles %#x)", max, style);
    static volatile int32_t asked;
    rumble_cfg();
    // strength 0 keeps the devices (silent), so the menu can turn rumble up again
    if (env_zero("RFA_RUMBLE")) { once(&asked, "hid: no vibration devices (RFA_RUMBLE=%u)", 0); ret_x(c, 0); return; }
    static const struct { uint8_t bit, n; uint32_t base; } t[] = {
        {0, 2, 0x3}, {1, 2, 0x4}, {2, 2, 0x5}, {3, 1, 0x6}, {4, 1, 0x10007}, {5, 1, 0x8}, {10, 1, 0xd}, {8, 2, 0x4},
        {30, 2, 0x21}, {29, 2, 0x20}};
    int n = 0;
    for (size_t i = 0; i < sizeof t / sizeof *t && !n; i++) {
        if (!(style >> t[i].bit & 1)) continue;
        n = t[i].n < max ? t[i].n : max;
        for (int k = 0; k < n; k++) out[k] = (t[i].base | id << 8) + ((uint32_t)k << 16);
    }
    once(&asked, "hid: the game asked for its vibration devices (first handle %#x)", n ? out[0] : 0);
    ret_x(c, (uint64_t)n);
}

// int GetSixAxisSensorHandles(SixAxisSensorHandle *out, int count, const NpadIdType &id, NpadStyleSet style):
// utility::GetSixAxisSensorHandle's order (one sensor per style, two for the Joy-Con pair). Also with RFA_MOTION=0: the
// sensor then reads at rest (six_fill), so the menu can turn motion on while the game runs.
static void ov_six_axis_handles(Cpu *c) {
    uint32_t *out = arg_p(c, 0), style = (uint32_t)arg_x(c, 3);
    int max = (int)arg_x(c, 1);
    uint32_t id = handle_id(c, "GetSixAxisSensorHandles");
    if (!out || max <= 0) rt_fatal("nn::hid::GetSixAxisSensorHandles: invalid arguments (count %d)", max);
    static volatile int32_t asked;
    uint32_t base = 0, n = 1;
    if (style & 1) base = 0x20003;
    else if (style & 2) base = 0x20004;
    else if (style & 4) base = 0x5, n = 2;
    else if (style & 8) base = 0x6;
    else if (style & 0x10) base = 0x10007;
    else if (style & 0x20) base = 0x20003;
    else if (style & 0xe80) n = 0;
    else if (style & 0x100) base = 0x20004;
    else if ((style & 0x60000040) == 0x40) base = 0x20003;
    else n = 0;
    if (n > (uint32_t)max) n = (uint32_t)max;
    for (uint32_t k = 0; k < n; k++) out[k] = (base | id << 8) + (k << 16);
    once(&asked, "hid: the game asked for its six-axis sensors (first handle %#x)", n ? out[0] : 0);
    ret_x(c, n);
}

static const uint32_t *need_handle(const void *p, const char *fn) {
    if (!p) rt_fatal("nn::hid::detail::%s: null handle", fn);
    return p;
}

// The vibration device (0 left, 1 right) a handle names on the connected controller, or -1 (logged once).
static int vibration_side(const uint32_t *h, const char *fn) {
    uint32_t v = *need_handle(h, fn), dev = v >> 16 & 0xff;
    if ((v & 0xff) == pad_style_index() && (v >> 8 & 0xff) == pad_id() && dev < 2) return (int)dev;
    static volatile int32_t warned;
    once(&warned, "hid: vibration call for handle %#x, not a device of the connected controller: ignored", v);
    return -1;
}

static volatile int32_t native_had[2];   // native_fill has had samples from that Joy-Con

// The native Joy-Con (joycon.c) a vibration or six-axis handle names, or -1. The Joy-Con styles number their devices
// 0 for the left Joy-Con and 1 for the right, a pair and a single Joy-Con alike, so the device index is the side.
static int native_side(const uint32_t *h) {
    uint32_t v = *h, style = v & 0xff, dev = v >> 16 & 0xff;
    if (style != STYLE_INDEX_JOY_DUAL && style != STYLE_INDEX_JOY_LEFT && style != STYLE_INDEX_JOY_RIGHT) return -1;
    // A Joy-Con that has sent motion stays the source while it reconnects (native_fill holds its last samples).
    return dev < 2 && (joycon_ready((int)dev) || __atomic_load_n(&native_had[dev], __ATOMIC_RELAXED)) ? (int)dev : -1;
}

static PlatMutex vib_lock = PLAT_MUTEX_INIT;
static VibrationValue vib_last[2] = {{0, 160, 0, 320}, {0, 160, 0, 320}};   // vib_lock
static uint64_t vib_at[2], sent_at;                                          // vib_lock
static uint16_t sent_low, sent_high;                                         // vib_lock
static int vib_allowed = 1;                                                  // vib_lock: PermitVibration

static float clamp01(float v) { return v > 0 ? (v < 1 ? v : 1) : 0; }   // NaN -> 0
// Share of a band at f Hz that goes to the light (high-frequency, right) motor: none at 160 Hz and below (the low band's
// neutral frequency), all at 320 Hz and above (the high band's), log scale between.
static float light_share(float f) { return f > 160 ? (f < 320 ? log2f(f / 160) : 1) : 0; }

// Switch HD rumble -> SDL_RumbleGamepad. Each side's two bands split by frequency between the heavy (low) and the light
// (high) motor (light_share) and add up as energy per motor (root of the summed squares); the stronger side drives each
// motor. A side the game has not updated for 250 ms is silent. Each send lasts 250 ms and is renewed every 50 ms while
// the game streams, so the pad stops by itself when the game stops sending (pause, freeze). Under vib_lock.
static void rumble_update(uint64_t now) {
    float heavy = 0, light = 0;
    rumble_cfg();
    for (int s = 0; s < 2 && vib_allowed; s++) {
        if (!vib_at[s] || now - vib_at[s] > RUMBLE_STALE_NS) continue;
        const VibrationValue *v = &vib_last[s];
        float al = clamp01(v->amp_low), ah = clamp01(v->amp_high), sl = light_share(v->freq_low), sh = light_share(v->freq_high);
        float h = sqrtf(al * (1 - sl) * al * (1 - sl) + ah * (1 - sh) * ah * (1 - sh));
        float l = sqrtf(al * sl * al * sl + ah * sh * ah * sh);
        if (h > heavy) heavy = h;
        if (l > light) light = l;
    }
    uint16_t lo = motor(clamp01(heavy)), hi = motor(clamp01(light));
    int changed = lo != sent_low || hi != sent_high, on = lo || hi;
    if (changed ? on && now - sent_at < RUMBLE_MIN_GAP_NS : !on || now - sent_at < RUMBLE_REFRESH_NS) return;
    input_rumble(lo, hi, on ? RUMBLE_MS : 0);
    sent_low = lo, sent_high = hi, sent_at = now;
}

static void play(int side, const VibrationValue *v) {
    if (!v) rt_fatal("nn::hid::detail::SendVibrationValue: null value");
    if (side < 0) return;
    VibrationValue c = *v;
    if (!isfinite(c.amp_low) || !isfinite(c.amp_high) || !isfinite(c.freq_low) || !isfinite(c.freq_high)) c = vib_neutral;
    static volatile int32_t first, first_on;
    if (!plat_xchg32(&first, 1))
        rt_log("hid: first vibration value from the game: %s %.2f@%.0f Hz %.2f@%.0f Hz", side ? "right" : "left",
               (double)c.amp_low, (double)c.freq_low, (double)c.amp_high, (double)c.freq_high);
    if ((c.amp_low > 0.01f || c.amp_high > 0.01f) && !plat_xchg32(&first_on, 1))
        rt_log("hid: first non-zero vibration from the game: %s %.2f@%.0f Hz %.2f@%.0f Hz", side ? "right" : "left",
               (double)c.amp_low, (double)c.freq_low, (double)c.amp_high, (double)c.freq_high);
    uint64_t now = kern_now_ns();
    plat_mutex_lock(&vib_lock);
    vib_last[side] = c;
    vib_at[side] = now;
    rumble_update(now);
    plat_mutex_unlock(&vib_lock);
}

// A vibration for a native Joy-Con: its own HD rumble plays the game's value as given, scaled by RFA_RUMBLE_STRENGTH
// over its default (130 % plays it unchanged; the curve is for a gamepad's motors and is not applied).
static void native_play(int side, const VibrationValue *v) {
    if (!v) rt_fatal("nn::hid::detail::SendVibrationValue: null value");
    rumble_cfg();
    plat_mutex_lock_shared(&vib_lock);
    float k = vib_allowed ? rumble_strength / 1.3f : 0;
    plat_mutex_unlock_shared(&vib_lock);
    joycon_rumble(side, clamp01(v->amp_low * k), v->freq_low, clamp01(v->amp_high * k), v->freq_high);
}

static void send_one(const uint32_t *h, const VibrationValue *v, const char *fn) {
    int js = native_side(need_handle(h, fn));
    if (js >= 0) native_play(js, v);
    else play(vibration_side(h, fn), v);
}

// Result detail::InitializeVibrationDevice(const VibrationDeviceHandle &)
static void ov_vib_init(Cpu *c) {
    static volatile int32_t logged;
    const uint32_t *h = arg_p(c, 0);
    if (vibration_side(h, "InitializeVibrationDevice") >= 0)
        once(&logged, "hid: the game initialized its vibration devices (handle %#x)", *h);
    ret_x(c, 0);
}

// Result detail::SendVibrationValue(const VibrationDeviceHandle &, const VibrationValue &)
static void ov_vib_send(Cpu *c) {
    send_one(arg_p(c, 0), arg_p(c, 1), "SendVibrationValue");
    ret_x(c, 0);
}

// Result detail::SendVibrationValues(const VibrationDeviceHandle *, const VibrationValue *, int count)
static void ov_vib_send_many(Cpu *c) {
    const uint32_t *h = arg_p(c, 0);
    const VibrationValue *v = arg_p(c, 1);
    int n = (int)arg_x(c, 2);
    if (n < 0 || (n && (!h || !v))) rt_fatal("nn::hid::detail::SendVibrationValues: invalid batch (%d values)", n);
    for (int i = 0; i < n; i++) send_one(&h[i], &v[i], "SendVibrationValues");
    ret_x(c, 0);
}

// Result detail::GetActualVibrationValue(VibrationValue *out, const VibrationDeviceHandle &): the last value sent
static void ov_vib_actual(Cpu *c) {
    VibrationValue *out = arg_p(c, 0);
    if (!out) rt_fatal("nn::hid::detail::GetActualVibrationValue: null output");
    int side = vibration_side(arg_p(c, 1), "GetActualVibrationValue");
    VibrationValue v = vib_neutral;
    plat_mutex_lock_shared(&vib_lock);
    if (side >= 0) v = vib_last[side];
    plat_mutex_unlock_shared(&vib_lock);
    *out = v;
    ret_x(c, 0);
}

// Result detail::GetVibrationDeviceInfo(VibrationDeviceInfo *out, const VibrationDeviceHandle &)
static void ov_vib_info(Cpu *c) {
    VibrationDeviceInfo *out = arg_p(c, 0);
    if (!out) rt_fatal("nn::hid::detail::GetVibrationDeviceInfo: null output");
    const uint32_t *h = need_handle(arg_p(c, 1), "GetVibrationDeviceInfo");
    int side = native_side(h);
    if (side < 0) side = vibration_side(h, "GetVibrationDeviceInfo");
    *out = side >= 0 ? (VibrationDeviceInfo){1, (uint32_t)side + 1} : (VibrationDeviceInfo){0, 0};
    ret_x(c, 0);
}

// Result detail::IsVibrationDeviceMounted(bool *out, const VibrationDeviceHandle &)
static void ov_vib_mounted(Cpu *c) {
    uint8_t *out = arg_p(c, 0);
    if (!out) rt_fatal("nn::hid::detail::IsVibrationDeviceMounted: null output");
    const uint32_t *h = need_handle(arg_p(c, 1), "IsVibrationDeviceMounted");
    *out = native_side(h) >= 0 || vibration_side(h, "IsVibrationDeviceMounted") >= 0;
    ret_x(c, 0);
}

// Result detail::IsVibrationPermitted(bool *out)
static void ov_vib_permitted(Cpu *c) {
    uint8_t *out = arg_p(c, 0);
    if (!out) rt_fatal("nn::hid::detail::IsVibrationPermitted: null output");
    plat_mutex_lock_shared(&vib_lock);
    *out = (uint8_t)vib_allowed;
    plat_mutex_unlock_shared(&vib_lock);
    ret_x(c, 0);
}

// Result detail::PermitVibration(bool): off silences the gamepad at once
static void ov_vib_permit(Cpu *c) {
    int on = (arg_x(c, 0) & 0xff) != 0;
    plat_mutex_lock(&vib_lock);
    vib_allowed = on;
    rumble_update(kern_now_ns());
    plat_mutex_unlock(&vib_lock);
    ret_x(c, 0);
}

static volatile int32_t six_running;   // StartSixAxisSensor .. StopSixAxisSensor

// The device index of a six-axis handle of the connected controller, or -1 for another controller's. The game reads
// a pair's two sensors separately; both are fed from the host's one motion source until each Joy-Con has its own.
static int six_axis_device(const uint32_t *h, const char *fn) {
    uint32_t v = *need_handle(h, fn), dev = v >> 16 & 0xff, style = pad_style();
    int devs = style == STYLE_JOY_DUAL ? dev < 2 : style == STYLE_JOY_LEFT ? dev == 0
             : style == STYLE_JOY_RIGHT ? dev == 1 : dev == SIX_AXIS_DEVICE;
    if ((v & 0xff) == pad_style_index() && (v >> 8 & 0xff) == pad_id() && devs) return (int)dev;
    static volatile int32_t warned;
    once(&warned, "hid: six-axis call for handle %#x, not a sensor of the connected controller: reads at rest", v);
    return -1;
}

static int six_axis_ours(const uint32_t *h, const char *fn) { return six_axis_device(h, fn) >= 0; }

// Result detail::StartSixAxisSensor(const SixAxisSensorHandle &): angle and direction start over
static void ov_six_start(Cpu *c) {
    const uint32_t *h = arg_p(c, 0);
    if (six_axis_ours(h, "StartSixAxisSensor")) {
        static volatile int32_t logged;
        once(&logged, "hid: the game started the six-axis sensor (handle %#x)", *h);
        motion_restart(motion_global());
        input_motion_start();
        plat_xchg32(&six_running, 1);
    }
    ret_x(c, 0);
}

// Result detail::StopSixAxisSensor(const SixAxisSensorHandle &)
static void ov_six_stop(Cpu *c) {
    if (six_axis_ours(arg_p(c, 0), "StopSixAxisSensor")) plat_xchg32(&six_running, 0);
    ret_x(c, 0);
}

// ---- the player's body without motion sensors
// A gamepad without a gyro gives Ring Fit Adventure nothing to see the player move by, and its poses ("Raise both
// arms"), its jogging and its setup's leg strap and calibration steps all read the two Joy-Cons' orientation. Both
// are answered from the controls instead:
// - the Ring-Con's Joy-Con lies across the top of the ring, its long axis (y) from the player's left to right, and
//   turns about that axis with the right stick: centred, the ring is held upright in front
//   of the chest (the game's ring tilt, main+0x104390, reads 0 degrees); pushed up, it is raised overhead (face down,
//   -90); pulled down, it is lowered, face up (90, which is also lying flat: the setup's "Place the Ring-Con on a flat
//   surface" waits for it).
//   Left and right turn it towards that side (input_map.c input_ring_target), which is how the game aims with the ring.
//   Centred, its face points along the reference's x axis, which the game takes as ahead (main+0x104390's history).
//   The stick's position is the ring's position: there is no sensor in between and so no drift. POSE_RATE only spreads a
//   key's jump over a few samples, so the gyro reading matches the turn. IsSixAxisSensorAtRest ignores a thumb's
//   wobble (input_map.c input_ring_rest).
// - the leg strap's Joy-Con stands upright on the thigh (its y axis up, which the strap step, main+0xfca50, checks),
//   and jogs in place while the left stick is pushed forward (JOG_MIN_HZ to JOG_MAX_HZ strides a second with how far)
//   or L is held (JOG_MAX_HZ): each stride lifts the thigh JOG_LIFT degrees forward (the knee up, its y axis towards
//   the face's side) and drops it back upright, with a jolt of JOG_BOUNCE G as this foot lands and half that as the
//   other one does.
//   While the left stick is clicked in, the thigh turns SQUAT_TILT degrees forward: a squat or a raised knee.
// dir holds the controller's axes in the reference frame (z up); acc is gravity as the accelerometer reads it (-up in
// the controller's axes, G) and gyro the turn rate in revolutions a second. The ring's heading is a degree off the
// reference: the game drops samples whose direction is exactly the identity, as from a sensor not yet running
// (main+0xf510d0).
#define POSE_RATE 900.0   // degrees a second the ring turns towards the stick, at most
#define SQUAT_RATE 270.0  // degrees a second the thigh turns
#define RING_HEADING 271.0   // the face ahead, a degree off: the game drops samples whose direction is the identity
#define SQUAT_TILT 80.0
#define JOG_MIN_HZ 1.0   // strides of the strapped leg a second: two steps each
#define JOG_MAX_HZ 1.6
#define JOG_LIFT 60.0
#define JOG_BOUNCE 1.5   // G as the strapped foot lands
#define POSE_DT_NS 5000000ll

// A pose from lying face up: turned by roll_deg about the controller's z axis, then by a_deg about its x axis (axis 0)
// or y axis (axis 1), then by the heading about the reference's z; rate_deg, roll_rate and heading_rate the turns in
// degrees a second, bounce a vertical acceleration on top of gravity (G).
static void pose_fill(MotionState *m, int axis, double a_deg, double rate_deg, double roll_deg, double roll_rate,
                      double bounce, double heading_deg, double heading_rate) {
    double a = a_deg * M_PI / 180, h = heading_deg * M_PI / 180, ca = cos(a), sa = sin(a), ch = cos(h), sh = sin(h);
    double g = roll_deg * M_PI / 180, cg = cos(g), sg = sin(g);
    const double rolled[3][3] = {{cg, sg, 0}, {-sg, cg, 0}, {0, 0, 1}};   // the axes after the roll about z
    double rows[3][3];
    for (int k = 0; k < 3; k++) {   // the turn about the rolled x or y axis, as combinations of the rolled axes
        if (axis) {
            rows[0][k] = ca * rolled[0][k] - sa * rolled[2][k];
            rows[1][k] = rolled[1][k];
            rows[2][k] = sa * rolled[0][k] + ca * rolled[2][k];
        } else {
            rows[0][k] = rolled[0][k];
            rows[1][k] = ca * rolled[1][k] + sa * rolled[2][k];
            rows[2][k] = -sa * rolled[1][k] + ca * rolled[2][k];
        }
    }
    for (int r = 0; r < 3; r++) {
        m->dir[r * 3 + 0] = (float)(rows[r][0] * ch - rows[r][1] * sh);
        m->dir[r * 3 + 1] = (float)(rows[r][0] * sh + rows[r][1] * ch);
        m->dir[r * 3 + 2] = (float)rows[r][2];
        m->acc[r] = (float)(-rows[r][2] * (1.0 + bounce));
    }
    m->gyro[0] = m->gyro[1] = 0;
    m->gyro[axis] = (float)(rate_deg / 360.0);
    m->gyro[2] = (float)(roll_rate / 360.0);
    for (int r = 0; r < 3; r++) m->gyro[r] += (float)(rows[r][2] * heading_rate / 360.0);   // the reference's z
    m->attributes = 1, m->delta_ns = POSE_DT_NS;
}

// One eased angle: towards target at up to max_rate degrees a second of host time.
typedef struct { double cur, rate; } Eased;
static void ease(Eased *e, double target, double max_rate, double dt) {
    double step = max_rate * dt, d = target - e->cur;
    double moved = fabs(d) <= step ? d : (d > 0 ? step : -step);
    e->cur += moved;
    e->rate = moved / dt;
}

// The ring's turn about the Joy-Con's y axis from face up (90 held in front, its x axis down; 180 face down, which the
// game shows as the ring raised; 0 face up, lowered and also lying flat) and its turn to the side, eased towards the
// right stick as host time passes; rates in degrees a second. The directions are the ones the game shows: up raises
// the ring, right turns it right.
static void ring_turn(Eased *pitch, Eased *turn) {
    static Eased p = {90.0, 0}, r = {0, 0};
    static int64_t last;
    static PlatMutex lk = PLAT_MUTEX_INIT;
    int64_t now = (int64_t)kern_now_ns();
    double tp, tr;
    input_ring_target(__atomic_load_n(&body_rx, __ATOMIC_RELAXED), __atomic_load_n(&body_ry, __ATOMIC_RELAXED), &tp, &tr);
    plat_mutex_lock(&lk);
    double dt = last ? (double)(now - last) / 1e9 : 0;
    if (dt > 0.1) dt = 0.1;
    if (dt > 0.001) {   // reads closer together than a millisecond keep the last rates
        ease(&p, tp, POSE_RATE, dt);
        ease(&r, tr, POSE_RATE, dt);
        last = now;
    } else if (!last)
        last = now;
    *pitch = p, *turn = r;
    plat_mutex_unlock(&lk);
}

static void pose_ring(MotionState *s, int max) {
    Eased p, r;
    ring_turn(&p, &r);
    // RFA_RING_HEADING (degrees) turns what counts as ahead, for a game build that takes another axis as the front.
    const char *hv = cfg_get("RFA_RING_HEADING");
    double heading = hv && *hv ? atof(hv) : RING_HEADING;
    int64_t now = (int64_t)(kern_now_ns() / POSE_DT_NS);
    for (int i = 0; i < max; i++) {
        pose_fill(&s[i], 1, p.cur, p.rate, 0, 0, 0, heading + r.cur, r.rate);
        s[i].sampling = now - i;
    }
}

// The calibration wants this on 300 frames in a row (ov_six_at_rest), so it cannot ask for a perfectly still stick.
static int ring_at_rest(void) {
    static RingRest rest;
    static PlatMutex lk = PLAT_MUTEX_INIT;
    Eased p, r;
    ring_turn(&p, &r);
    plat_mutex_lock(&lk);
    int still = input_ring_rest(&rest, p.cur, r.cur, (double)kern_now_ns() / 1e9);
    plat_mutex_unlock(&lk);
    return still;
}

// The gamepad's own gyro moves the emulated ring instead of the right stick (RFA_RING_GYRO=1). Off by default: a gyro
// drifts and takes the stick out of play, while the stick's position is exact.
static int ring_gyro(const uint32_t *h, const char *fn) {
    return six_axis_ours(h, fn) && six_running && input_motion_enabled() && cfg_bool("RFA_RING_GYRO");
}

// The leg strap's Joy-Con (L) on LEFT_PAD_ID, or 0 for another handle.
static int leg_fill(MotionState *s, int max, const uint32_t *h) {
    uint32_t v = *h, style = v & 0xff, dev = v >> 16 & 0xff;
    int left = (style == STYLE_INDEX_JOY_DUAL && dev == 0) || style == STYLE_INDEX_JOY_LEFT;
    if ((v >> 8 & 0xff) != LEFT_PAD_ID || !left || !left_pad_on()) return 0;
    // The jog's phase advances with host time at the stick's step rate, so a change of pace keeps the stride smooth.
    static double phase;   // radians
    static int64_t jog_last;
    int64_t ns = (int64_t)kern_now_ns(), now = ns / POSE_DT_NS;
    double push = __atomic_load_n(&body_ly, __ATOMIC_RELAXED) / 32767.0, hz = 0;
    if (push > 0.25) hz = JOG_MIN_HZ + (JOG_MAX_HZ - JOG_MIN_HZ) * (push - 0.25) / 0.75;
    if (__atomic_load_n(&body_jog, __ATOMIC_RELAXED)) hz = JOG_MAX_HZ;
    double jdt = jog_last ? (double)(ns - jog_last) / 1e9 : 0;
    if (jdt > 0.1) jdt = 0.1;
    jog_last = ns;
    double w = 2 * M_PI * hz;
    static int jogging;
    if ((hz > 0) != jogging) {
        jogging = hz > 0;
        if (rt_knob("PAD_LOG", "0")) rt_log("hid: the leg strap's Joy-Con %s", jogging ? "starts jogging" : "stands");
    }
    if (hz > 0)
        phase += w * jdt;
    else if (sin(phase) != 0)   // standing: the stride settles back to upright
        phase = 0;
    static Eased squat = {90.0, 0};
    static int64_t squat_last;
    double sdt = squat_last ? (double)(ns - squat_last) / 1e9 : 0;
    if (sdt > 0.001) {
        ease(&squat, __atomic_load_n(&body_squat, __ATOMIC_RELAXED) ? 90.0 - SQUAT_TILT : 90.0, SQUAT_RATE,
             sdt > 0.1 ? 0.1 : sdt);
        squat_last = ns;
    } else if (!squat_last)
        squat_last = ns;
    for (int i = 0; i < max; i++) {
        double a = squat.cur, rate = squat.rate, bounce = 0;
        if (hz > 0) {
            double ph = phase - w * (double)(i * POSE_DT_NS) / 1e9;   // the older samples, a step back each
            a += JOG_LIFT / 2 * (1 - cos(ph));   // upright at 0, the knee highest half a stride later
            rate += JOG_LIFT / 2 * w * sin(ph);   // degrees a second
            double land = cos(ph) > 0 ? pow(cos(ph), 8) : 0, other = cos(ph) < 0 ? pow(-cos(ph), 8) : 0;
            bounce = JOG_BOUNCE * land + JOG_BOUNCE / 2 * other;
        }
        pose_fill(&s[i], 0, a, rate, 0, 0, bounce, 1.0, 0);   // a degree off, as the ring (main+0xf510d0)
        s[i].sampling = now - i;
    }
    static volatile int32_t logged;
    once(&logged, "hid: the leg strap's Joy-Con (handle %#x) stands on the player's thigh; the left stick forward or L "
                  "jogs, L3 squats", v);
    return 1;
}

// All max entries, newest first: the game reads all 16 it asks for and ignores the count (main+0x2a268e0). A short
// history repeats its oldest sample. Without RFA_RING_GYRO, or without motion (sensor not started, no
// gamepad, one without a gyro, RFA_MOTION=0): the posture the controls give it (pose_ring).
static int native_fill(int side, MotionState *s, int max);

// RFA_PAD_LOG=1: every 2 s, each six-axis handle the game read since the last line, how often, from which source, and
// the newest sample it got: its sampling number and the controller's y axis in the reference frame (z is up, so the
// last value is how upright the y axis stands, which the leg strap step tests against 0.9).
static void six_trace(const uint32_t *h, const MotionState *s, const char *src) {
    if (!rt_knob("PAD_LOG", "0")) return;
    static PlatMutex lk = PLAT_MUTEX_INIT;
    static struct { uint32_t h, reads; const char *src; MotionState last; } t[8];
    static unsigned n;
    static uint64_t next;
    uint64_t now = kern_now_ns();
    plat_mutex_lock(&lk);
    unsigned i = 0;
    for (; i < n && t[i].h != *h; i++) {}
    if (i == n && n < 8) t[n++].h = *h;
    if (i < n) t[i].reads++, t[i].src = src, t[i].last = s[0];
    if (now >= next) {
        next = now + 2000000000ull;
        for (unsigned k = 0; k < n; k++) {
            const MotionState *m = &t[k].last;
            if (t[k].reads)
                rt_log("hid: six-axis %#x: %u reads (%s), sample %lld, y axis %.2f %.2f %.2f, acc %.2f %.2f %.2f",
                       t[k].h, t[k].reads, t[k].src, (long long)m->sampling, m->dir[3], m->dir[4], m->dir[5], m->acc[0],
                       m->acc[1], m->acc[2]);
            t[k].reads = 0;
        }
    }
    plat_mutex_unlock(&lk);
}

static int six_fill(MotionState *s, int max, const uint32_t *h, const char *fn) {
    if (max <= 0) return 0;
    if (!s) rt_fatal("nn::hid::detail::%s: null output", fn);
    int js = native_side(need_handle(h, fn)), jn = js >= 0 ? native_fill(js, s, max) : 0;
    if (jn) {   // a real Joy-Con: its own sensor
        static volatile int32_t first_native[2];
        once(&first_native[js], "hid: six-axis read from the native Joy-Con (handle %#x)", *h);
        six_trace(h, s, js ? "native right" : "native left");
        return max;
    }
    if (leg_fill(s, max, h)) {
        six_trace(h, s, "emulated leg");
        return max;
    }
    int live = ring_gyro(h, fn);
    int n = live ? motion_read(motion_global(), s, max, kern_now_ns()) : 0;
    if (!n) {
        pose_ring(s, max);   // the right stick turns the ring (pose_ring)
    } else
        for (int i = n; i < max; i++) s[i] = s[n - 1];
    static volatile int32_t first_rest, first_live;
    if (!n && six_running) once(&first_rest, "hid: the ring follows the right stick or the mouse (%u states a read)", (uint32_t)max);
    if (n) once(&first_live, "hid: first six-axis read with live motion (%u samples)", (uint32_t)n);
    six_trace(h, s, n ? "gamepad" : "emulated ring");
    return max;
}

// A native Joy-Con's samples (joycon.c), newest first, max of them. Once it has sent any, a read always gets its
// samples: a gap in its reports repeats the last ones rather than handing the read to the emulated body, whose
// sampling numbers count on another scale. The game keeps only samples newer than the last it saw, so one emulated
// read would hide every real sample after it, and its leg strap step needs 100 frames in a row upright
// (main+0xfca50). The numbers are the fusion's count moved onto the emulation's (host time in 5 ms steps) at the
// first sample, so they continue from any emulated ones the game saw before. 0 before the first sample.
static int native_fill(int side, MotionState *s, int max) {
    enum { KEEP = 32 };
    static PlatMutex lk = PLAT_MUTEX_INIT;
    static MotionState last[2][KEEP];
    static int have[2];
    static int64_t base[2];
    MotionState fresh[KEEP];
    int n = joycon_motion(side, fresh, max < KEEP ? max : KEEP, kern_now_ns());
    plat_mutex_lock(&lk);
    if (n) {
        if (!base[side]) base[side] = (int64_t)(kern_now_ns() / POSE_DT_NS) + 1 - fresh[0].sampling;
        // After a reconnect the numbers go on from the last ones given, never back.
        if (have[side] && fresh[0].sampling + base[side] <= last[side][0].sampling)
            base[side] = last[side][0].sampling + 1 - fresh[0].sampling;
        __atomic_store_n(&native_had[side], 1, __ATOMIC_RELAXED);
        for (int i = 0; i < n; i++) fresh[i].sampling += base[side];
        memcpy(last[side], fresh, (size_t)n * sizeof *fresh);
        have[side] = n;
    }
    n = have[side];
    for (int i = 0; i < max && n; i++) s[i] = last[side][i < n ? i : n - 1];
    plat_mutex_unlock(&lk);
    return n;
}

// bool IsSixAxisSensorAtRest(const SixAxisSensorHandle &): the controller lies still. Ring Fit Adventure's Ring-Con
// calibration ("Place the Ring-Con on a flat surface", main+0x109b30, bit 1 of its state word) waits for the ring's
// Joy-Con to be at rest before it measures the ring's zero. The emulated ring is at rest while the stick
// is held about still (ring_at_rest); a live one is while its last samples turn slower than about 3.6 degrees a
// second and feel close to 1 G.
static void ov_six_at_rest(Cpu *c) {
    const uint32_t *h = need_handle(arg_p(c, 0), "IsSixAxisSensorAtRest");
    MotionState s[8];
    int js = native_side(h);
    int n = js >= 0 ? joycon_motion(js, s, 8, kern_now_ns())
          : ring_gyro(h, "IsSixAxisSensorAtRest")
                ? motion_read(motion_global(), s, 8, kern_now_ns()) : 0;
    int rest = n ? 1 : ring_at_rest();
    for (int i = 0; i < n && rest; i++) {
        float g = s[i].gyro[0] * s[i].gyro[0] + s[i].gyro[1] * s[i].gyro[1] + s[i].gyro[2] * s[i].gyro[2];
        float a = s[i].acc[0] * s[i].acc[0] + s[i].acc[1] * s[i].acc[1] + s[i].acc[2] * s[i].acc[2];
        rest = g < 0.01f * 0.01f && a > 0.81f && a < 1.21f;   // revolutions/s and G, squared
    }
    ret_x(c, (uint64_t)rest);
}

// Result detail::GetSixAxisSensorStates(int *count, SixAxisSensorState *out, int max, const SixAxisSensorHandle &)
static void ov_six_states(Cpu *c) {
    int32_t *count = arg_p(c, 0);
    if (!count) rt_fatal("nn::hid::detail::GetSixAxisSensorStates: null count");
    *count = six_fill(arg_p(c, 1), (int)arg_x(c, 2), arg_p(c, 3), "GetSixAxisSensorStates");
    ret_x(c, 0);
}

// Result detail::GetSixAxisSensorState(SixAxisSensorState *out, const SixAxisSensorHandle &)
static void ov_six_state(Cpu *c) {
    six_fill(arg_p(c, 0), 1, arg_p(c, 1), "GetSixAxisSensorState");
    ret_x(c, 0);
}

// ---- SDK 9.3 public entry points (Ring Fit Adventure). HOST_OVERRIDE patches the calls main makes into sdk; a public
// function that sdk forwards to its detail:: twin by a direct branch never reaches the detail override, so the public
// names are answered here with the same host code. The rest have no TotK counterpart: neutral answers until the
// Joy-Con and Ring-Con support gives them real ones.

// int GetSixAxisSensorStates(SixAxisSensorState *out, int max, const SixAxisSensorHandle &): the count is returned
static void ov_six_states_public(Cpu *c) {
    ret_x(c, (uint64_t)(uint32_t)six_fill(arg_p(c, 0), (int)arg_x(c, 1), arg_p(c, 2), "GetSixAxisSensorStates"));
}

// void GetDebugPadState(DebugPadState *out): {s64 sampling number, u32 attributes, u32 buttons, sticks R and L};
// there is no debug pad, so nothing is connected or pressed
static void ov_debug_pad_state(Cpu *c) {
    void *out = arg_p(c, 0);
    if (!out) rt_fatal("nn::hid::GetDebugPadState: null output");
    memset(out, 0, 0x20);
}

// NpadJoyAssignmentMode GetNpadJoyAssignment(const uint32_t &): Dual (0) for a pair of Joy-Cons as one controller,
// Single (1) once the game has set the pad to one Joy-Con, and for the left Joy-Con's id until the game sets it dual.
static void ov_joy_assignment(Cpu *c) {
    uint32_t id = *(const uint32_t *)arg_p(c, 0);
    plat_mutex_lock_shared(&lock);
    int left = id == LEFT_PAD_ID && left_pad_on() && !__atomic_load_n(&left_dual, __ATOMIC_RELAXED);
    plat_mutex_unlock_shared(&lock);
    ret_x(c, left || (id == pad_id() && __atomic_load_n(&joy_single_style, __ATOMIC_RELAXED)) ? 1 : 0);
}

// void SetNpadJoyAssignmentModeSingle(const uint32_t &id, NpadJoyDeviceType type): the pad becomes one Joy-Con, Left
// (0) or Right (1). Ring Fit Adventure asks for the right one: the Ring-Con sits on its rail.
static void ov_joy_single(Cpu *c) {
    uint32_t id = *(const uint32_t *)arg_p(c, 0);
    uint32_t style = arg_x(c, 1) == 0 ? STYLE_JOY_LEFT : STYLE_JOY_RIGHT;
    if (rt_knob("PAD_LOG", "0")) rt_log("hid: SetNpadJoyAssignmentModeSingle(%#x, %s)", id, arg_x(c, 1) ? "Right" : "Left");
    if (id == LEFT_PAD_ID && style == STYLE_JOY_LEFT) __atomic_store_n(&left_dual, 0, __ATOMIC_RELAXED);
    if (id != pad_id()) return;
    if (__atomic_exchange_n(&joy_single_style, style, __ATOMIC_RELAXED) != style)
        rt_log("hid: the game made the controller a single %s", style_name(style));
}

// void SetNpadJoyAssignmentModeDual(const uint32_t &id): the pad is a pair again
static void ov_joy_dual(Cpu *c) {
    uint32_t id = *(const uint32_t *)arg_p(c, 0);
    if (id == LEFT_PAD_ID && !__atomic_exchange_n(&left_dual, 1, __ATOMIC_RELAXED))
        rt_log("hid: the game set the left Joy-Con's controller (%#x) to dual", id);
    if (id != pad_id()) return;
    if (__atomic_exchange_n(&joy_single_style, 0, __ATOMIC_RELAXED))
        rt_log("hid: the game made the controller a Joy-Con pair again");
}

// void SwapNpadAssignment(const uint32_t &a, const uint32_t &b): there is one controller, nothing to swap
static void ov_joy_swap(Cpu *c) { (void)c; }

// Result GetNpadControllerColor(NpadControllerColor *out, const uint32_t &): {u32 main, u32 sub} as RGBA8; a grey
// controller with black buttons
static void ov_controller_color(Cpu *c) {
    uint32_t *out = arg_p(c, 0);
    if (!out) rt_fatal("nn::hid::GetNpadControllerColor: null output");
    out[0] = 0xff828282u;
    out[1] = 0xff0f0f0fu;
    ret_x(c, 0);
}

static void ov_hid_none(Cpu *c) { (void)c; }
static void ov_hid_zero(Cpu *c) { ret_x(c, 0); }

HOST_OVERRIDE("_ZN2nn3hid18InitializeDebugPadEv", ov_hid_none);
HOST_OVERRIDE("_ZN2nn3hid16GetDebugPadStateEPNS0_13DebugPadStateE", ov_debug_pad_state);
HOST_OVERRIDE("_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", ov_six_start);
HOST_OVERRIDE("_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE",
              ov_six_states_public);
HOST_OVERRIDE("_ZN2nn3hid21IsSixAxisSensorAtRestERKNS0_19SixAxisSensorHandleE", ov_six_at_rest);
HOST_OVERRIDE("_ZN2nn3hid25GetGyroscopeZeroDriftModeERKNS0_19SixAxisSensorHandleE", ov_hid_zero);   // Loose
HOST_OVERRIDE("_ZN2nn3hid25SetGyroscopeZeroDriftModeERKNS0_19SixAxisSensorHandleERKNS0_22GyroscopeZeroDriftModeE",
              ov_hid_none);
HOST_OVERRIDE("_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", ov_vib_init);
HOST_OVERRIDE("_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", ov_vib_send);
HOST_OVERRIDE("_ZN2nn3hid20GetNpadJoyAssignmentERKj", ov_joy_assignment);
HOST_OVERRIDE("_ZN2nn3hid28SetNpadJoyAssignmentModeDualERKj", ov_joy_dual);
HOST_OVERRIDE("_ZN2nn3hid30SetNpadJoyAssignmentModeSingleERKjNS0_17NpadJoyDeviceTypeE", ov_joy_single);
HOST_OVERRIDE("_ZN2nn3hid18SwapNpadAssignmentERKjS2_", ov_joy_swap);
HOST_OVERRIDE("_ZN2nn3hid22GetNpadControllerColorEPNS0_19NpadControllerColorERKj", ov_controller_color);
HOST_OVERRIDE("_ZN2nn3hid30SetNpadCaptureButtonAssignmentENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEENS2_ILi64ENS0_"
              "10NpadButtonEEE", ov_hid_none);
HOST_OVERRIDE("_ZN2nn3hid32ClearNpadCaptureButtonAssignmentEv", ov_hid_none);
HOST_OVERRIDE("_ZN2nn3hid28ShowControllerFirmwareUpdateERKNS0_27ControllerFirmwareUpdateArgE", ov_hid_zero);

HOST_OVERRIDE("_ZN2nn3hid14InitializeNpadEv", ov_initialize_npad);
HOST_OVERRIDE("_ZN2nn3hid22SetSupportedNpadIdTypeEPKjm", ov_supported_ids);
HOST_OVERRIDE("_ZN2nn3hid24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", ov_supported_styles);
HOST_OVERRIDE("_ZN2nn3hid15GetNpadStyleSetERKj", ov_style_set);
HOST_OVERRIDE("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadFullKeyStateEiRKj", ov_states_full_key);
HOST_OVERRIDE("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyDualStateEiRKj", ov_states_joy_dual);
HOST_OVERRIDE("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyLeftStateEiRKj", ov_states_joy_left);
HOST_OVERRIDE("_ZN2nn3hid13GetNpadStatesEPNS0_17NpadJoyRightStateEiRKj", ov_states_joy_right);
HOST_OVERRIDE("_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj", ov_states_handheld);
HOST_OVERRIDE("_ZN2nn3hid18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE", ov_hold_type);
HOST_OVERRIDE("_ZN2nn3hid14DisconnectNpadERKj", ov_disconnect);
HOST_OVERRIDE("_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE",
              ov_controller_support);
HOST_OVERRIDE("_ZN2nn3hid15InitializeMouseEv", ov_initialize_mouse);
HOST_OVERRIDE("_ZN2nn3hid18InitializeKeyboardEv", ov_initialize_keyboard);
HOST_OVERRIDE("_ZN2nn3hid14GetMouseStatesEPNS0_10MouseStateEi", ov_mouse_states);
HOST_OVERRIDE("_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE", ov_keyboard_state);
HOST_OVERRIDE("_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_"
              "12NpadStyleTagEEE", ov_vibration_handles);
HOST_OVERRIDE("_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_"
              "12NpadStyleTagEEE", ov_six_axis_handles);
HOST_OVERRIDE("_ZN2nn3hid6detail25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", ov_vib_init);
HOST_OVERRIDE("_ZN2nn3hid6detail18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", ov_vib_send);
HOST_OVERRIDE("_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi",
              ov_vib_send_many);
HOST_OVERRIDE("_ZN2nn3hid6detail23GetActualVibrationValueEPNS0_14VibrationValueERKNS0_21VibrationDeviceHandleE",
              ov_vib_actual);
HOST_OVERRIDE("_ZN2nn3hid6detail22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE",
              ov_vib_info);
HOST_OVERRIDE("_ZN2nn3hid6detail24IsVibrationDeviceMountedEPbRKNS0_21VibrationDeviceHandleE", ov_vib_mounted);
HOST_OVERRIDE("_ZN2nn3hid6detail20IsVibrationPermittedEPb", ov_vib_permitted);
HOST_OVERRIDE("_ZN2nn3hid6detail15PermitVibrationEb", ov_vib_permit);
HOST_OVERRIDE("_ZN2nn3hid6detail18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", ov_six_start);
HOST_OVERRIDE("_ZN2nn3hid6detail17StopSixAxisSensorERKNS0_19SixAxisSensorHandleE", ov_six_stop);
HOST_OVERRIDE("_ZN2nn3hid6detail22GetSixAxisSensorStatesEPiPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE",
              ov_six_states);
HOST_OVERRIDE("_ZN2nn3hid6detail21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE",
              ov_six_state);
