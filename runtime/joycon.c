// Native Joy-Cons over Bluetooth: the left and the right Joy-Con opened as HID devices through SDL's hidapi and read
// from their own reports, so Ring Fit Adventure gets what it gets on the console. It has the right Joy-Con in the
// Ring-Con and the left one on the leg strap, and reads their orientation and their buttons as two single Joy-Cons.
// The ring itself is reached through the right Joy-Con's rail.
//
// The protocol is Nintendo's and this file is written from its public descriptions: dekuNukem's
// Nintendo_Switch_Reverse_Engineering (reports, subcommands, SPI calibration, HD rumble encoding), SDL's
// src/joystick/hidapi/SDL_hidapi_switch.c (zlib; the IMU's axes and scale, SendSensorUpdate and LoadIMUCalibration) and
// yuzu's src/input_common/helpers/joycon_protocol (GPL, read for behaviour only, as AGENTS.md "Reusing code" says: the
// Ring-Con's bring-up in ringcon.cpp, the MCU configuration in common_protocol.cpp, and the place of the ring's reading
// in the input report in joycon_types.h, InputReportActive). No code is copied from any of them.
//
// One thread (scan_main) looks for Joy-Cons every second and starts a thread per Joy-Con (pad_main) that sets it up
// and reads it. Only that thread talks to its device. The others read what it publishes: buttons and stick as atomics,
// motion through the Joy-Con's own MotionFusion, the ring's flex as an atomic. The game's rumble goes the other way,
// through a small locked buffer the device thread sends from.
//
// RFA_JOYCON=0 leaves the Joy-Cons to SDL as ordinary gamepads. RFA_JOYCON_LOG=1 logs the setup's replies and
// a line of raw values every few seconds.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "cfg.h"
#include "host.h"
#include "input.h"
#include "input_map.h"
#include "joycon.h"
#include "platform/platform.h"

enum { VENDOR_NINTENDO = 0x057e, PRODUCT_LEFT = 0x2006, PRODUCT_RIGHT = 0x2007 };
// Output reports are 49 bytes over Bluetooth; an input report is at most 362 (0x31, with MCU data).
enum { OUT_LEN = 49, IN_LEN = 362 };
enum { OUT_SUBCMD = 0x01, OUT_RUMBLE = 0x10, OUT_MCU = 0x11, IN_REPLY = 0x21, IN_FULL = 0x30, IN_MCU = 0x31 };
enum {
    SUB_DEVICE_INFO = 0x02, SUB_REPORT_MODE = 0x03, SUB_LOW_POWER = 0x08, SUB_SPI_READ = 0x10, SUB_MCU_CONFIG = 0x21,
    SUB_MCU_STATE = 0x22, SUB_PLAYER_LIGHTS = 0x30, SUB_IMU = 0x40, SUB_VIBRATION = 0x48, SUB_EXT_INFO = 0x59,
    SUB_EXT_SEND = 0x58, SUB_EXT_POLLING = 0x5a, SUB_EXT_STOP_POLLING = 0x5b, SUB_EXT_FORMAT = 0x5c,
};
// npad bits of the Joy-Cons' rail buttons (libnx HidNpadButton): LeftSL, LeftSR, RightSL, RightSR
enum { NPAD_LEFT_SL = 24, NPAD_LEFT_SR = 25, NPAD_RIGHT_SL = 26, NPAD_RIGHT_SR = 27 };
#define SAMPLE_NS 5000000ull         // a full report carries three IMU samples 5 ms apart
#define LOST_NS 3000000000ull        // no report for this long: the Joy-Con is gone
#define RING_RETRY_NS 3000000000ull  // how often a right Joy-Con without a ring looks for one again
#define RUMBLE_STALE_NS 250000000ull // a vibration the game has not renewed for 250 ms stops
#define RUMBLE_GAP_NS 30000000ull    // a changed vibration at most every 30 ms, as SDL's Switch driver writes it
#define RUMBLE_REFRESH_NS 50000000ull
#define STICK_DEAD 0.08              // radial dead zone on the calibrated stick, as a share of full deflection
// The ring's first window: its resting reading plus or minus this many raw units counts as a full squeeze or pull
// until the ring has been flexed further, which widens it (yuzu's CalibrationProtocol::GetRingCalibration does the
// same; the ring's own factory calibration is not read).
#define RING_RANGE 800

// HD rumble's neutral value: no amplitude at 160 Hz low and 320 Hz high.
static const uint8_t rumble_neutral[4] = {0x00, 0x01, 0x40, 0x40};

typedef struct {
    int center[2], above[2], below[2];   // raw 12-bit units: the resting value and the reach either way
} StickCal;

typedef struct {
    const char *name;
    int side;
    // The device thread's own.
    SDL_hid_device *dev;
    uint8_t counter;
    StickCal stick;
    double acc_k[3], gyro_k[3], gyro_off[3];   // G per count, rad/s per count, counts
    uint8_t sent[4];                           // the rumble last sent
    uint64_t sent_at;
    uint64_t logged_at;
    int stick_loaded, imu_loaded;              // a calibration from this Joy-Con is in place (kept over reconnects)
    // Answers still on their way to ring commands that gave up waiting (pad_subcmd): taken from the stream and
    // dropped, so a late answer is never handed to the next command. Expires at late_until.
    uint8_t late[256];
    uint64_t late_until;
    // Writes: the device thread's subcommands and the rumble thread's vibration (rumble_main) share the device, and
    // hidapi's writes on one device must not overlap. Reads need no lock.
    PlatMutex write_lock;
    volatile int32_t stop;                     // the device thread is ending: the rumble thread returns
    MotionFusion *motion;                      // its samples, read by any thread
    // The IMU's sample clock (pad_report): the time of the last sample fed, the measured interval between samples,
    // and the count and start of the current measurement.
    uint64_t clock_ns, rate_ns, rate_from;
    unsigned rate_n;
    // Shared.
    volatile int32_t running;                  // the device thread owns dev (the scanner leaves the side alone)
    volatile int32_t ready;                    // set up and reporting
    volatile int32_t busy;                     // paired, but the last attempt to open it failed
    volatile uint64_t buttons;
    volatile int32_t sx, sy;
    PlatMutex rumble_lock;
    uint8_t rumble[4];                         // rumble_lock: the game's last value, encoded
    uint64_t rumble_at;                        // rumble_lock: when it came, 0 never
} JoyCon;

static JoyCon pads[2] = {
    {.name = "left", .side = JOYCON_LEFT, .rumble_lock = PLAT_MUTEX_INIT, .write_lock = PLAT_MUTEX_INIT},
    {.name = "right", .side = JOYCON_RIGHT, .rumble_lock = PLAT_MUTEX_INIT, .write_lock = PLAT_MUTEX_INIT},
};
static int enabled = -1, logging, ring_wanted, ring_invert, ring_probe;

// The ring on the right Joy-Con. ring_state and ring_force (float bits) are read by any thread; the rest belongs to
// the right Joy-Con's thread.
static volatile int32_t ring_state = JOYCON_RING_NONE;
static volatile int32_t ring_force_bits;
static int ring_polling, ring_have_idle;
static int16_t ring_idle, ring_min, ring_max, ring_raw;
static volatile int32_t ring_raw_shared;   // ring_raw for other threads

// One of the game's ring commands on its way to the ring (joycon_ring_command), carried out by the right Joy-Con's
// thread: cmd_state 1 posted, 2 answered (cmd_len the reply's length, -1 none). Under cmd_lock.
static PlatMutex cmd_lock = PLAT_MUTEX_INIT;
static PlatCond cmd_cond;
static int cmd_state, cmd_len, cmd_in_n;
static uint8_t cmd_in[32], cmd_out[64];
static uint64_t ring_next_try;

int joycon_enabled(void) {
    if (enabled < 0) enabled = rt_knob("JOYCON", "1");
    return enabled;
}

static int16_t s16le(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }

// ---- writing and the subcommand exchange

// Under write_lock: one output report with the rumble last sent (j->sent) in it.
static int pad_send_locked(JoyCon *j, uint8_t report, uint8_t sub, const void *data, int n) {
    uint8_t b[OUT_LEN] = {report, j->counter};
    j->counter = (uint8_t)((j->counter + 1) & 0x0f);
    memcpy(b + 2, j->sent, 4);   // the left motor's four bytes, then the right's: each Joy-Con plays its own half
    memcpy(b + 6, j->sent, 4);
    if (report == OUT_SUBCMD || report == OUT_MCU) {   // the subcommand, or the MCU request, and its data
        b[10] = sub;
        if (n > OUT_LEN - 11) n = OUT_LEN - 11;
        if (n > 0) memcpy(b + 11, data, (size_t)n);
    }
    return SDL_hid_write(j->dev, b, sizeof b) >= 0;
}

static int pad_send(JoyCon *j, uint8_t report, uint8_t sub, const void *data, int n) {
    plat_mutex_lock(&j->write_lock);
    int ok = pad_send_locked(j, report, sub, data, n);
    plat_mutex_unlock(&j->write_lock);
    return ok;
}

static void pad_report(JoyCon *j, const uint8_t *r, int n, uint64_t now);
static void pad_samples(JoyCon *j, const uint8_t *r, int ring, uint64_t now);
static void ir_packet(JoyCon *j, const uint8_t *r, int n);

// Send subcommand sub and wait for its reply (report 0x21 naming it at byte 14), while the input reports that arrive
// in between are taken as usual. Returns the reply's acknowledgement byte (bit 7 set: done) with the reply in
// reply[IN_LEN] when given, or -1 without a reply after three tries, or when the device is gone (*lost set).
static int pad_subcmd(JoyCon *j, uint8_t sub, const void *data, int n, uint8_t *reply, int *lost) {
    uint8_t buf[IN_LEN];
    // The ring's commands (0x58) go out once, with a longer wait: each asks the ring something else, so an answer
    // that comes after the wait belongs to that command and must not be taken for the next one (j->late counts them).
    // Everything else is sent up to three times; the MCU's answers in particular (0x59) are often slower than one wait,
    // and a late answer to a repeated question is the same answer.
    int ring = sub == SUB_EXT_SEND, tries = ring ? 1 : 3;
    uint64_t wait = ring ? 800000000ull : 300000000ull;
    if (plat_now_ns() >= j->late_until) j->late[sub] = 0;
    for (int attempt = 0; attempt < tries; attempt++) {
        if (!pad_send(j, OUT_SUBCMD, sub, data, n)) {
            if (lost) *lost = 1;
            return -1;
        }
        uint64_t until = plat_now_ns() + wait;
        while (plat_now_ns() < until) {
            int got = SDL_hid_read_timeout(j->dev, buf, sizeof buf, 50);
            if (got < 0) {
                if (lost) *lost = 1;
                return -1;
            }
            if (got >= 15 && buf[0] == IN_REPLY && buf[14] == sub) {
                pad_report(j, buf, got, kern_now_ns());
                if (ring && j->late[sub]) {   // the answer to an earlier ring command that gave up waiting for it
                    j->late[sub]--;
                    continue;
                }
                if (reply) memcpy(reply, buf, sizeof buf);
                return buf[13];
            }
            if (got > 0) pad_report(j, buf, got, kern_now_ns());
        }
    }
    if (ring) {
        j->late[sub]++;
        j->late_until = plat_now_ns() + 2000000000ull;
    }
    if (logging) rt_log("joycon: %s: no reply to subcommand %#04x", j->name, sub);
    return -1;
}

static int pad_do(JoyCon *j, uint8_t sub, const void *data, int n, int *lost) {
    int ack = pad_subcmd(j, sub, data, n, NULL, lost);
    if (ack >= 0 && !(ack & 0x80) && logging) rt_log("joycon: %s: subcommand %#04x refused (%#04x)", j->name, sub, ack);
    return ack >= 0 && (ack & 0x80);
}

// Read len bytes of the Joy-Con's SPI flash at addr. The reply repeats the address and the length (bytes 15..19)
// before the data.
static int pad_spi(JoyCon *j, uint32_t addr, uint8_t *out, int len, int *lost) {
    const uint8_t q[5] = {(uint8_t)addr, (uint8_t)(addr >> 8), (uint8_t)(addr >> 16), (uint8_t)(addr >> 24), (uint8_t)len};
    uint8_t r[IN_LEN];
    if (pad_subcmd(j, SUB_SPI_READ, q, 5, r, lost) < 0 || memcmp(r + 15, q, 5)) return 0;
    memcpy(out, r + 20, (size_t)len);
    return 1;
}

// ---- calibration

// Two 12-bit values packed in three bytes, as the sticks and their calibration store them.
static void unpack12(const uint8_t *p, int out[2]) {
    out[0] = p[0] | (p[1] & 0x0f) << 8;
    out[1] = p[1] >> 4 | p[2] << 4;
}

// Nine bytes of stick calibration: the left stick stores its reach above the centre, the centre and its reach below;
// the right stick the centre, below and above. Unwritten flash reads 0xfff. 1 when the values make sense.
static int stick_cal_parse(StickCal *c, int side, const uint8_t *p) {
    StickCal t;
    if (side == JOYCON_LEFT) unpack12(p, t.above), unpack12(p + 3, t.center), unpack12(p + 6, t.below);
    else unpack12(p, t.center), unpack12(p + 3, t.below), unpack12(p + 6, t.above);
    for (int k = 0; k < 2; k++)
        if (t.center[k] == 0xfff || t.above[k] < 256 || t.below[k] < 256 || t.above[k] == 0xfff || t.below[k] == 0xfff)
            return 0;
    *c = t;
    return 1;
}

// The user's calibration (written by the Switch's stick calibration, magic b2 a1 in front) wins over the factory's.
static void stick_cal_load(JoyCon *j, int *lost) {
    static const StickCal fallback = {{2048, 2048}, {1300, 1300}, {1300, 1300}};
    uint8_t user[22], factory[18];
    const char *from = j->stick_loaded ? "the earlier connection" : "defaults";
    StickCal keep = j->stick;
    j->stick = j->stick_loaded ? keep : fallback;
    int off = j->side == JOYCON_LEFT ? 0 : 11;   // 0x8010 left magic and data, 0x801b the right's
    if (pad_spi(j, 0x8010, user, sizeof user, lost) && user[off] == 0xb2 && user[off + 1] == 0xa1 &&
        stick_cal_parse(&j->stick, j->side, user + off + 2))
        from = "the user's calibration", j->stick_loaded = 1;
    else if (pad_spi(j, 0x603d, factory, sizeof factory, lost) &&
             stick_cal_parse(&j->stick, j->side, factory + (j->side == JOYCON_LEFT ? 0 : 9)))
        from = "the factory calibration", j->stick_loaded = 1;
    else
        j->stick = j->stick_loaded ? keep : fallback;   // a failed read may have left a half-parsed value
    rt_log("joycon: %s stick from %s: centre %d,%d, reach %d..%d, %d..%d", j->name, from, j->stick.center[0],
           j->stick.center[1], j->stick.below[0], j->stick.above[0], j->stick.below[1], j->stick.above[1]);
}

// The IMU's factory calibration at 0x6020: the accelerometer's origin and sensitivity reference, then the gyro's, three
// signed words each. A count is 4 G over (reference - origin) for the accelerometer and 936 degrees a second over
// (reference - origin) for the gyro, whose origin is also its resting bias. The user's calibration at 0x8026 (magic
// b2 a1 first) replaces the origins. Unwritten flash falls back to the nominal 4096 counts per G and 14.2842 per
// degree a second.
static void imu_cal_load(JoyCon *j, int *lost) {
    uint8_t f[24], u[26];
    int have = pad_spi(j, 0x6020, f, sizeof f, lost);
    int user = pad_spi(j, 0x8026, u, sizeof u, lost) && u[0] == 0xb2 && u[1] == 0xa1;
    if (!have && j->imu_loaded) {   // a Joy-Con still waking up: keep what its earlier connection read
        rt_log("joycon: %s IMU calibration kept from the earlier connection", j->name);
        return;
    }
    j->imu_loaded |= have;
    for (int i = 0; i < 3; i++) {
        int acc_off = have ? s16le(f + 2 * i) : 0, acc_ref = have ? s16le(f + 6 + 2 * i) : 16384;
        int gyro_off = have ? s16le(f + 12 + 2 * i) : 0, gyro_ref = have ? s16le(f + 18 + 2 * i) : 13371;
        if (user) acc_off = s16le(u + 2 + 2 * i), gyro_off = s16le(u + 14 + 2 * i);
        j->acc_k[i] = acc_ref != acc_off && acc_ref != -1 ? 4.0 / (acc_ref - acc_off) : 1.0 / 4096;
        j->gyro_k[i] = (gyro_ref != gyro_off && gyro_ref != -1 ? 936.0 / (gyro_ref - gyro_off) : 1 / 14.2842) * M_PI / 180;
        j->gyro_off[i] = gyro_off == -1 ? 0 : gyro_off;
    }
    rt_log("joycon: %s IMU from %s%s", j->name, have ? "the factory calibration" : "nominal values",
           user ? " with the user's origins" : "");
}

// ---- the input report

static uint64_t pad_buttons(int side, const uint8_t *r) {
    uint8_t right = r[3], shared = r[4], left = r[5];
    uint64_t b = 0;
    if (side == JOYCON_RIGHT) {
        static const uint8_t bits[8] = {B_Y, B_X, B_B, B_A, NPAD_RIGHT_SR, NPAD_RIGHT_SL, B_R, B_ZR};
        for (int i = 0; i < 8; i++)
            if (right >> i & 1) b |= 1ull << bits[i];
        if (shared & 0x02) b |= 1ull << B_PLUS;
        if (shared & 0x04) b |= 1ull << B_STICK_R;
    } else {
        static const uint8_t bits[8] = {B_DOWN, B_UP, B_RIGHT, B_LEFT, NPAD_LEFT_SR, NPAD_LEFT_SL, B_L, B_ZL};
        for (int i = 0; i < 8; i++)
            if (left >> i & 1) b |= 1ull << bits[i];
        if (shared & 0x01) b |= 1ull << B_MINUS;
        if (shared & 0x08) b |= 1ull << B_STICK_L;
    }
    return b;
}

static void pad_stick(const StickCal *c, const uint8_t *p, int32_t *x, int32_t *y) {
    int raw[2];
    double v[2];
    unpack12(p, raw);
    for (int k = 0; k < 2; k++) {
        int d = raw[k] - c->center[k];
        v[k] = (double)d / (d > 0 ? c->above[k] : c->below[k]);
        v[k] = v[k] > 1 ? 1 : v[k] < -1 ? -1 : v[k];
    }
    double m = hypot(v[0], v[1]);
    if (m <= STICK_DEAD) {
        *x = *y = 0;
        return;
    }
    double s = (m < 1 ? (m - STICK_DEAD) / (1 - STICK_DEAD) : 1) / m;
    *x = (int32_t)lround(v[0] * s * 32767);
    *y = (int32_t)lround(v[1] * s * 32767);
}

// One IMU sample (accelerometer x y z, gyro x y z, raw words) in nn::hid's axes: x to the right, y along the Joy-Con
// towards its top end, z out of its face, acceleration as gravity reads (face up: z = -1 G). These are the axes SDL
// gives a Joy-Con of a pair (SendSensorUpdate, the right one's mounting flipped back) carried through input.c's
// input_motion_axes, written out per side.
static void pad_imu(const JoyCon *j, const uint8_t *p, double acc[3], double gyro[3]) {
    double a[3], g[3];
    for (int i = 0; i < 3; i++) {
        a[i] = s16le(p + 2 * i) * j->acc_k[i];
        g[i] = (s16le(p + 6 + 2 * i) - j->gyro_off[i]) * j->gyro_k[i];
    }
    if (j->side == JOYCON_LEFT) {
        acc[0] = a[1], acc[1] = -a[0], acc[2] = -a[2];
        gyro[0] = -g[1], gyro[1] = g[0], gyro[2] = g[2];
    } else {
        acc[0] = -a[1], acc[1] = -a[0], acc[2] = a[2];
        gyro[0] = g[1], gyro[1] = g[0], gyro[2] = -g[2];
    }
}

// The ring's raw reading to -1..1 around its resting value (RING_RANGE).
static void ring_update(int16_t raw) {
    ring_raw = raw;
    __atomic_store_n(&ring_raw_shared, raw, __ATOMIC_RELAXED);
    if (!ring_have_idle) {
        ring_have_idle = 1;
        ring_idle = raw;
        ring_min = (int16_t)(raw - RING_RANGE);
        ring_max = (int16_t)(raw + RING_RANGE);
        rt_log("joycon: Ring-Con resting reading %d", raw);
    }
    if (raw > ring_max) ring_max = raw;
    if (raw < ring_min) ring_min = raw;
    float f = raw >= ring_idle ? (float)(raw - ring_idle) / (float)(ring_max - ring_idle)
                               : (float)(raw - ring_idle) / (float)(ring_idle - ring_min);
    if (ring_invert) f = -f;
    int32_t bits;
    memcpy(&bits, &f, sizeof bits);
    __atomic_store_n(&ring_force_bits, bits, __ATOMIC_RELAXED);
}

// A report in from the Joy-Con: 0x30 (buttons, sticks, three IMU samples) or 0x21 (a reply, which also carries the
// buttons and sticks). With the ring polled, the third IMU sample's place carries the ring's data, its flex at bytes
// 39 and 40.
static void pad_report(JoyCon *j, const uint8_t *r, int n, uint64_t now) {
    if (n < 13 || (r[0] != IN_FULL && r[0] != IN_REPLY && r[0] != IN_MCU)) return;
    int32_t x, y;
    pad_stick(&j->stick, r + (j->side == JOYCON_LEFT ? 6 : 9), &x, &y);
    __atomic_store_n(&j->buttons, pad_buttons(j->side, r), __ATOMIC_RELAXED);
    __atomic_store_n(&j->sx, x, __ATOMIC_RELAXED);
    __atomic_store_n(&j->sy, y, __ATOMIC_RELAXED);
    if ((r[0] != IN_FULL && r[0] != IN_MCU) || n < 49) return;
    if (r[0] == IN_MCU && j->side == JOYCON_RIGHT) ir_packet(j, r, n);   // the MCU's data follows the IMU's
    int ring = j->side == JOYCON_RIGHT && ring_polling;
    if (ring) ring_update(s16le(r + 39));
    pad_samples(j, r, ring, now);
    if (logging && now - j->logged_at > 5000000000ull) {
        j->logged_at = now;
        double acc[3], gyro[3];
        pad_imu(j, r + 13, acc, gyro);
        rt_log("joycon: %s: buttons %#llx stick %d,%d acc %.2f %.2f %.2f G gyro %.2f %.2f %.2f rad/s", j->name,
               (unsigned long long)j->buttons, x, y, acc[0], acc[1], acc[2], gyro[0], gyro[1], gyro[2]);
        if (ring) rt_log("joycon: Ring-Con raw %d (rest %d, window %d..%d)", ring_raw, ring_idle, ring_min, ring_max);
    }
}

// The report's three IMU samples to the motion fusion. They are newest first (SDL's driver sends the third first),
// 5 ms apart, and a report comes every 15 ms, but Bluetooth delivers reports unevenly, often two at once, so their
// arrival times are not the samples' times. The samples get a clock of their own instead, as SDL's driver gives them:
// each one a measured interval after the one before, the interval measured over about three seconds of samples, and
// the clock set back to the arrival time only after a gap (lost reports) or when it runs ahead of it. Steady steps
// keep the integrated motion and the game's view of a stride regular. With the ring polled, the oldest sample's place
// carries the ring's reading: its time passes, but nothing is fed for it.
static void pad_samples(JoyCon *j, const uint8_t *r, int ring, uint64_t now) {
    enum { MEASURE = 600 };
    if (!j->rate_ns) j->rate_ns = SAMPLE_NS;
    if (!j->rate_from) j->rate_from = now;
    j->rate_n += 3;
    if (j->rate_n >= MEASURE) {
        uint64_t per = (now - j->rate_from) / j->rate_n;
        if (per >= 4000000ull && per <= 6000000ull) j->rate_ns = per;   // a stall in between measures nothing useful
        j->rate_n = 0, j->rate_from = now;
    }
    uint64_t span = 3 * j->rate_ns, slack = 50000000ull;
    if (!j->clock_ns || j->clock_ns + span + slack < now || j->clock_ns + span > now + slack) j->clock_ns = now - span;
    for (int k = 2; k >= 0; k--) {
        j->clock_ns += j->rate_ns;
        if (ring && k == 2) continue;
        double acc[3], gyro[3];
        pad_imu(j, r + 13 + 12 * k, acc, gyro);
        motion_feed(j->motion, acc, gyro, j->clock_ns);
    }
}

// ---- the Ring-Con

// CRC-8 with polynomial 0x07 (no reflection, no final inversion), which the MCU's configuration packet carries.
static uint8_t mcu_crc8(const uint8_t *p, int n) {
    uint8_t crc = 0;
    for (int i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (uint8_t)(crc & 0x80 ? crc << 1 ^ 0x07 : crc << 1);
    }
    return crc;
}

// RFA_RINGCON_PROBE=1: find out how the console carries the game's ring commands (nn::hidbus::SendAndReceive) to the
// ring. The polling configuration the game passes to EnableJoyPollingReceiveMode (01 01 02) reaches the Joy-Con as
// subcommand 0x5a's 04 01 01 02, so the commands are expected to go the same way through the remaining "external
// device" subcommand, 0x58, which no public description covers. Only the game's read commands are sent (firmware,
// id, factory and user calibration, the push counter), framed as the bare 4-byte word and with the length in front,
// and each reply is logged; polling is configured again afterwards by ring_start.
static void ring_probe_commands(JoyCon *j, int *lost) {
    static const uint8_t cmds[5][4] = {{0x00, 0x00, 0x02, 0x00}, {0x00, 0x01, 0x02, 0x00}, {0x04, 0x0a, 0x02, 0x00},
                                       {0x04, 0x1a, 0x02, 0x00}, {0x04, 0x32, 0x02, 0x00}};
    uint8_t r[IN_LEN];
    for (int framing = 0; framing < 2 && !*lost; framing++)
        for (int i = 0; i < 5 && !*lost; i++) {
            uint8_t q[5] = {4};
            memcpy(q + framing, cmds[i], 4);
            int ack = pad_subcmd(j, SUB_EXT_SEND, q, 4 + framing, r, lost);
            char hex[3 * 32 + 1] = "";
            for (int k = 0; ack >= 0 && k < 32; k++) snprintf(hex + 3 * k, 4, " %02x", r[15 + k]);
            rt_log("joycon: ring probe %s %02x%02x%02x%02x: %s%s", framing ? "length+word" : "word", cmds[i][3],
                   cmds[i][2], cmds[i][1], cmds[i][0], ack < 0 ? "no reply" : ack & 0x80 ? "ack" : "refused",
                   ack < 0 ? "" : hex);
            plat_sleep_ms(20);
        }
}

// The right Joy-Con's MCU drives its rail. Turned on and put in standby, it answers "external device info" with the
// id of what is plugged in, 0x2000 for a Ring-Con (in the reply's first two data bytes). The ring then needs its data
// format (the 37 bytes a Switch sends, as yuzu's RingConProtocol::ConfigureRing records them) and polling switched
// on; from then on every full report carries its reading. 1 when the ring is polling.
static int ring_start(JoyCon *j, int *lost) {
    static const uint8_t format[37] = {0x06, 0x03, 0x25, 0x06, 0x00, 0x00, 0x00, 0x00, 0x1c, 0x16, 0xed, 0x34, 0x36,
                                       0x00, 0x00, 0x00, 0x0a, 0x64, 0x0b, 0xe6, 0xa9, 0x22, 0x00, 0x00, 0x04, 0x00,
                                       0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90, 0xa8, 0xe1, 0x34, 0x36};
    static const uint8_t polling[4] = {0x04, 0x01, 0x01, 0x02};
    static const uint8_t on = 1;
    uint8_t config[38] = {0x21, 0x01, 0x01};   // configure the MCU: set its device mode to standby
    config[37] = mcu_crc8(config + 1, 36);
    if (!pad_do(j, SUB_MCU_STATE, &on, 1, lost) || !pad_do(j, SUB_MCU_CONFIG, config, sizeof config, lost)) return 0;
    uint8_t r[IN_LEN];
    int found = 0;
    for (int i = 0; i < 8 && !found && !*lost; i++) {
        int ack = pad_subcmd(j, SUB_EXT_INFO, NULL, 0, r, lost);
        found = ack >= 0 && (ack & 0x80) && r[15] == 0x00 && r[16] == 0x20;
        if (logging && ack >= 0)
            rt_log("joycon: rail device info: ack %#04x, %02x %02x %02x %02x", ack, r[15], r[16], r[17], r[18]);
        if (!found) plat_sleep_ms(30);
    }
    if (!found) return 0;
    if (!pad_do(j, SUB_EXT_FORMAT, format, sizeof format, lost) || !pad_do(j, SUB_EXT_POLLING, polling, 4, lost)) {
        rt_log("joycon: a Ring-Con is on the right Joy-Con but did not start polling");
        return 0;
    }
    static int probed;   // once a session: on a reconnect the Joy-Con answers slowly and the probe adds nothing
    if (ring_probe && !probed) probed = 1, ring_probe_commands(j, lost);
    ring_have_idle = 0;
    ring_polling = 1;
    __atomic_store_n(&ring_state, JOYCON_RING_ON, __ATOMIC_RELAXED);
    rt_log("joycon: Ring-Con found on the right Joy-Con's rail");
    return 1;
}

// The right Joy-Con's thread: carry a posted command to the ring. Subcommand 0x58 takes the command's length and its
// bytes; the reply's data starts with a status byte (0 when the ring answered) and the length of what follows, which
// is the ring's own reply in the layout the game reads (RFA_RINGCON_PROBE runs showed firmware, id, calibration and
// counters this way).
// The length of the ring's reply to the game's commands, as the ring gave them (RFA_RINGCON_PROBE and passthrough
// runs); 0 for one not seen. A reply of another length is the late answer to an earlier command.
static int ring_reply_len(const uint8_t *cmd) {
    static const struct { uint8_t c[4]; uint8_t len; } t[] = {
        {{0x00, 0x00, 0x02, 0x00}, 8}, {{0x00, 0x01, 0x02, 0x00}, 16}, {{0x05, 0x01, 0x02, 0x00}, 8},
        {{0x04, 0x05, 0x02, 0x00}, 8}, {{0x04, 0x0a, 0x02, 0x00}, 0x14}, {{0x04, 0x1a, 0x02, 0x00}, 0x14},
        {{0x04, 0x31, 0x02, 0x00}, 8}, {{0x04, 0x32, 0x02, 0x00}, 8},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++)
        if (!memcmp(cmd, t[i].c, 4)) return t[i].len;
    return 0;
}

static void ring_command_pump(JoyCon *j, int *lost) {
    uint8_t q[33], r[IN_LEN];
    int n;
    plat_mutex_lock(&cmd_lock);
    if (cmd_state != 1) {
        plat_mutex_unlock(&cmd_lock);
        return;
    }
    n = cmd_in_n;
    q[0] = (uint8_t)n;
    memcpy(q + 1, cmd_in, (size_t)n);
    plat_mutex_unlock(&cmd_lock);
    int want = n >= 4 ? ring_reply_len(q + 1) : 0, ack = -1, len = -1;
    for (int attempt = 0; attempt < 2 && len < 0 && ring_polling && !*lost; attempt++) {
        ack = pad_subcmd(j, SUB_EXT_SEND, q, n + 1, r, lost);
        len = ack >= 0 && (ack & 0x80) && r[15] == 0 && r[16] <= sizeof cmd_out && 17 + r[16] <= IN_LEN ? r[16] : -1;
        if (len >= 0 && want && len != want) {
            rt_log("joycon: ring command %02x%02x%02x%02x: a reply of %d bytes, not %d: an earlier command's, dropped",
                   q[4], q[3], q[2], q[1], len, want);
            len = -1;
        }
    }
    if (logging || len < 0) {
        char hex[3 * 24 + 1] = "";
        for (int k = 0; k < 24 && ack >= 0; k++) snprintf(hex + 3 * k, 4, " %02x", r[15 + k]);
        rt_log("joycon: ring command %02x%02x%02x%02x: %s%s", q[4], q[3], q[2], q[1],
               len >= 0 ? "answered" : ack < 0 ? "no reply" : "refused", hex);
    }
    plat_mutex_lock(&cmd_lock);
    if (len > 0) memcpy(cmd_out, r + 17, (size_t)len);
    cmd_len = len;
    cmd_state = 2;
    plat_cond_broadcast(&cmd_cond);
    plat_mutex_unlock(&cmd_lock);
}

int joycon_ring_command(const uint8_t *in, int n, uint8_t *out, int cap) {
    if (joycon_ring_state() != JOYCON_RING_ON || n <= 0 || n > (int)sizeof cmd_in) return -1;
    static PlatMutex one = PLAT_MUTEX_INIT;   // one command at a time, as the bus takes them
    plat_mutex_lock(&one);
    plat_mutex_lock(&cmd_lock);
    memcpy(cmd_in, in, (size_t)n);
    cmd_in_n = n;
    cmd_state = 1;
    uint64_t until = plat_now_ns() + 1000000000ull;
    while (cmd_state != 2 && plat_now_ns() < until) plat_cond_wait_ms(&cmd_cond, &cmd_lock, 50);
    int len = cmd_state == 2 ? cmd_len : -1;
    if (len > cap) len = cap;
    if (len > 0) memcpy(out, cmd_out, (size_t)len);
    cmd_state = 0;
    plat_mutex_unlock(&cmd_lock);
    plat_mutex_unlock(&one);
    return len;
}

int joycon_ring_raw(void) { return __atomic_load_n(&ring_raw_shared, __ATOMIC_RELAXED); }

// ---- the IR camera
// The right Joy-Con's camera, driven by the same MCU as its rail, so the two take turns. Stage one of the heart-rate
// support, RFA_IR_TEST=1: the camera streams in its image-transfer mode instead of the ring running, and the mean
// brightness of each frame goes to logs/ir-trace.csv (milliseconds, mean, darkest and brightest pixel) and a line a
// second to the log. A thumb held on the camera shows the pulse there; the game's heart-rate measurement reads a
// brightness like this one (its hand-analysis packets' intensity, nerd_gillette_internal::otete::jaimev2).
//
// The setup is the one yuzu's IrsProtocol (src/input_common/helpers/joycon_protocol/irs.cpp, GPL, read for
// behaviour only) performs: input reports 0x31, which carry the MCU's data after the IMU's; the MCU on and in standby,
// then in IR mode; the camera set to image transfer; two batches of its registers; then every image arrives in 300
// byte fragments (byte 49 is 0x03, the fragment's number at 52, its pixels from 59), each acknowledged by an MCU
// request naming it. At 20x15 a frame is one fragment, so a frame comes with every report or two.
enum { IR_RES_20X15 = 0x6a, IR_FRAGMENTS_20X15 = 0x00 };
#define IR_REREQUEST_NS 100000000ull   // no frame for 100 ms: ask for one again

static int ir_test;                    // RFA_IR_TEST
static int ir_on;                      // the right Joy-Con's thread: the camera streams
static uint8_t ir_last_fragment;
static uint64_t ir_asked_ns;
static PlatAppend *ir_trace;
static unsigned ir_frames;             // since the last log line
static double ir_sum, ir_lo, ir_hi;
static uint64_t ir_line_ns, ir_start_ns, ir_run_ns;   // the last log line, this start, the first start
// The exposure in microseconds; the register counts 31.2 to the microsecond (300 us is 0x2490, yuzu's and
// jc_toolkit's default for a room). A thumb on the lens needs far less, and how much less depends on the skin and on
// how firmly it rests: on one thumb 20 us read about 170 of 255 and 40 us about 226 with pixels clipped. A pulse is a
// change of a percent or two, which clipping cuts off, so the exposure follows the thumb (ir_auto_exposure): every
// IR_AE_NS with a thumb on the lens (a mean over IR_THUMB), down by 30 % when more than a fifth of the frames had a
// pixel at 255, up by 30 % when the mean is under IR_AE_LOW, between IR_EXPOSURE_MIN and IR_EXPOSURE_MAX us. The camera
// restarts for each change; the trace's setting column counts them. Both LED groups (register 0x1000 = 0x00), and the
// camera's own denoise off, which smooths over small changes.
#define IR_AE_NS 2000000000ull
#define IR_AE_SETTLE_NS 1500000000ull   // after a start, frames come in before the first decision counts them
#define IR_THUMB 60.0
#define IR_AE_LOW 110.0
#define IR_EXPOSURE_MIN 3
#define IR_EXPOSURE_MAX 60
static unsigned ir_step;
static unsigned ir_exposure_us = 15;   // kept between measurements: the next starts where the last one settled
static uint8_t ir_leds, ir_denoise;
// The game's measurement (joycon_ir_run, ov_irsensor.c): wanted on, and when the camera started for it. The exposure
// follows the thumb for IR_AE_WINDOW_NS and then stays: a change restarts the camera, a gap and a step in the
// brightness the heart rate would read as a beat.
#define IR_AE_WINDOW_NS 6000000000ull
#define IR_RETRY_NS 3000000000ull
static volatile int32_t ir_want;
static uint64_t ir_session_ns, ir_failed_ns;
static int ir_enabled = 1;   // RFA_IR
// Each frame's brightness, the sum of its 300 pixels, for the game (joycon_ir_samples), under ir_lock.
enum { IR_KEEP = 256 };
static PlatMutex ir_lock = PLAT_MUTEX_INIT;
static JoyconIrSample ir_ring[IR_KEEP];
static uint64_t ir_seq;
static unsigned ae_frames, ae_clipped;   // since ae_from: frames, and frames with a pixel at 255
static double ae_sum;
static uint64_t ae_from;

// An MCU request (output report 0x11): sub at byte 10, 38 bytes of data with their CRC-8 at 36 and 0xff at 37.
static int mcu_request(JoyCon *j, uint8_t sub, uint8_t d[38]) {
    d[36] = mcu_crc8(d, 36);
    d[37] = 0xff;
    return pad_send(j, OUT_MCU, sub, d, 38);
}

// Ask for the MCU's state until it reports mode (byte 49 a state report, the mode at 56). 1 when it does.
static int mcu_wait_mode(JoyCon *j, uint8_t mode, int *lost) {
    uint8_t buf[IN_LEN];
    for (int t = 0; t < 16 && !*lost; t++) {
        if (!pad_send(j, OUT_MCU, 0x01, NULL, 0)) {
            *lost = 1;
            return 0;
        }
        uint64_t until = plat_now_ns() + 200000000ull;
        while (plat_now_ns() < until) {
            int got = SDL_hid_read_timeout(j->dev, buf, sizeof buf, 50);
            if (got < 0) {
                *lost = 1;
                return 0;
            }
            if (got <= 0) continue;
            pad_report(j, buf, got, kern_now_ns());
            if (buf[0] == IN_MCU && got > 56 && buf[49] == 0x01 && buf[56] == mode) return 1;
        }
    }
    return 0;
}

// One camera register write: its 16-bit address (low byte first) and the value.
static uint8_t *ir_reg(uint8_t *p, uint16_t addr, uint8_t value) {
    p[0] = (uint8_t)addr, p[1] = (uint8_t)(addr >> 8), p[2] = value;
    return p + 3;
}

// Send an MCU configuration (subcommand 0x21, CRC-8 of bytes 1..36 at 37) until the reply's first data byte is one
// of ok1 or ok2 (0 for none), up to 28 times. 1 when it was.
static int mcu_configure(JoyCon *j, uint8_t c[38], uint8_t ok1, uint8_t ok2, int *lost, const char *what) {
    uint8_t r[IN_LEN];
    c[37] = mcu_crc8(c + 1, 36);
    for (int t = 0; t < 28 && !*lost; t++) {
        int ack = pad_subcmd(j, SUB_MCU_CONFIG, c, 38, r, lost);
        if (ack >= 0 && (r[15] == ok1 || (ok2 && r[15] == ok2))) return 1;
    }
    rt_log("joycon: the IR camera did not take its %s", what);
    return 0;
}

static int ir_start(JoyCon *j, int *lost) {
    static const uint8_t mcu = IN_MCU, on = 1;
    if (!pad_do(j, SUB_REPORT_MODE, &mcu, 1, lost) || !pad_do(j, SUB_MCU_STATE, &on, 1, lost)) return 0;
    if (!mcu_wait_mode(j, 1, lost)) {
        rt_log("joycon: the right Joy-Con's MCU did not reach standby; no IR camera");
        return 0;
    }
    uint8_t c[38] = {0x21, 0x00, 0x05};   // MCU mode: IR; the state report below tells whether it took
    c[37] = mcu_crc8(c + 1, 36);
    pad_do(j, SUB_MCU_CONFIG, c, sizeof c, lost);
    if (!mcu_wait_mode(j, 5, lost)) {
        rt_log("joycon: the right Joy-Con's MCU did not reach IR mode; no IR camera");
        return 0;
    }
    uint8_t cfg[38] = {0x23, 0x01, 0x07, IR_FRAGMENTS_20X15, 0x00, 0x05, 0x00, 0x18};   // image transfer, MCU 5.24
    if (!mcu_configure(j, cfg, 0x0b, 0, lost, "image transfer mode")) return 0;
    // First batch: 20x15, the exposure, both LED groups, digital gain 1, external light filter on, white threshold.
    unsigned exposure = ir_exposure_us * 312 / 10;
    uint8_t r1[38] = {0x23, 0x04, 9}, *p = r1 + 3;
    p = ir_reg(p, 0x2e00, IR_RES_20X15);
    p = ir_reg(p, 0x3001, (uint8_t)exposure);
    p = ir_reg(p, 0x3101, (uint8_t)(exposure >> 8));
    p = ir_reg(p, 0x3201, 0x00);
    p = ir_reg(p, 0x1000, ir_leds);
    p = ir_reg(p, 0x2e01, 0x10);
    p = ir_reg(p, 0x2f01, 0x00);
    p = ir_reg(p, 0x0e00, 0x03);
    ir_reg(p, 0x4301, 0xc8);
    r1[37] = mcu_crc8(r1 + 1, 36);
    uint8_t rr[IN_LEN];
    int ok = 0;
    for (int t = 0; t < 28 && !ok && !*lost; t++) {
        int ack = pad_subcmd(j, SUB_MCU_CONFIG, r1, 38, rr, lost);
        if (t == 0) {   // the first time, the MCU is also told to start reporting
            uint8_t d[38] = {0x02};
            mcu_request(j, 0x03, d);
        }
        ok = ack >= 0 && ((rr[15] == 0x13 && rr[17] == 0x07) || rr[15] == 0x23);
    }
    if (!ok) {
        rt_log("joycon: the IR camera did not take its first registers");
        return 0;
    }
    // Second batch: LED intensity 0x0f10, image not flipped, denoise 0x012344, update time, then finalize.
    uint8_t r2[38] = {0x23, 0x04, 8};
    p = r2 + 3;
    p = ir_reg(p, 0x1100, 0x0f);
    p = ir_reg(p, 0x1200, 0x10);
    p = ir_reg(p, 0x2d00, 0x00);
    p = ir_reg(p, 0x6701, ir_denoise ? 0x01 : 0x00);   // denoise on, and its edge and colour settings
    p = ir_reg(p, 0x6801, 0x23);
    p = ir_reg(p, 0x6901, 0x44);
    p = ir_reg(p, 0x0400, 0x2d);
    ir_reg(p, 0x0700, 0x01);
    if (!mcu_configure(j, r2, 0x13, 0x23, lost, "second registers")) return 0;
    ir_on = 1;
    ir_last_fragment = 0;
    ir_asked_ns = 0;
    ir_start_ns = ir_line_ns = kern_now_ns();
    if (!ir_run_ns) ir_run_ns = ir_start_ns;
    ae_frames = ae_clipped = 0, ae_sum = 0, ae_from = ir_start_ns + IR_AE_SETTLE_NS;
    ir_frames = 0;
    if (ir_test && !ir_trace) {
        const char *log = rt_log_path();
        char path[1100];
        if (log) {
            snprintf(path, sizeof path, "%s", log);
            char *slash = strrchr(path, '/');
            if (slash) {
                snprintf(slash + 1, sizeof path - (size_t)(slash + 1 - path), "ir-trace.csv");
                ir_trace = plat_append_open(path);
                if (ir_trace) plat_append_write(ir_trace, "ms,setting,exposure_us,mean,min,max\n", 36);
            }
        }
    }
    rt_log("joycon: IR camera streaming 20x15 images, setting %u: %u us exposure, LEDs %#04x, denoise %s%s",
           ir_step + 1, ir_exposure_us, ir_leds, ir_denoise ? "on" : "off",
           ir_test ? "; the brightness goes to logs/ir-trace.csv" : "");
    return 1;
}

// The exposure the last IR_AE_NS of frames call for (ir_exposure_us when it stays), or 0 before they are in.
static unsigned ir_auto_exposure(uint64_t now) {
    if (now < ae_from || now - ae_from < IR_AE_NS || !ae_frames) return 0;
    double mean = ae_sum / ae_frames;
    unsigned want = ir_exposure_us;
    if (mean > IR_THUMB && ae_clipped * 5 > ae_frames) want = ir_exposure_us * 7 / 10;
    else if (mean > IR_THUMB && mean < IR_AE_LOW) want = (ir_exposure_us * 13 + 9) / 10;
    if (want < IR_EXPOSURE_MIN) want = IR_EXPOSURE_MIN;
    if (want > IR_EXPOSURE_MAX) want = IR_EXPOSURE_MAX;
    ae_frames = ae_clipped = 0, ae_sum = 0, ae_from = now;
    return want;
}

static void ir_ask(JoyCon *j, uint8_t fragment) {
    uint8_t d[38] = {0};
    d[3] = fragment;   // the fragment received; the MCU sends the next
    mcu_request(j, 0x03, d);
    ir_asked_ns = kern_now_ns();
}

// A 0x31 report while the camera streams: an image fragment (MCU report 0x03) is a whole 20x15 frame.
static void ir_packet(JoyCon *j, const uint8_t *r, int n) {
    if (!ir_on || n < 59 + 300 || r[49] != 0x03) return;
    uint8_t frag = r[52];
    const uint8_t *px = r + 59;
    unsigned sum = 0, lo = 255, hi = 0;
    for (int i = 0; i < 300; i++) {
        sum += px[i];
        if (px[i] < lo) lo = px[i];
        if (px[i] > hi) hi = px[i];
    }
    double mean = sum / 300.0;
    uint64_t now = kern_now_ns();
    if (ir_trace) {
        char line[64];
        int k = snprintf(line, sizeof line, "%.1f,%u,%u,%.2f,%u,%u\n", (now - ir_run_ns) / 1e6, ir_step + 1,
                         ir_exposure_us, mean, lo, hi);
        plat_append_write(ir_trace, line, (size_t)k);
    }
    plat_mutex_lock(&ir_lock);
    ir_seq++;
    ir_ring[ir_seq % IR_KEEP] = (JoyconIrSample){ir_seq, now, sum};
    plat_mutex_unlock(&ir_lock);
    if (now >= ae_from) ae_frames++, ae_clipped += hi == 255, ae_sum += mean;
    if (!ir_frames || mean < ir_lo) ir_lo = mean;
    if (!ir_frames || mean > ir_hi) ir_hi = mean;
    ir_sum += mean;
    ir_frames++;
    if (now - ir_line_ns >= 1000000000ull && (ir_test || logging)) {
        rt_log("joycon: IR setting %u: %u frames/s at %u us, brightness %.1f (%.1f..%.1f)", ir_step + 1, ir_frames,
               ir_exposure_us,
               ir_sum / ir_frames, ir_lo, ir_hi);
        ir_frames = 0, ir_sum = 0, ir_line_ns = now;
    }
    ir_last_fragment = frag;
    ir_ask(j, frag);
}

// The right Joy-Con's thread: follow the game's measurement (ir_want). The camera and the rail share the MCU, so the
// ring's polling stops while the camera runs, and the ring is set up again after it.
static void ir_switch(JoyCon *j, uint64_t now, int *lost) {
    int want = __atomic_load_n(&ir_want, __ATOMIC_ACQUIRE);
    if (want && !ir_on && now - ir_failed_ns >= IR_RETRY_NS) {
        static const uint8_t none = 0;
        if (ring_polling) {
            pad_do(j, SUB_EXT_STOP_POLLING, &none, 0, lost);
            ring_polling = 0;
        }
        ir_session_ns = now;
        if (!ir_start(j, lost)) {
            ir_failed_ns = now;
            rt_log("joycon: the IR camera did not start for the heart rate; trying again in a few seconds");
        }
    } else if (!want && ir_on) {
        static const uint8_t off = 0, full = IN_FULL;
        ir_on = 0;
        pad_do(j, SUB_MCU_STATE, &off, 1, lost);
        pad_do(j, SUB_REPORT_MODE, &full, 1, lost);
        rt_log("joycon: IR camera off; the Ring-Con comes back");
        if (ring_wanted && !*lost) ring_start(j, lost);
        ring_next_try = kern_now_ns() + RING_RETRY_NS;
    }
}

int joycon_ir_available(void) { return ir_enabled && joycon_enabled() && joycon_ready(JOYCON_RIGHT); }

void joycon_ir_run(int on) {
    if (__atomic_exchange_n(&ir_want, on ? 1 : 0, __ATOMIC_ACQ_REL) != (on ? 1 : 0))
        rt_log("joycon: the game %s the IR camera", on ? "starts" : "stops");
}

int joycon_ir_samples(uint64_t after, JoyconIrSample *out, int max) {
    plat_mutex_lock(&ir_lock);
    uint64_t first = after + 1, oldest = ir_seq >= IR_KEEP ? ir_seq - IR_KEEP + 1 : 1;
    if (first < oldest) first = oldest;
    if (ir_seq >= first && ir_seq - first + 1 > (uint64_t)max) first = ir_seq - (uint64_t)max + 1;
    int n = 0;
    for (uint64_t s = first; s <= ir_seq && n < max; s++) out[n++] = ir_ring[s % IR_KEEP];
    plat_mutex_unlock(&ir_lock);
    return n;
}

uint64_t joycon_ir_latest(void) {
    plat_mutex_lock(&ir_lock);
    uint64_t s = ir_seq;
    plat_mutex_unlock(&ir_lock);
    return s;
}

// ---- rumble

// One amplitude 0..1 as HD rumble's 0..100 code: the log curves dekuNukem's table follows above 0.12, linear below.
static int amp_code(float a) {
    if (!(a > 0)) return 0;
    if (a > 1) a = 1;
    double e = a > 0.23 ? log2(a * 8.7) * 32 : a > 0.12 ? log2(a * 17) * 16 : a / 0.12 * (log2(0.12 * 17) * 16);
    long c = lround(e);
    return c < 0 ? 0 : c > 100 ? 100 : (int)c;
}

// A VibrationValue as the four bytes of one Joy-Con's HD rumble: the high band's frequency (9 bits) and amplitude, then
// the low band's frequency (7 bits) and amplitude, whose lowest bit sits at the top of the third byte.
static void rumble_encode(float al, float fl, float ah, float fh, uint8_t out[4]) {
    if (!isfinite(al) || !isfinite(fl) || !isfinite(ah) || !isfinite(fh)) {
        memcpy(out, rumble_neutral, 4);
        return;
    }
    fh = fh < 81.75f ? 81.75f : fh > 1252.0f ? 1252.0f : fh;
    fl = fl < 40.875f ? 40.875f : fl > 626.0f ? 626.0f : fl;
    int hf = ((int)lround(log2(fh / 10.0) * 32) - 0x60) * 4, lf = (int)lround(log2(fl / 10.0) * 32) - 0x40;
    hf = hf < 0 ? 0 : hf > 0x1fc ? 0x1fc : hf;
    lf = lf < 1 ? 1 : lf > 0x7f ? 0x7f : lf;
    int ha = amp_code(ah), la = amp_code(al);
    int lf_amp = (la / 2 + 0x40) | (la & 1 ? 0x8000 : 0);
    out[0] = (uint8_t)(hf & 0xff);
    out[1] = (uint8_t)(ha * 2 + (hf >> 8));
    out[2] = (uint8_t)(lf + (lf_amp >> 8 & 0xff));
    out[3] = (uint8_t)(lf_amp & 0xff);
}

void joycon_rumble(int side, float amp_low, float freq_low, float amp_high, float freq_high) {
    if (side < 0 || side > 1 || !joycon_ready(side)) return;
    JoyCon *j = &pads[side];
    uint8_t v[4];
    rumble_encode(amp_low, freq_low, amp_high, freq_high, v);
    plat_mutex_lock(&j->rumble_lock);
    memcpy(j->rumble, v, 4);
    j->rumble_at = kern_now_ns();
    plat_mutex_unlock(&j->rumble_lock);
}

// Device thread: send the game's vibration when it changed, and again every RUMBLE_REFRESH_NS while it is not neutral.
static void rumble_pump(JoyCon *j, uint64_t now) {
    uint8_t want[4];
    plat_mutex_lock(&j->rumble_lock);
    memcpy(want, j->rumble_at && now - j->rumble_at < RUMBLE_STALE_NS ? j->rumble : rumble_neutral, 4);
    plat_mutex_unlock(&j->rumble_lock);
    int changed = memcmp(want, j->sent, 4) != 0, active = memcmp(want, rumble_neutral, 4) != 0;
    if (changed ? now - j->sent_at < RUMBLE_GAP_NS : !active || now - j->sent_at < RUMBLE_REFRESH_NS) return;
    plat_mutex_lock(&j->write_lock);
    memcpy(j->sent, want, 4);
    j->sent_at = now;
    pad_send_locked(j, OUT_RUMBLE, 0, NULL, 0);
    plat_mutex_unlock(&j->write_lock);
}

// The rumble thread: vibration goes out from here, never from the device thread. A Bluetooth write can block for a
// while on Windows; on the device thread the reports would wait behind it, and three seconds of them end the
// connection (LOST_NS). SDL's Switch driver writes rumble from a thread of its own for the same reason.
static void rumble_main(void *arg) {
    JoyCon *j = arg;
    while (!__atomic_load_n(&j->stop, __ATOMIC_ACQUIRE)) {
        rumble_pump(j, kern_now_ns());
        plat_sleep_ms(5);
    }
}

// ---- the device thread

static void pad_setup(JoyCon *j, int *lost) {
    uint8_t r[IN_LEN];
    static const uint8_t zero = 0, one = 1, full = IN_FULL;
    if (pad_subcmd(j, SUB_DEVICE_INFO, NULL, 0, r, lost) >= 0)
        rt_log("joycon: %s Joy-Con, firmware %d.%d", j->name, r[15], r[16]);
    pad_do(j, SUB_LOW_POWER, &zero, 1, lost);
    stick_cal_load(j, lost);
    imu_cal_load(j, lost);
    pad_do(j, SUB_VIBRATION, &one, 1, lost);
    pad_do(j, SUB_IMU, &one, 1, lost);
    pad_do(j, SUB_REPORT_MODE, &full, 1, lost);
    const uint8_t lights = j->side == JOYCON_RIGHT ? 0x01 : 0x02;   // player 1 on the ring, 2 on the leg strap
    pad_do(j, SUB_PLAYER_LIGHTS, &lights, 1, lost);
}

static void pad_main(void *arg) {
    JoyCon *j = arg;
    int lost = 0;
    if (!j->motion) {
        j->motion = motion_new();
        motion_auto_bias(j->motion);   // the gyro's zero drift is learned at rest, as the console does for a Joy-Con
    }
    j->clock_ns = 0, j->rate_from = 0, j->rate_n = 0;
    motion_restart(j->motion);
    memcpy(j->sent, rumble_neutral, 4);
    j->sent_at = 0;
    __atomic_store_n(&j->stop, 0, __ATOMIC_RELEASE);
    SDL_hid_set_nonblocking(j->dev, 0);
    pad_setup(j, &lost);
    if (j->side == JOYCON_RIGHT) {
        ring_polling = 0;
        __atomic_store_n(&ring_state, JOYCON_RING_ABSENT, __ATOMIC_RELAXED);
        if (ir_test && !lost) {
            ir_step = 0;
            if (!ir_start(j, &lost)) rt_log("joycon: RFA_IR_TEST: the IR camera did not start");
        } else if (ring_wanted && !lost && !ring_start(j, &lost))
            rt_log("joycon: no Ring-Con on the right Joy-Con's rail yet; looking again every few seconds");
        ring_next_try = kern_now_ns() + RING_RETRY_NS;
    }
    PlatThread *rumbler = NULL;
    if (!lost) {
        rumbler = plat_thread_new(rumble_main, j, j->side ? "joycon-right-rumble" : "joycon-left-rumble");
        __atomic_store_n(&j->ready, 1, __ATOMIC_RELEASE);
        rt_log("joycon: %s Joy-Con ready", j->name);
    }
    uint8_t buf[IN_LEN];
    uint64_t last = kern_now_ns();
    while (!lost) {
        int got = SDL_hid_read_timeout(j->dev, buf, sizeof buf, 20);
        uint64_t now = kern_now_ns();
        if (got < 0) break;
        if (got > 0) {
            pad_report(j, buf, got, now);
            last = now;
        } else if (now - last > LOST_NS)
            break;
        if (j->side == JOYCON_RIGHT) ring_command_pump(j, &lost);
        if (j->side == JOYCON_RIGHT && ir_on && now - ir_asked_ns > IR_REREQUEST_NS) ir_ask(j, ir_last_fragment);
        if (j->side == JOYCON_RIGHT && !ir_test) ir_switch(j, now, &lost);
        unsigned want = j->side == JOYCON_RIGHT && ir_on && (ir_test || now - ir_session_ns < IR_AE_WINDOW_NS)
                            ? ir_auto_exposure(now) : 0;
        if (want && want != ir_exposure_us) {
            static const uint8_t off = 0;
            rt_log("joycon: IR exposure %u -> %u us", ir_exposure_us, want);
            ir_step++;
            ir_exposure_us = want;
            ir_on = 0;
            pad_do(j, SUB_MCU_STATE, &off, 1, &lost);   // the camera starts over with the new exposure
            if (!lost && !ir_start(j, &lost)) rt_log("joycon: the IR camera did not restart");
        }
        if (j->side == JOYCON_RIGHT && ring_wanted && !ir_test && !ir_on && !ring_polling && now >= ring_next_try) {
            ring_start(j, &lost);
            ring_next_try = kern_now_ns() + RING_RETRY_NS;
        }
    }
    __atomic_store_n(&j->ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&j->stop, 1, __ATOMIC_RELEASE);
    if (j->side == JOYCON_RIGHT) ir_on = 0;   // a reconnect sets the camera up again
    if (rumbler) plat_thread_join(rumbler);
    if (j->side == JOYCON_RIGHT) {
        // The ring's Joy-Con is gone, so its rail reads empty until it is back, as on the console: the emulated ring,
        // with its other calibration, does not stand in mid-session.
        ring_polling = 0;
        __atomic_store_n(&ring_state, JOYCON_RING_ABSENT, __ATOMIC_RELAXED);
        __atomic_store_n(&ring_force_bits, 0, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&j->buttons, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&j->sx, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&j->sy, 0, __ATOMIC_RELAXED);
    SDL_hid_close(j->dev);
    j->dev = NULL;
    rt_log("joycon: %s Joy-Con disconnected", j->name);
    __atomic_store_n(&j->running, 0, __ATOMIC_RELEASE);
}

// Every second: open a Joy-Con of a side that has none. The first of each side wins.
static void scan_main(void *arg) {
    (void)arg;
    if (SDL_hid_init() != 0) {
        rt_log("joycon: hidapi did not start (%s): no native Joy-Cons", SDL_GetError());
        return;
    }
    char failed[2][512] = {"", ""};   // the path that last failed to open, logged once
    for (;;) {
        if (!__atomic_load_n(&pads[0].running, __ATOMIC_ACQUIRE) || !__atomic_load_n(&pads[1].running, __ATOMIC_ACQUIRE)) {
            SDL_hid_device_info *list = SDL_hid_enumerate(VENDOR_NINTENDO, 0);
            for (SDL_hid_device_info *d = list; d; d = d->next) {
                int side = d->product_id == PRODUCT_LEFT ? JOYCON_LEFT : d->product_id == PRODUCT_RIGHT ? JOYCON_RIGHT : -1;
                if (side < 0 || __atomic_load_n(&pads[side].running, __ATOMIC_ACQUIRE)) continue;
                SDL_hid_device *h = SDL_hid_open_path(d->path);
                __atomic_store_n(&pads[side].busy, !h, __ATOMIC_RELAXED);
                if (!h) {
                    if (strcmp(failed[side], d->path)) {
                        snprintf(failed[side], sizeof failed[side], "%s", d->path);
                        rt_log("joycon: the %s Joy-Con is paired but cannot be opened (%s); another program may "
                               "hold it (Steam Input, BetterJoy)", pads[side].name, SDL_GetError());
                    }
                    continue;
                }
                failed[side][0] = 0;
                pads[side].dev = h;
                __atomic_store_n(&pads[side].running, 1, __ATOMIC_RELEASE);
                if (!plat_thread_spawn(pad_main, &pads[side], side ? "joycon-right" : "joycon-left", 0)) {
                    SDL_hid_close(h);
                    pads[side].dev = NULL;
                    __atomic_store_n(&pads[side].running, 0, __ATOMIC_RELEASE);
                    rt_log("joycon: cannot start the %s Joy-Con's thread", pads[side].name);
                }
            }
            SDL_hid_free_enumeration(list);
        }
        plat_sleep_ms(1000);
    }
}

void joycon_init(void) {
    if (!joycon_enabled()) {
        rt_log("joycon: native Joy-Cons off (RFA_JOYCON=0): SDL reads them as gamepads");
        return;
    }
    logging = rt_knob("JOYCON_LOG", "0");
    ring_wanted = rt_knob("RINGCON", "1");
    ring_invert = rt_knob("RINGCON_INVERT", "0");
    ring_probe = rt_knob("RINGCON_PROBE", "0");
    ir_test = rt_knob("IR_TEST", "0");
    ir_enabled = rt_knob("IR", "1");
    plat_cond_init(&cmd_cond);
    if (!plat_thread_spawn(scan_main, NULL, "joycon-scan", 0)) rt_log("joycon: cannot start the scan thread");
    else rt_log("joycon: looking for Joy-Cons paired over Bluetooth");
}

// ---- readers

int joycon_ready(int side) {
    return side >= 0 && side < 2 && __atomic_load_n(&pads[side].ready, __ATOMIC_ACQUIRE);
}

int joycon_pad(int side, uint64_t *buttons, int32_t *x, int32_t *y) {
    if (!joycon_ready(side)) return 0;
    *buttons = __atomic_load_n(&pads[side].buttons, __ATOMIC_RELAXED);
    *x = __atomic_load_n(&pads[side].sx, __ATOMIC_RELAXED);
    *y = __atomic_load_n(&pads[side].sy, __ATOMIC_RELAXED);
    return 1;
}

int joycon_motion(int side, MotionState *out, int max, uint64_t now_ns) {
    if (!joycon_ready(side) || !pads[side].motion) return 0;
    return motion_read(pads[side].motion, out, max, now_ns);
}

int joycon_ring_state(void) { return __atomic_load_n(&ring_state, __ATOMIC_RELAXED); }

float joycon_ring_force(void) {
    if (joycon_ring_state() != JOYCON_RING_ON) return 0;
    int32_t bits = __atomic_load_n(&ring_force_bits, __ATOMIC_RELAXED);
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

// ---- the launcher's status lines

static volatile int32_t status_end;

// The launcher holds the other end of stdin: it closing, or the launcher going away, ends the run.
static void status_wait_eof(void *arg) {
    (void)arg;
    char b[64];
    while (fread(b, 1, sizeof b, stdin) > 0) {}
    __atomic_store_n(&status_end, 1, __ATOMIC_RELEASE);
}

static const char *status_word(const JoyCon *j) {
    return __atomic_load_n(&j->ready, __ATOMIC_ACQUIRE)     ? "ready"
           : __atomic_load_n(&j->running, __ATOMIC_ACQUIRE) ? "connecting"
           : __atomic_load_n(&j->busy, __ATOMIC_RELAXED)    ? "busy"
                                                            : "none";
}

// One line: left= and right= none|busy|connecting|ready; ring= none|absent|on; flex= -1 a full pull to 1 a full squeeze;
// tilt= how far the ring leans in degrees, clockwise as its holder sees it, from gravity on the right Joy-Con, 0 while
// it lies flat; the buttons as npad bits in hex.
int joycon_status_main(void) {
    static const char *const ring_words[] = {"none", "absent", "on"};
    if (!joycon_enabled()) {
        printf("joycon off\n");
        return 0;
    }
    joycon_init();
    if (!plat_thread_spawn(status_wait_eof, NULL, "status-stdin", 0)) return 1;
    while (!__atomic_load_n(&status_end, __ATOMIC_ACQUIRE)) {
        uint64_t buttons[2] = {0, 0};
        int32_t x, y;
        for (int side = 0; side < 2; side++) joycon_pad(side, &buttons[side], &x, &y);
        MotionState m;
        double tilt = 0;
        if (joycon_motion(JOYCON_RIGHT, &m, 1, kern_now_ns()) > 0 && hypot(m.acc[0], m.acc[1]) > 0.35)
            tilt = atan2(m.acc[0], -m.acc[1]) * 180 / M_PI;
        int n = printf("joycon left=%s right=%s ring=%s flex=%.3f tilt=%.1f lbuttons=%llx rbuttons=%llx\n",
                       status_word(&pads[JOYCON_LEFT]), status_word(&pads[JOYCON_RIGHT]),
                       ring_words[joycon_ring_state()], joycon_ring_force(), tilt, (unsigned long long)buttons[0],
                       (unsigned long long)buttons[1]);
        if (n < 0) break;
        plat_sleep_ms(50);
    }
    return 0;
}
