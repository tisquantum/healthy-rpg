// Emulated Ring-Con on a Joy-Con's accessory rail (nn::hidbus).
//
// The Ring-Con is a flex sensor on a ring that plugs into a Joy-Con's rail, so the game does not reach it through
// nn::hid at all. It asks nn::hidbus for a bus handle on the pad's rail, enables the external device on that bus,
// then talks to the ring two ways: a command word with its reply (SendAndReceive) for identification, calibration
// and the rep counters, and a polling mode the Joy-Con keeps filling on its own (EnableJoyPollingReceiveMode, read
// back by GetJoyPollingReceivedData) for the per-frame flex reading.
//
// The game's side of the bus is answered here. The flex reading comes from a real Ring-Con when the right Joy-Con is
// connected natively (joycon.c) and has one on its rail; without a native right Joy-Con the ring is emulated and the
// player squeezes and pulls it with ZR and ZL, since without a device on the rail the game stops at the Suit-Up Guide.
// A native right Joy-Con with nothing on its rail is a rail without a device, as on the console. The protocol is Nintendo's, not ours: the command words, the reply layouts
// and the sensor's idle and range below are what a real ring answers, and the behaviour was read from Nuzu's
// src/hid_core/hidbus/ringcon.cpp, which is GPL. No code is taken from it; this file is written from the protocol
// it describes, as AGENTS.md "Reusing code" requires.
//
// RFA_RINGCON=0 empties the rail again, which is what a console with nothing plugged in reports, and
// RFA_RINGCON_LOG=1 logs every command with the reply it got, so a command this file does not know shows itself.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "input.h"
#include "input_map.h"
#include "joycon.h"
#include "platform/platform.h"

#define R_MAKE(module, desc) ((uint32_t)(module) | (uint32_t)(desc) << 9)
#define HIDBUS_R_NO_DEVICE R_MAKE(11, 1)

// What the ring answers to. The word the game sends is one of these; everything else gets the refusal reply, as on
// the device.
enum {
    RC_GET_FIRMWARE = 0x00020000,
    RC_READ_ID = 0x00020100,
    RC_C20105 = 0x00020105,
    RC_READ_UNK_CAL = 0x00020504,
    RC_READ_FACTORY_CAL = 0x00020A04,
    RC_READ_USER_CAL = 0x00021A04,
    RC_READ_REP_COUNT = 0x00023104,
    RC_READ_TOTAL_PUSH = 0x00023204,
    RC_RESET_REP_COUNT = 0x04013104,
    RC_SAVE_CAL_DATA = 0x10011A04,
};

// The first word of every reply says whether the rest is good: 0 valid, 1 a bad checksum, which is how the device
// refuses a command it does not know.
#define RC_VALID 0u
#define RC_BAD_CRC 1u

// The sensor, in the raw units the game calibrates in: at rest the ring reads idle, a full squeeze and a full pull
// move it one range either way, and the factory window is the idle reading plus or minus the deadzone.
#define RC_IDLE 2280
#define RC_DEADZONE 120
#define RC_RANGE 2500

#define RC_DEVICE_ID 0x20   // the Ring-Con among the devices that can sit on a rail

// nn::hidbus::BusHandle: which pad's rail a handle names. The game keeps it and hands it back by const reference;
// only this file reads the fields, so they have to be consistent and nothing more.
typedef struct {
    uint32_t pad;
    uint8_t internal_index;
    uint8_t player;
    uint8_t bus_type;
    uint8_t valid;
} BusHandle;

// nn::hidbus::JoyPollingReceivedData: the bytes the Joy-Con last had from the device, how many, and a counter that
// tells a fresh sample from one the game has already seen.
typedef struct {
    uint8_t data[0x30];
    uint64_t size;
    uint64_t sampling_number;
} JoyPollingReceivedData;

static int rc_on = 1;         // RFA_RINGCON: a ring is on the rail
static int rc_pass = 1;       // RFA_RINGCON_PASSTHROUGH: a real ring answers the game's commands itself
static int rc_logging;        // RFA_RINGCON_LOG
static int rc_enabled;        // EnableExternalDevice(true)
static int rc_polling;        // EnableJoyPollingReceiveMode
static uint64_t rc_sample;    // sampling_number, one up per reading
static uint8_t rc_reps;       // the counters the ring keeps for the game
static uint8_t rc_pushes;

// The ring's own calibration: the squeeze extreme, the pull extreme and the resting reading, each with the CRC-8 of
// its two bytes stored beside it. A new Ring-Con holds 0xcafe in all three, which the SDK reads as "not calibrated"
// (main+0x1586b30) and the game answers with its setup's zero-point step, "Place the Ring-Con on a flat surface"
// (State::cPreZeroCorrect, main+0xf9cc0, entered only then: main+0x10cd10). The game writes the result back with
// SaveCalData; the ring keeps it, and so does this file, in <profile>/ringcon.bin, so later starts skip the step as
// they do with a calibrated ring.
#define RC_UNCALIBRATED 0xcafe
static struct {
    int16_t value;
    uint16_t crc;
} rc_user_cal[3];

// The checksum over the counter replies: CRC-8 with polynomial 0x8d, high bit first, no initial value and no final
// inversion.
static uint8_t rc_crc(const uint8_t *p, unsigned n) {
    uint8_t crc = 0;
    for (unsigned i = 0; i < n; i++)
        for (unsigned mask = 0x80; mask; mask >>= 1) {
            int bit = (crc & 0x80) != 0;
            if (p[i] & mask) bit = !bit;
            crc = (uint8_t)(crc << 1);
            if (bit) crc ^= 0x8d;
        }
    return crc;
}

static void rc_cal_path(char *out, size_t cap) { snprintf(out, cap, "%s/ringcon.bin", rt_config()->profile); }

// The calibration this ring was given in an earlier run, or a new ring's.
static void rc_cal_load(void) {
    for (int i = 0; i < 3; i++) {
        uint8_t b[2] = {RC_UNCALIBRATED & 0xff, RC_UNCALIBRATED >> 8};
        rc_user_cal[i].value = (int16_t)RC_UNCALIBRATED;
        rc_user_cal[i].crc = rc_crc(b, 2);
    }
    char path[1100];
    rc_cal_path(path, sizeof path);
    PlatFile *f = plat_file_open(path);
    if (!f) {
        rt_log("ringcon: a new ring, not calibrated yet (%s holds none)", path);
        return;
    }
    __typeof__(rc_user_cal) cal;
    int ok = plat_file_pread(f, cal, sizeof cal, 0) == (int64_t)sizeof cal;
    plat_file_close(f);
    for (int i = 0; ok && i < 3; i++) {
        uint8_t b[2] = {(uint8_t)cal[i].value, (uint8_t)((uint16_t)cal[i].value >> 8)};
        ok = (cal[i].crc & 0xff) == rc_crc(b, 2);
    }
    if (!ok) {
        rt_log("ringcon: %s is not a calibration; the ring starts uncalibrated", path);
        return;
    }
    memcpy(rc_user_cal, cal, sizeof cal);
    rt_log("ringcon: calibration from %s: squeeze %d, pull %d, rest %d", path, cal[0].value, cal[1].value, cal[2].value);
}

// SaveCalData: what the game sends is what later reads return, in this run and the next.
static void rc_cal_save(const uint8_t *data) {
    memcpy(rc_user_cal, data, sizeof rc_user_cal);
    char path[1100];
    rc_cal_path(path, sizeof path);
    int err = 0;
    PlatFile *f = plat_fs_open(path, 1, &err);
    if (!f) f = plat_fs_create(path, &err);
    int ok = f && plat_file_pwrite(f, rc_user_cal, sizeof rc_user_cal, 0) == (int64_t)sizeof rc_user_cal &&
             plat_file_set_size(f, sizeof rc_user_cal) == 0;
    if (f) plat_file_close(f);
    rt_log("ringcon: the game calibrated the ring: squeeze %d, pull %d, rest %d%s%s", rc_user_cal[0].value,
           rc_user_cal[1].value, rc_user_cal[2].value, ok ? "; kept in " : "; could not write ", path);
}

// A ring is on the rail: the emulated one, unless a native right Joy-Con says its rail is empty.
static int rc_present(void) { return rc_on && joycon_ring_state() != JOYCON_RING_ABSENT; }

// The handle names the Ring-Con's controller: the right Joy-Con, which the game makes controller 0 (0x20 when
// handheld). The game opens the bus on every Joy-Con it tracks, the leg strap's (controller 1) too, and a readable
// ring on that one tells it the controller is not the leg strap's: its Attachment Guide (main+0xfca50) holds the leg
// step while main+0x10d040 finds a ring there. Every other controller's rail is empty, as on the console.
static int rc_ring_handle(const BusHandle *h) { return h && (h->pad == 0 || h->pad == 0x20); }
static int rc_present_on(const BusHandle *h) { return rc_present() && rc_ring_handle(h); }

// How hard the player is working the ring, -1 for a full pull to 1 for a full squeeze: the real ring's flex when there
// is one, else ZR squeezes and ZL pulls. RFA_RINGCON_FORCE holds it at a fixed value instead, which is how a script
// exercises the ring.
static float rc_force(void) {
    const char *fixed = cfg_get("RFA_RINGCON_FORCE");
    if (fixed && *fixed) return (float)atof(fixed);
    if (joycon_ring_state() == JOYCON_RING_ON) return joycon_ring_force();
    uint64_t b = input_buttons_last();
    float f = 0;
    if (b & (1ull << B_ZR)) f += 1;
    if (b & (1ull << B_ZL)) f -= 1;
    return f;
}

// The eight bytes the ring sends while polling: the same "is this good" word, then the reading as a signed 16-bit
// value in the raw units the calibration is in.
// A real ring answers the game itself (joycon_ring_command): its calibration and its readings are its own.
static int rc_real(void) { return rc_pass && joycon_ring_state() == JOYCON_RING_ON; }

static void rc_sensor(uint8_t out[8]) {
    const char *fixed = cfg_get("RFA_RINGCON_FORCE");
    int32_t v = rc_real() && !(fixed && *fixed) ? joycon_ring_raw() : (int32_t)(rc_force() * RC_RANGE) + RC_IDLE;
    uint32_t status = RC_VALID;
    int16_t value = (int16_t)v;
    memset(out, 0, 8);
    memcpy(out, &status, 4);
    memcpy(out + 4, &value, 2);
}

// Every command word seen once, with what it got, so an unknown one is a line in the log rather than a silent
// refusal the game turns into "no Ring-Con".
static void rc_seen(uint32_t cmd, const char *what) {
    static uint32_t seen[32];
    static unsigned n;
    for (unsigned i = 0; i < n; i++)
        if (seen[i] == cmd) return;
    if (n < 32) seen[n++] = cmd;
    rt_log("ringcon: command %#010x -> %s", cmd, what);
}

// Every hidbus call in the order the game makes it, the first 120 of them, so what the game does after the handshake
// (and what it stops doing) is in the log. The polled reads come by the hundred, so only the first and every 600th
// are written. RFA_RINGCON_LOG=1.
static void rc_trace(const char *call, const char *detail) {
    static unsigned n, reads;
    if (!rc_logging) return;
    if (call[0] == 'p') {   // a polled read
        if (reads++ % 600) return;
        rt_log("ringcon: #%u polled read %u (flex %d)", n, reads, (int)(rc_force() * RC_RANGE) + RC_IDLE);
        return;
    }
    if (n++ < 120) rt_log("ringcon: #%u %s %s", n, call, detail);
}

// Build the reply to a command. Returns its length, or 0 for a command the ring does not know, which gets the
// refusal reply instead.
static unsigned rc_reply(uint32_t cmd, uint8_t *out, unsigned cap) {
    uint8_t buf[0x14];
    unsigned n = 0;
    uint32_t status = RC_VALID;
    memset(buf, 0, sizeof buf);
    memcpy(buf, &status, 4);
    switch (cmd) {
    case RC_GET_FIRMWARE:   // the version a shipped ring reports, as a sub and a main byte
        buf[4] = 0x00, buf[5] = 0x2c;
        n = 8;
        break;
    case RC_READ_ID: {
        static const uint16_t id[6] = {8, 41, 22294, 19777, 13621, 8245};
        memcpy(buf + 4, id, sizeof id);
        n = 16;
        break;
    }
    case RC_C20105:
        buf[4] = 1;
        n = 8;
        break;
    case RC_READ_UNK_CAL:
        n = 8;
        break;
    case RC_READ_FACTORY_CAL: {
        // The window the ring was measured in at the factory: the squeeze and pull extremes, then the band around
        // the resting reading the game treats as the ring not being worked.
        const int32_t cal[4] = {RC_IDLE + RC_RANGE + RC_DEADZONE, RC_IDLE - RC_RANGE - RC_DEADZONE,
                                RC_IDLE - RC_DEADZONE, RC_IDLE + RC_DEADZONE};
        memcpy(buf + 4, cal, sizeof cal);
        n = 0x14;
        break;
    }
    case RC_READ_USER_CAL:
        memcpy(buf + 4, rc_user_cal, sizeof rc_user_cal);
        n = 0x14;
        break;
    case RC_RESET_REP_COUNT:
        rc_reps = 0;
        /* fall through: the reply is the count, now zero */
    case RC_READ_REP_COUNT:
    case RC_READ_TOTAL_PUSH: {
        uint8_t d[4] = {cmd == RC_READ_TOTAL_PUSH ? rc_pushes : rc_reps, 0, 0, 0};
        memcpy(buf + 4, d, 3);
        buf[7] = rc_crc(d, 4);
        n = 8;
        break;
    }
    case RC_SAVE_CAL_DATA:
        n = 4;   // the status alone; what the game sent was taken in ov_rc_send_receive
        break;
    default:
        return 0;
    }
    if (n > cap) n = cap;
    memcpy(out, buf, n);
    return n;
}

// ---- the nn::hidbus entry points

// bool GetBusHandle(BusHandle *out, const uint32_t &npad_id, BusType type): the one call of the set that answers with
// a bool rather than a Result (the game tests bit 0 of w0 right after it, main+0x10d3d8), true when the pad has a
// rail to talk to. Answering with a Result's 0 reads as "no bus" and sends the game round again forever.
static void ov_rc_get_handle(Cpu *c) {
    BusHandle *out = arg_p(c, 0);
    const uint32_t *npad = arg_p(c, 1);
    uint32_t type = (uint32_t)arg_x(c, 2);
    if (!out || !rc_on) {
        if (out) memset(out, 0, sizeof *out);
        ret_x(c, 0);
        return;
    }
    out->pad = npad ? *npad : 0;
    out->internal_index = 0;
    out->player = (uint8_t)(npad ? *npad : 0);
    out->bus_type = (uint8_t)type;
    out->valid = 1;
    rc_trace("GetBusHandle", out->pad ? "pad != 0" : "pad 0");
    ret_x(c, 1);
}

static void ov_rc_initialize(Cpu *c) {
    rc_trace("Initialize", "");
    ret_x(c, rc_on ? 0 : HIDBUS_R_NO_DEVICE);
}

// Result EnableExternalDevice(bool enable, uint32_t device_id, const BusHandle &)
static void ov_rc_enable_device(Cpu *c) {
    int on = (int)(arg_x(c, 0) & 1);
    uint32_t id = (uint32_t)arg_x(c, 1);
    if (!rc_ring_handle(arg_p(c, 2))) {   // another controller's rail: nothing on it
        ret_x(c, HIDBUS_R_NO_DEVICE);
        return;
    }
    if (!rc_present()) {
        static volatile int32_t told;
        if (rc_on && !plat_xchg32(&told, 1)) rt_log("ringcon: the right Joy-Con has no Ring-Con on its rail");
        ret_x(c, HIDBUS_R_NO_DEVICE);
        return;
    }
    rc_enabled = on;
    rc_trace(on ? "EnableExternalDevice(on)" : "EnableExternalDevice(off)", id == RC_DEVICE_ID ? "id 0x20" : "other id");
    ret_x(c, 0);
}

static void ov_rc_finalize(Cpu *c) {
    rc_trace("Finalize", "");
    if (rc_ring_handle(arg_p(c, 0))) rc_enabled = rc_polling = 0;
    ret_x(c, 0);
}

// Result SendAndReceive(size_t *out_size, void *out, size_t out_cap, const BusHandle &, const void *in,
//                       size_t in_size): the command is the first word of `in`, its reply goes to `out`.
static void ov_rc_send_receive(Cpu *c) {
    uint64_t *out_size = arg_p(c, 0);
    uint8_t *out = arg_p(c, 1);
    uint64_t cap = arg_x(c, 2);
    const uint8_t *in = arg_p(c, 4);
    uint64_t in_size = arg_x(c, 5);
    if (!rc_present_on(arg_p(c, 3)) || !in || in_size < 4 || !out) {
        ret_x(c, HIDBUS_R_NO_DEVICE);
        return;
    }
    uint32_t cmd;
    memcpy(&cmd, in, 4);
    {
        char d[200];
        int k = snprintf(d, sizeof d, "command %#010x (%llu bytes in:", cmd, (unsigned long long)in_size);
        for (uint64_t i = 0; i < in_size && i < 40 && k < (int)sizeof d - 5; i++) k += snprintf(d + k, sizeof d - k, " %02x", in[i]);
        snprintf(d + k, sizeof d - k, ")");
        rc_trace("SendAndReceive", d);
    }
    // A real ring: the command goes to it and its reply comes back as it is, the refusal when it gives none.
    if (rc_real()) {
        uint8_t reply[64];
        int got = joycon_ring_command(in, (int)(in_size < 32 ? in_size : 32), reply, sizeof reply);
        unsigned n = got > 0 ? (unsigned)got : 8;
        if (n > cap) n = (unsigned)cap;
        if (got > 0) memcpy(out, reply, n);
        else {
            uint32_t bad = RC_BAD_CRC;
            memset(out, 0, n);
            memcpy(out, &bad, n < 4 ? n : 4);
        }
        rc_seen(cmd, got > 0 ? "answered by the real ring" : "no answer from the real ring");
        if (out_size) *out_size = n;
        ret_x(c, 0);
        return;
    }
    // The game saves its calibration back to the ring: keep what it sends, so the next read returns it.
    if (cmd == RC_SAVE_CAL_DATA && in_size >= 4 + sizeof rc_user_cal) rc_cal_save(in + 4);
    unsigned room = (unsigned)(cap < 0x14 ? cap : 0x14);
    unsigned n = rc_reply(cmd, out, room);
    if (!n) {
        uint32_t bad = RC_BAD_CRC;   // the refusal a real ring gives a command it does not know
        n = cap < 8 ? (unsigned)cap : 8;
        memset(out, 0, n);
        memcpy(out, &bad, n < 4 ? n : 4);
        rc_seen(cmd, "not a command the ring knows");
    } else if (rc_logging) {
        rc_seen(cmd, "answered");
    }
    if (out_size) *out_size = n;
    ret_x(c, 0);
}

// Result EnableJoyPollingReceiveMode(const BusHandle &, const void *in, size_t in_size, void *out, size_t out_size,
//                                    JoyPollingMode)
static void ov_rc_enable_polling(Cpu *c) {
    if (!rc_present_on(arg_p(c, 0))) {
        ret_x(c, HIDBUS_R_NO_DEVICE);
        return;
    }
    rc_polling = 1;
    {
        // The mode and the configuration the game hands the Joy-Con for the device, in full.
        const uint8_t *in = arg_p(c, 1);
        uint64_t n = arg_x(c, 2);
        char d[400];
        int k = snprintf(d, sizeof d, "mode %u, %llu bytes:", (unsigned)arg_x(c, 5), (unsigned long long)n);
        for (uint64_t i = 0; in && i < n && i < 64 && k < (int)sizeof d - 4; i++) k += snprintf(d + k, sizeof d - k, " %02x", in[i]);
        rc_trace("EnableJoyPollingReceiveMode", d);
    }
    ret_x(c, 0);
}

static void ov_rc_disable_polling(Cpu *c) {
    rc_trace("DisableJoyPollingReceiveMode", "");
    if (rc_ring_handle(arg_p(c, 0))) rc_polling = 0;
    ret_x(c, 0);
}

// Result GetJoyPollingReceivedData(JoyPollingReceivedData *out, const BusHandle &), and the overload that fills an
// array of them with the readings since the last call. The ring is sampled here: the game reads it once a frame.
static void rc_fill(JoyPollingReceivedData *d) {
    // The first reading says what the game had set up before taking it: a ring that answers without the device
    // enabled or the polling mode on would mean the handshake above is not the one the game follows.
    if (!rc_sample)
        rt_log("ringcon: first reading (external device %s, polling mode %s)", rc_enabled ? "on" : "off",
               rc_polling ? "on" : "off");
    memset(d, 0, sizeof *d);
    rc_sensor(d->data);
    d->size = 8;
    d->sampling_number = ++rc_sample;
}

static void ov_rc_polled_one(Cpu *c) {
    JoyPollingReceivedData *out = arg_p(c, 0);
    if (!rc_present_on(arg_p(c, 1)) || !out) {
        ret_x(c, HIDBUS_R_NO_DEVICE);
        return;
    }
    rc_trace("polled", "");
    rc_fill(out);
    ret_x(c, 0);
}

static void ov_rc_polled_many(Cpu *c) {
    JoyPollingReceivedData *out = arg_p(c, 0);
    int n = (int)arg_x(c, 1);
    if (!rc_present_on(arg_p(c, 2)) || !out || n <= 0) {
        ret_x(c, HIDBUS_R_NO_DEVICE);
        return;
    }
    rc_trace("polled", "");
    if (n > 0xb) n = 0xb;   // the device keeps eleven readings; asking for more gets what there is
    for (int i = 0; i < n; i++) rc_fill(&out[i]);
    ret_x(c, 0);
}

void ringcon_init(void) {
    rc_on = rt_knob("RINGCON", "1");
    rc_logging = rt_knob("RINGCON_LOG", "0");
    rc_pass = rt_knob("RINGCON_PASSTHROUGH", "1");
    rc_cal_load();
    rt_log("ringcon: %s", !rc_on ? "the rail is empty (RFA_RINGCON=0)"
                          : joycon_enabled() ? "a real Ring-Con on a native right Joy-Con, else an emulated one"
                                             : "an emulated ring is on the right Joy-Con's rail");
}

HOST_OVERRIDE("_ZN2nn6hidbus12GetBusHandleEPNS0_9BusHandleERKjNS0_7BusTypeE", ov_rc_get_handle);
HOST_OVERRIDE("_ZN2nn6hidbus10InitializeERKNS0_9BusHandleE", ov_rc_initialize);
HOST_OVERRIDE("_ZN2nn6hidbus8FinalizeERKNS0_9BusHandleE", ov_rc_finalize);
HOST_OVERRIDE("_ZN2nn6hidbus20EnableExternalDeviceEbjRKNS0_9BusHandleE", ov_rc_enable_device);
HOST_OVERRIDE("_ZN2nn6hidbus14SendAndReceiveEPmPvmRKNS0_9BusHandleEPKvm", ov_rc_send_receive);
HOST_OVERRIDE("_ZN2nn6hidbus27EnableJoyPollingReceiveModeERKNS0_9BusHandleEPKvmPvmNS0_14JoyPollingModeE",
              ov_rc_enable_polling);
HOST_OVERRIDE("_ZN2nn6hidbus28DisableJoyPollingReceiveModeERKNS0_9BusHandleE", ov_rc_disable_polling);
HOST_OVERRIDE("_ZN2nn6hidbus25GetJoyPollingReceivedDataEPNS0_22JoyPollingReceivedDataERKNS0_9BusHandleE",
              ov_rc_polled_one);
HOST_OVERRIDE("_ZN2nn6hidbus25GetJoyPollingReceivedDataEPNS0_22JoyPollingReceivedDataEiRKNS0_9BusHandleE",
              ov_rc_polled_many);
