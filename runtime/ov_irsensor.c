// nn::irsensor for Ring Fit Adventure's heart-rate measurement, from the right Joy-Con's IR camera (joycon.c).
//
// The game measures the pulse with a thumb on the camera. It starts the camera with RunHandAnalysis (silhouette mode)
// and reads the hand-analysis MCU program's raw output with GetTeraPluginProcessorStates: states of 0x140 bytes, a
// sampling number first and a 300-byte packet at +0x14. Its own copy of Nintendo's decoder
// (nerd_gillette_internal::otete::jaimev2, in sdk) reads each packet: a 2-bit mode, which must be 1; an 18-bit
// intensity; three 1-bit flags, a hand, a shape and a full-frame shape, of which it keeps only packets with the last
// one alone; then the full-frame shape: a 29-bit shape header, the newest sample's time (32 bits, in ticks), the tick
// (13 bits, in units of 100 us), a measurement id (32 bits) and up to 64 samples (8-bit count), each a 3-bit step in
// ticks back from the one before it and a 19-bit value. Bits fill each byte from bit 0 up, and a field's first bit is
// its most significant. The heart-rate code (main+0x1566390) turns each sample into a time in microseconds (main's
// 6e7 / period gives beats a minute), negates the value (blood in the thumb darkens it) and restarts the measurement
// when the id changes. The layout was read off the decoders by running them on test bits, and packets built this way
// decode to the values written (build-time check, not part of the runtime).
//
// The Joy-Con's own hand-analysis mode is not documented, so the camera runs in its image mode instead
// (joycon.c, 20x15 frames at about 30 a second) and each frame's brightness, the sum of its pixels, is one sample.
// RFA_IR=0 reports no camera and the game skips the measurement, as it does on a console without one.
#include <stdint.h>
#include <string.h>

#include "host.h"
#include "joycon.h"
#include "platform/platform.h"

#define R(module, desc) ((uint32_t)(module) | (uint32_t)(desc) << 9)
#define IRSENSOR_R_UNCONNECTED R(205, 110)

enum { IR_CAMERA_AVAILABLE = 0, IR_CAMERA_UNCONNECTED = 2 };   // nn::irsensor::IrCameraStatus
enum { STATE_SIZE = 0x140, STATE_DATA = 0x14, PACKET_SIZE = 0x12c, MAX_SAMPLES = 64, MAX_STEP = 7 };
// A tick of 5 ms (50 units of 100 us): frames come about 33 ms apart, within the 3-bit step's 7 ticks.
#define TICK_UNIT 50u
#define TICK_NS 5000000ull

static PlatMutex lock = PLAT_MUTEX_INIT;
static int running;              // between RunHandAnalysis and StopImageProcessor
static uint64_t last_seq;        // the newest camera frame already sent
static uint64_t base_ns;         // the measurement's start: tick 0
static uint32_t session;         // the measurement id in every packet of one measurement
static int64_t sampling;         // the states' sampling numbers, up by one per state
static uint32_t last_tick;       // the newest sample's tick sent so far: later ones come after it
static unsigned sent, logged;

typedef struct {
    uint8_t *buf;
    unsigned pos;
} Bits;

static void put(Bits *b, uint32_t v, unsigned n) {
    for (unsigned i = 0; i < n; i++, b->pos++)
        if (v >> (n - 1 - i) & 1) b->buf[b->pos >> 3] |= (uint8_t)(1u << (b->pos & 7));
}

// One packet from frames f[0..n-1] (oldest first): their samples newest first, each with the ticks back to the one
// before it. A gap wider than a step's 7 ticks gets in-between samples of the older value. Ticks rise strictly, also
// across packets: two frames in one tick are a tick apart. Returns the number of samples written.
static int build_packet(uint8_t out[PACKET_SIZE], const JoyconIrSample *f, int n) {
    uint32_t tick[MAX_SAMPLES], val[MAX_SAMPLES];
    uint32_t e_step[MAX_SAMPLES], e_val[MAX_SAMPLES];
    if (n > MAX_SAMPLES) f += n - MAX_SAMPLES, n = MAX_SAMPLES;
    uint32_t prev = last_tick;
    for (int i = 0; i < n; i++) {
        uint32_t t = f[i].t_ns > base_ns ? (uint32_t)((f[i].t_ns - base_ns) / TICK_NS) : 0;
        tick[i] = t > prev ? t : prev + 1;
        prev = tick[i];
        val[i] = f[i].value > 0x7ffff ? 0x7ffff : f[i].value;
    }
    int m = 0;
    for (int i = n - 1; i >= 0 && m < MAX_SAMPLES; i--) {
        uint32_t gap = i == n - 1 ? 0 : tick[i + 1] - tick[i];
        while (gap > MAX_STEP && m < MAX_SAMPLES) {
            e_step[m] = MAX_STEP, e_val[m] = val[i];
            m++, gap -= MAX_STEP;
        }
        if (m >= MAX_SAMPLES) break;
        e_step[m] = gap, e_val[m] = val[i];
        m++;
    }
    memset(out, 0, PACKET_SIZE);
    Bits b = {out, 0};
    put(&b, 1, 2);                  // mode 1
    put(&b, 0, 18);                 // intensity (not read for the heart rate)
    put(&b, 0, 1);                  // no hand
    put(&b, 0, 1);                  // no shape
    put(&b, 1, 1);                  // a full-frame shape
    put(&b, 0, 29);                 // its shape header
    put(&b, tick[n - 1], 32);       // the newest sample's time
    put(&b, TICK_UNIT, 13);
    put(&b, session, 32);
    put(&b, (uint32_t)m, 8);
    for (int k = 0; k < m; k++) {
        put(&b, e_step[k], 3);
        put(&b, e_val[k], 19);
    }
    last_tick = tick[n - 1];
    return m;
}

// ---- the entry points

// IrCameraHandle GetIrCameraHandle(const NpadIdType &id): {u8 player number, u8 device type, u8 reserved[2]} returned
// by value. Ring Fit Adventure asks for the Ring-Con Joy-Con's camera.
static void ov_ir_handle(Cpu *c) {
    const uint32_t *id = arg_p(c, 0);
    ret_x(c, id ? (*id & 0xffu) : 0);
}

// int detail::GetIrCameraHandlePlayerNumber(const IrCameraHandle &): its first byte
static void ov_ir_player(Cpu *c) {
    const uint8_t *h = arg_p(c, 0);
    ret_x(c, h ? h[0] : 0);
}

static void ov_ir_none(Cpu *c) { (void)c; }

// IrCameraStatus GetIrCameraStatus(const IrCameraHandle &)
static void ov_ir_status(Cpu *c) { ret_x(c, joycon_ir_available() ? IR_CAMERA_AVAILABLE : IR_CAMERA_UNCONNECTED); }

// Result CheckFirmwareUpdateNecessity(bool *out, const IrCameraHandle &): never needed
static void ov_ir_fw_check(Cpu *c) {
    uint8_t *out = arg_p(c, 0);
    if (out) *out = 0;
    ret_x(c, 0);
}

// Result RunHandAnalysis(const IrCameraHandle &, const HandAnalysisConfig &): a measurement starts.
static void ov_ir_run(Cpu *c) {
    if (!joycon_ir_available()) {
        ret_x(c, IRSENSOR_R_UNCONNECTED);
        return;
    }
    uint64_t now = kern_now_ns();
    plat_mutex_lock(&lock);
    running = 1;
    last_seq = joycon_ir_latest();   // frames from an earlier measurement are not this one's
    base_ns = now;
    session = (uint32_t)(now >> 10) | 1;
    last_tick = 0;
    sent = logged = 0;
    plat_mutex_unlock(&lock);
    joycon_ir_run(1);
    rt_log("irsensor: the game starts a heart-rate measurement");
    ret_x(c, 0);
}

// Result StopImageProcessor(const IrCameraHandle &)
static void ov_ir_stop(Cpu *c) {
    plat_mutex_lock(&lock);
    int was = running;
    running = 0;
    plat_mutex_unlock(&lock);
    if (was) {
        joycon_ir_run(0);
        rt_log("irsensor: the measurement ended after %u samples", sent);
    }
    ret_x(c, 0);
}

// Result GetTeraPluginProcessorStates(TeraPluginProcessorState *out, int *count, int max, int64_t infSamplingNumber,
//                                     uint32_t prefixData, int prefixBitCount, const IrCameraHandle &): the frames
// since the last call, one packet of up to 64 samples per state.
static void ov_ir_states(Cpu *c) {
    uint8_t *out = arg_p(c, 0);
    int32_t *count = arg_p(c, 1);
    int max = (int)arg_x(c, 2);
    if (count) *count = 0;
    if (!joycon_ir_available()) {
        ret_x(c, IRSENSOR_R_UNCONNECTED);
        return;
    }
    JoyconIrSample f[MAX_SAMPLES * 4];
    plat_mutex_lock(&lock);
    int states = 0;
    if (running && out && max > 0) {
        int n = joycon_ir_samples(last_seq, f, (int)(sizeof f / sizeof *f));
        for (int at = 0; at < n && states < max; at += MAX_SAMPLES) {
            int k = n - at < MAX_SAMPLES ? n - at : MAX_SAMPLES;
            uint8_t *s = out + (size_t)states * STATE_SIZE;
            memset(s, 0, STATE_SIZE);
            int64_t num = ++sampling;
            memcpy(s, &num, sizeof num);
            build_packet(s + STATE_DATA, f + at, k);
            last_seq = f[at + k - 1].seq;
            sent += (unsigned)k;
            states++;
        }
        if (sent && sent / 300 != logged) {   // about every ten seconds of frames
            logged = sent / 300;
            rt_log("irsensor: %u samples sent, the newest brightness %u", sent, n ? f[n - 1].value : 0);
        }
    }
    plat_mutex_unlock(&lock);
    if (count) *count = states;
    ret_x(c, 0);
}

HOST_OVERRIDE("_ZN2nn8irsensor17GetIrCameraHandleERKj", ov_ir_handle);
HOST_OVERRIDE("_ZN2nn8irsensor6detail29GetIrCameraHandlePlayerNumberERKNS0_14IrCameraHandleE", ov_ir_player);
HOST_OVERRIDE("_ZN2nn8irsensor10InitializeERKNS0_14IrCameraHandleE", ov_ir_none);
HOST_OVERRIDE("_ZN2nn8irsensor8FinalizeERKNS0_14IrCameraHandleE", ov_ir_none);
HOST_OVERRIDE("_ZN2nn8irsensor17GetIrCameraStatusERKNS0_14IrCameraHandleE", ov_ir_status);
HOST_OVERRIDE("_ZN2nn8irsensor28CheckFirmwareUpdateNecessityEPbRKNS0_14IrCameraHandleE", ov_ir_fw_check);
HOST_OVERRIDE("_ZN2nn8irsensor15RunHandAnalysisERKNS0_14IrCameraHandleERKNS0_18HandAnalysisConfigE", ov_ir_run);
HOST_OVERRIDE("_ZN2nn8irsensor18StopImageProcessorERKNS0_14IrCameraHandleE", ov_ir_stop);
HOST_OVERRIDE("_ZN2nn8irsensor28GetTeraPluginProcessorStatesEPNS0_24TeraPluginProcessorStateEPiiljiRKNS0_"
              "14IrCameraHandleE", ov_ir_states);
