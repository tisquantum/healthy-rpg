// Game resolution: the size the game composes its frame in (its output: canvas, UI and swapchain) and the size of its
// 3D scene, above the shipped 1920x1080 and 1600x900. The game does the rendering itself, as with the community
// resolution mods (UltraCam, Visual Fixes): the patch sets output and scene (recomp/patches-v121.txt,
// patches-v143.txt; MacNativeGames games/totk/runtime/game_patches.c and game_patches_v143.c, MIT, Copyright (c) 2026
// MacNativeGames contributors) make the game read both sizes from the patch page, and the texture heap that holds the
// output- and scene-sized render targets grows with them.
//
// Settings, read at start: RFA_OUTPUT_RES = <w>x<h> (default 1920x1080, the game's own), RFA_RENDER_SCALE = the
// scene's size relative to the output: "game" (default, 5/6, the game's 1600x900 at 1080p) or a percentage; above 100
// the game supersamples its scene, which smooths edges (anti-aliasing) at the cost of GPU time. The game's own final
// pass (FSR 1 EASU) scales the scene to the output; the present scales the output to the window (vk_fsr.c).
//
// Patch page: +16 the scene size {w, h} as floats, +32 the output size and +48 the swapchain size as {w, h} in one
// 64-bit word, +40 the renderer (1.2.1) or display configuration (1.4.3) the patched code stores there.
// +56 the camera's aspect ratio as a float when the output is not 16:9 (set aspect), +60 the field-of-view factor
// (set fov, res_fov_live).
// 1.4.3 scales the scene it reads by canvas width / the console mode's base width, 1920 docked and 1280 handheld (a
// 2560x1440 output renders its 1600x900 scene at 2128x1200 docked; MacNativeGames measured the same), so its page holds
// the wanted size divided by that factor (scene_scale) and the game's 5/6 needs no scene patch. 1.2.1 renders the size
// it reads (1600x900 on a 2560x1440 output): its page holds the wanted size, and the scene set is on whenever the
// output differs from 1920x1080.
//
// Heap: agl's DynamicTextureAllocator is one fixed heap, "DynamicTextureAllocatorMem" in
// System/HeapSize/Product.Nin_NX_NVN.HeapDef.byml.zs (113664 KiB, carved from "Graphics", 201728 KiB). At 2560x1440
// the shipped size runs out at the title screen. Both heaps grow by the same amount: the shipped size times the output's
// pixel ratio above 1920x1080 plus the scene's above 1600x900 (MacNativeGames' measurement: a 3440x1440 canvas with a
// 4620x1935 scene crashed at +258 MiB and loaded at +400 MiB; this formula gives +750 MiB there). romfs.c serves the
// rewritten table (res_heapdef_build) in place of the original; memory.c adds the amount to the application pool, so
// no other heap shrinks. Without the rewritten table (a RomFS that lacks it, a format this code does not know) the
// patch sets stay off and the game keeps its own sizes.
#ifndef _WIN32
#include <dirent.h>
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zstd.h>

#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "mods.h"
#include "ov.h"
#include "platform/platform.h"

#define BASE_W 1920
#define BASE_H 1080
#define SCENE_W 1600
#define SCENE_H 900
#define DTA_KIB 113664u      // DynamicTextureAllocatorMem, shipped
#define TEX_HEAP_KIB 506880u // TextureHeap, shipped (1.2.1 and 1.4.3): what a mod's own HeapDef is measured against
#define SCENE_MAX 8192       // per side
#define SCENE_KEEP 4096      // per side: the heap bound shrinks no scene below this (scene_for)
#define DTA_MAX_KIB 2031616u // DynamicTextureAllocatorMem grown at most to 1984 MiB, under 2 GiB (decide)
#define SHADOW_BASE 960      // the sun shadow map's base size (its cascades: a D16 array of 4 layers)

static struct {
    int decided;
    unsigned ow, oh, sw, sh;   // output and scene
    unsigned aw, ah;           // the output RFA_OUTPUT_RES asks for, before shape_fallback
    int scene_set;             // the scene differs from the game's 5/6 of the output
    int heapdef_ok;            // romfs.c serves the grown HeapDef
    int on;                    // res_init switched the patch sets on
    unsigned shadow;           // fixed sun shadow map size (RFA_SHADOW_RES), 0: the game's own
    double dlss_k;             // RFA_DLSS quality/balanced/performance/ultra_performance: the scene's share of the output, else 0
    double base_k;             // the scene's share without a DLSS mode (render_scale, or the game's 5/6)
    unsigned hw, hh;           // the largest scene a DLSS mode change can ask for: the heap is sized for it
    int live;                  // 1.4.3 with DLSS able to run: the DLSS mode can change while the game runs
} R;

// The scene size is decided before the device exists, so NGX cannot be asked yet. NGX loads DLSS from nvngx_dlss.dll
// next to ringfit.exe on Windows, libnvidia-ngx-dlss.so.<version> next to ringfit on Linux (vk_dlaa.c vk_dlaa_init):
// without that file DLSS never runs, and a DLSS mode would leave the game's plain scaling at 50..67 % of the output.
static int dlss_dll(void) {
#ifdef _WIN32
    char exe[1024], path[1024 + 32];
    if (!plat_exe_path(exe, sizeof exe)) return 1;
    char *last = plat_last_sep(exe);
    if (!last) return 1;
    snprintf(path, sizeof path, "%.*s/nvngx_dlss.dll", (int)(last - exe), exe);
    return plat_file_exists(path);
#else
    char exe[1024];
    if (!plat_exe_path(exe, sizeof exe)) return 1;
    char *last = plat_last_sep(exe);
    if (!last) return 1;
    *last = 0;
    DIR *d = opendir(exe);
    if (!d) return 1;
    int found = 0;
    for (struct dirent *e; !found && (e = readdir(d));)
        found = !strncmp(e->d_name, "libnvidia-ngx-dlss.so.", 22);
    closedir(d);
    return found;
#endif
}

int res_dlss_dll(void) {
    static int dll = -1;
    if (dll < 0) dll = dlss_dll();
    return dll;
}

// The engine picked at start can run, as far as is known before the device exists: DLSS needs its DLL (dlss_dll); FSR
// 3.1 is built in (vk_fsr3.cpp). Off: nothing to run.
static int upscaler_ready(void) {
    int e = vk_upscaler_engine();
    return e == UPSCALER_DLSS ? res_dlss_dll() : e == UPSCALER_FSR3;
}

static uint64_t shadow_kib(void);

// The scene size for a share k of the output, within SCENE_MAX a side and within what a texture heap of DTA_MAX_KIB
// holds next to the output and the shadow map (res_heap_extra_kib's growth). 1.2.1 already misplaced textures in a
// pool past 2 GiB, where a signed 32-bit offset turns negative (recomp/patches-v121.txt, set pooloff); larger heaps
// have not been run. The heap bound never takes the scene below 4096 a side, the size earlier builds gave: an output
// near 8K grows the heap past 2 GiB for its own targets, and its scene stays what it was. Needs R.shadow. 1 when the
// scene was made smaller than k asks.
static int scene_for(double k, unsigned *w, unsigned *h) {
    double sw = R.ow * k, sh = R.oh * k;
    double fit = fmin(1.0, fmin(SCENE_MAX / sw, SCENE_MAX / sh));
    double keep = fmin(1.0, fmin(SCENE_KEEP / sw, SCENE_KEEP / sh));
    double room = (double)(DTA_MAX_KIB - shadow_kib()) / DTA_KIB - 1.0 -
                  fmax(0.0, (double)R.ow * R.oh / (BASE_W * BASE_H) - 1.0);
    double most = (1.0 + fmax(0.0, room)) * SCENE_W * SCENE_H;   // scene pixels that fit
    if (sw * sh * fit * fit > most) fit = fmax(keep, sqrt(most / (sw * sh)));
    *w = (unsigned)(sw * fit + 0.5);
    *h = (unsigned)(sh * fit + 0.5);
    return fit < 1.0;
}

// The scene's share of the output for a RFA_DLSS mode; 0 for dlaa (the scene keeps base_k), while DLSS/DLAA is off
// (the mode the menu still holds would shrink the scene for the plain upscaler) and where the engine picked at start
// cannot run (upscaler_ready).
static double dlss_share(const char *m) {
    static const struct { const char *name; double k; } dlss[] = {
        {"quality", 2.0 / 3.0}, {"balanced", 0.58}, {"performance", 0.5}, {"ultra_performance", 1.0 / 3.0}};
    static int told;
    if (!vk_upscaler_on()) return 0;
    for (int i = 0; i < (int)(sizeof dlss / sizeof dlss[0]); i++)
        if (!strcmp(m, dlss[i].name)) {
            int ready = upscaler_ready();
            if (!ready && !told++) {
#ifdef _WIN32
                rt_log("resolution: DLSS %s needs nvngx_dlss.dll next to ringfit.exe, which is missing: the scene follows "
                       "render_scale", m);
#else
                rt_log("resolution: DLSS %s needs libnvidia-ngx-dlss.so.<version> next to ringfit, which is missing: the "
                       "scene follows render_scale", m);
#endif
            }
            return ready ? dlss[i].k : 0;
        }
    return 0;
}

// A game resolution that is not 16:9 needs the HUD's layout for its shape (romfs-patches-<w>x<h>, romfs.c
// overlay_init), which the installer makes but a developer build only has after tools/make_romfs_patches.py --aspect.
// Without it the camera would widen while the 16:9 HUD stretched across the picture, so the game draws the largest
// 16:9 size that fits inside the asked one and the camera aspect patch stays off (res_init); gfx_present.c shows the
// picture with bars (present setting aspect). Not when RFA_ROMFS_PATCHES names the overlay itself or the game version
// has no camera aspect patch. RFA_OUTPUT_RES is restart-only (cfg.c, RESTART), so this one decision holds all run.
static void shape_fallback(void) {
    const char *own = cfg_get("RFA_ROMFS_PATCHES");
    unsigned out[2] = {R.ow, R.oh};
    if (own || !res_wants_wide_overlay(out) || romfs_shaped_ready(R.ow, R.oh)) return;
    unsigned h = R.oh, w = R.ow;
    if ((uint64_t)w * 9 <= (uint64_t)h * 16) h = (unsigned)((uint64_t)w * 9 / 16) & ~1u;
    w = (unsigned)((uint64_t)h * 16 / 9) & ~1u;
    rt_log("resolution: no romfs-patches-%ux%u for the HUD at this shape; the game draws %ux%u (16:9) and the present "
           "adds bars. Make the layout with: tools/make_romfs_patches.py --version <v121|v143> --aspect %ux%u --out "
           "build/<version>/romfs-patches-%ux%u", R.ow, R.oh, w, h, R.ow, R.oh, R.ow, R.oh);
    R.ow = w, R.oh = h;
}

static void decide(void) {
    if (R.decided) return;
    R.decided = 1;
    R.ow = R.aw = BASE_W;
    R.oh = R.ah = BASE_H;
    const char *o = cfg_value("RFA_OUTPUT_RES");
    unsigned w = 0, h = 0;
    char tail;
    if (sscanf(o, "%ux%u%c", &w, &h, &tail) == 2 && w >= 1280 && h >= 720 && w <= 7680 && h <= 4320) {
        R.ow = R.aw = w & ~1u;
        R.oh = R.ah = h & ~1u;
        shape_fallback();
    } else {
        rt_log("resolution: RFA_OUTPUT_RES=%s is not <width>x<height> in 1280x720..7680x4320; 1920x1080", o);
    }
    const char *s = cfg_value("RFA_RENDER_SCALE");
    double k = 5.0 / 6.0;
    if (strcmp(s, "game")) {
        char *end;
        double pct = strtod(s, &end);
        if (end != s && !*end && pct >= 25 && pct <= 400) {
            k = pct / 100.0;
            R.scene_set = 1;
        } else {
            rt_log("resolution: RFA_RENDER_SCALE=%s is not game or a percentage 25..400; game", s);
        }
    }
    const char *sr = cfg_value("RFA_SHADOW_RES");
    if (strcmp(sr, "game")) {
        unsigned n = (unsigned)atoi(sr);
        if (n >= 256 && n <= 4096 && !(n & 7)) R.shadow = n;
        else rt_log("resolution: RFA_SHADOW_RES=%s is not game or a size 256..4096 (a multiple of 8); game", sr);
    }
    // A DLSS mode other than dlaa sets the scene size instead. On 1.4.3 with the scene upscaler able to run (DLSS with
    // its DLL there, or FSR 3.1 in the build)
    // the mode can change while the game runs (res_dlss_mode): the scene patch is then always on and the heap is sized
    // for the largest scene the modes ask for. Everyone else keeps the game's own scene size and its dynamic resolution
    // unless render_scale or a DLSS mode asks for another, and a heap sized for that scene alone.
    R.base_k = k;
    R.live = RT_V143 && vk_upscaler_on() && upscaler_ready();
    const char *m = cfg_value("RFA_DLSS");
    R.dlss_k = dlss_share(m);
    if (R.dlss_k) rt_log("resolution: DLSS %s: the scene at %.0f %% of the output (render_scale ignored)", m, R.dlss_k * 100);
    double sk = R.dlss_k ? R.dlss_k : k;
    if (R.live || R.dlss_k) R.scene_set = 1;
    if (scene_for(sk, &R.sw, &R.sh)) {
        R.scene_set = 1;
        rt_log("resolution: a %.0fx%.0f scene is larger than the port allows (8192 a side, a texture heap under 2 GiB "
               "past 4096 a side); %ux%u", R.ow * sk, R.oh * sk, R.sw, R.sh);
    }
    if (R.live) scene_for(fmax(k, 2.0 / 3.0), &R.hw, &R.hh);
    else R.hw = R.sw, R.hh = R.sh;
}

// Texture heap for a sun shadow map above the base size: the four layers of 2 bytes, three maps in flight (the engine
// makes the array anew each frame).
static uint64_t shadow_kib(void) {
    return R.shadow > SHADOW_BASE ? ((uint64_t)R.shadow * R.shadow - SHADOW_BASE * SHADOW_BASE) * 8 * 3 / 1024 : 0;
}

static int bigger(void) {
    decide();
    return R.ow != BASE_W || R.oh != BASE_H || R.scene_set || shadow_kib();
}

uint64_t res_heap_extra_kib(void) {
    if (!bigger()) return 0;
    double grow = fmax(0.0, (double)R.ow * R.oh / (BASE_W * BASE_H) - 1.0) +
                  fmax(0.0, (double)R.hw * R.hh / (SCENE_W * SCENE_H) - 1.0);
    uint64_t kib = grow > 0 ? (uint64_t)ceil(DTA_KIB * (1.0 + grow) / 1024.0) * 1024 - DTA_KIB : 0;
    return kib + ((shadow_kib() + 1023) & ~1023ull);   // whole MiB
}

// 1.4.3's factor between the scene size it reads from the page and the one it renders. The game's scene setter
// (main+0x585e48 and the code before it) multiplies the page's size by the canvas width (display configuration +0x10)
// over the current console mode's base width (+0xf4 of the mode's entry, mode 1 handheld: main+0x2dac1c stores
// GetOperationMode != 1 at +0x546). The base is 1280 handheld and 1920 docked. The canvas is the output whenever the
// scene patch is on: docked the game's own canvas is 1920, handheld res_init switches the output patch on (a 1280 base
// with the game's 1280x720 handheld canvas would render R.ow / 1280 times the scene). 1.2.1 renders the size it reads.
static double scene_scale(void) {
    if (!RT_V143) return 1.0;
    return (double)R.ow / (ov_handheld() ? 1280 : BASE_W);
}

uint64_t res_heap_extra_bytes(void) { return ((res_heap_extra_kib() << 10) + 0x1fffff) & ~0x1fffffull; }

// RFA_GRASS_RANGE (percent, 50 to 400; 100 = the game's): how far around the camera grass blades grow. The near grass
// map (the grass patch set, recomp/patches-v121.txt and patches-v143.txt) covers 62.5 m and draws into 256x256 and
// 128x128 textures; other values scale the extent, its step and both textures together, so the grass keeps its detail
// per metre. The larger textures come from the grass heap "草" of the HeapDef, which has no room for them (at 200 %
// without growth the game stops at start on a failed allocation), so it grows by 9318 KiB, its size in 1.4.3, times
// the textures' growth in area (k^2 - 1).
#define GRASS_HEAP_KIB 9318
static int grass_pct(void) {
    int pct = cfg_int("RFA_GRASS_RANGE");
    return pct < 50 ? 50 : pct > 400 ? 400 : pct;
}
uint64_t res_grass_heap_extra_kib(void) {
    int pct = grass_pct();
    return pct > 100 ? (uint64_t)GRASS_HEAP_KIB * (uint64_t)(pct * pct - 10000) / 10000 : 0;
}
uint64_t res_grass_heap_extra_bytes(void) { return ((res_grass_heap_extra_kib() << 10) + 0x1fffff) & ~0x1fffffull; }

// RFA_TEX_HEAP_EXTRA_MB (0 to 4096): more room in "TextureHeap" and its parent "ゲームグラフィックス", the heap the
// world's textures stream into. HD texture packs made for emulators with 8 GB of DRAM grow it by about 3.3 GiB in their
// own HeapDef; without the room the game runs out and starts its panic Blood Moon over and over. The pool and the heap
// cap grow by the same amount (memory.c mem_init).
static uint64_t mod_tex_heap_kib(void);

static uint64_t cfg_tex_heap_kib(void) {
    const char *v = cfg_get("RFA_TEX_HEAP_EXTRA_MB");
    if (!v || !*v) return 0;
    char *end;
    long mb = strtol(v, &end, 10);
    if (end == v || *end || mb < 0 || mb > 4096) {
        static int logged;
        if (!logged++) rt_log("resolution: RFA_TEX_HEAP_EXTRA_MB=%s is not 0..4096; 0", v);
        return 0;
    }
    return (uint64_t)mb << 10;
}

// The larger of RFA_TEX_HEAP_EXTRA_MB and what an enabled mod's own HeapDef adds to the texture heap (mod_tex_heap_kib).
static uint64_t tex_heap_extra_kib(void) {
    uint64_t c = cfg_tex_heap_kib(), m = mod_tex_heap_kib();
    return c > m ? c : m;
}

uint64_t res_tex_heap_extra_bytes(void) { return ((tex_heap_extra_kib() << 10) + 0x1fffff) & ~0x1fffffull; }

// ---- the HeapDef table. BYML version 2..7, little endian ("YB"): a hash node is {u8 0xC1, u24 count} and count
// entries {u24 key index, u8 type, u32 value}; an int (type 0xD1) is stored in the entry, so a size changes in place.
typedef struct { uint8_t *p; size_t n; uint32_t keys; } Byml;

static int u32_at(const Byml *b, size_t off, uint32_t *v) {
    if (off + 4 > b->n) return 0;
    memcpy(v, b->p + off, 4);
    return 1;
}

static const char *key_name(const Byml *b, uint32_t k) {
    uint32_t head, at;
    if (!u32_at(b, b->keys, &head) || (head & 0xff) != 0xc2 || k >= head >> 8 || !u32_at(b, b->keys + 4 + 4 * k, &at) ||
        b->keys + at >= b->n || !memchr(b->p + b->keys + at, 0, b->n - b->keys - at))
        return NULL;
    return (const char *)b->p + b->keys + at;
}

// The offset of the value of hash node `node`'s entry `name`, which must have type `type`; 0 when there is none.
static size_t field(const Byml *b, uint32_t node, const char *name, uint8_t type) {
    uint32_t head;
    if (!u32_at(b, node, &head) || (head & 0xff) != 0xc1) return 0;
    for (uint32_t i = 0; i < head >> 8; i++) {
        uint32_t e;
        if (!u32_at(b, node + 4 + 8 * (size_t)i, &e)) return 0;
        const char *k = key_name(b, e & 0xffffff);
        if (k && !strcmp(k, name)) return e >> 24 == type ? node + 8 + 8 * (size_t)i : 0;
    }
    return 0;
}

static size_t heap_size_field(const Byml *b, uint32_t heaps, const char *heap) {
    size_t at = field(b, heaps, heap, 0xc1);
    uint32_t node;
    return at && u32_at(b, at, &node) ? field(b, node, "Size", 0xd1) : 0;
}

// A HeapDef in b's place (zstd frame in[0..n) with its content size, no dictionary): b.p malloc'd and *heaps its
// "Heaps" node; 0 when it is not one (b.p freed). why: what the log line says the caller keeps then.
static int heapdef_open(const void *in, size_t n, Byml *b, uint32_t *heaps, const char *why) {
    b->p = NULL;
    if (ZSTD_getDictID_fromFrame(in, n)) {
        rt_log("resolution: the HeapDef table needs a zstd dictionary; %s", why);
        return 0;
    }
    unsigned long long raw = ZSTD_getFrameContentSize(in, n);
    if (raw == ZSTD_CONTENTSIZE_UNKNOWN || raw == ZSTD_CONTENTSIZE_ERROR || raw > (64u << 20)) {
        rt_log("resolution: the HeapDef table is not a zstd frame with a size; %s", why);
        return 0;
    }
    *b = (Byml){malloc((size_t)raw), (size_t)raw, 0};
    if (!b->p) return 0;
    size_t got = ZSTD_decompress(b->p, b->n, in, n);
    uint32_t root;
    uint16_t ver = 0;
    if (!ZSTD_isError(got) && got == b->n && b->n >= 16) memcpy(&ver, b->p + 2, 2);
    size_t heaps_at = 0;
    if (ver >= 2 && ver <= 7 && !memcmp(b->p, "YB", 2) && u32_at(b, 4, &b->keys) && u32_at(b, 12, &root) &&
        (heaps_at = field(b, root, "Heaps", 0xc1)) && u32_at(b, heaps_at, heaps))
        return 1;
    free(b->p);
    b->p = NULL;
    return 0;
}

// HD texture packs made for the emulators ship their own HeapDef with "TextureHeap" and its parent grown (HDPacks.com's
// 4K pack for TotK: by 3,419,000 KiB, 3.3 GiB, for the emulators' 8 GB memory option). Served as it is, the game asks
// for that room and the application pool has none: it crashed at start (issue #673). So before mem_init sizes the pool,
// every switched-on mod's HeapDef is read (mods.c mods_peek_romfs: mods_scan needs paths main sets later) and the
// largest TextureHeap growth over the shipped size counts as RFA_TEX_HEAP_EXTRA_MB (the larger of the two, at most
// 4 GiB). romfs.c heapdef_overlay then serves another table grown by that amount in the pack's place: the table of the
// highest switched-on mod below it whose texture heap is not grown, else the game's own, so the other heaps keep the
// sizes the content that runs needs.
#define HEAPDEF_REL "System/HeapSize/Product.Nin_NX_NVN.HeapDef.byml.zs"
static struct { int done; uint64_t kib; } MT;

// "TextureHeap" of the HeapDef table in[0..n) in KiB; 0 when the table cannot be read or has no such size (the failure
// is logged with why).
static int32_t heapdef_tex_kib(const void *in, size_t n, const char *why) {
    Byml b;
    uint32_t heaps;
    size_t th_at = 0;
    int32_t th = 0;
    if (!heapdef_open(in, n, &b, &heaps, why)) return 0;
    if ((th_at = heap_size_field(&b, heaps, "TextureHeap"))) memcpy(&th, b.p + th_at, 4);
    else rt_log("resolution: the HeapDef table has no TextureHeap size; %s", why);
    free(b.p);
    return th;
}

static void mod_heapdef(const char *name, const char *romfs, void *ctx) {
    (void)ctx;
    char path[2300], why[400];
    if (snprintf(path, sizeof path, "%s/%s", romfs, HEAPDEF_REL) >= (int)sizeof path) return;
    uint64_t n = 0;
    uint8_t *in = plat_file_read(path, &n);
    if (!in) return;
    snprintf(why, sizeof why, "mod %s: its texture heap growth is left out", name);
    int32_t th = heapdef_tex_kib(in, (size_t)n, why);
    free(in);
    if (!th) return;
    int64_t grow = (int64_t)th - (int64_t)TEX_HEAP_KIB;
    if (grow > (int64_t)(4096u << 10)) grow = 4096u << 10;
    if (grow > 0 && (uint64_t)grow > MT.kib) MT.kib = (uint64_t)grow;
    rt_log("resolution: mod %s ships a HeapDef with TextureHeap %d KiB (the game's %u KiB)%s", name, th, TEX_HEAP_KIB,
           grow > 0 ? ": the port grows the texture heap and the pool by the difference" : "");
}

static uint64_t mod_tex_heap_kib(void) {
    if (!MT.done) MT.done = 1, mods_peek_romfs(mod_heapdef, NULL);
    return MT.kib;
}

// Only such a table is swapped for the game's own (romfs.c heapdef_overlay): a mod table that changes other heaps
// keeps them. A table it cannot read stays the base (logged).
int res_heapdef_tex_grown(const void *in, size_t n) {
    return heapdef_tex_kib(in, n, "the mod's table stays the base") > (int32_t)TEX_HEAP_KIB;
}

// A table that can stand in for an HD pack's (romfs.c heapdef_overlay): readable, with TextureHeap at most the shipped
// size. A content mod's table (The Second Quest grows RSDB and UI for its own files) is one.
int res_heapdef_plain(const void *in, size_t n) {
    int32_t th = heapdef_tex_kib(in, n, "it does not stand in for the texture pack's table");
    return th > 0 && th <= (int32_t)TEX_HEAP_KIB;
}

int res_heapdef_build(const void *in, size_t n, void **out, size_t *out_n) {
    uint64_t extra = res_heap_extra_kib(), tex = tex_heap_extra_kib(), grass = res_grass_heap_extra_kib();
    *out = NULL;
    if (!extra && !tex && !grass) return 0;
    Byml b;
    uint32_t heaps = 0;
    size_t dta_at = 0, gfx_at = 0;
    if (heapdef_open(in, n, &b, &heaps, "the game keeps its own resolution")) {
        dta_at = heap_size_field(&b, heaps, "DynamicTextureAllocatorMem");
        gfx_at = heap_size_field(&b, heaps, "Graphics");
    }
    if (!dta_at || !gfx_at) {
        rt_log("resolution: the HeapDef table has no DynamicTextureAllocatorMem / Graphics sizes; the game keeps its own "
               "resolution");
        free(b.p);
        return 0;
    }
    int32_t dta, gfx;
    memcpy(&dta, b.p + dta_at, 4);
    memcpy(&gfx, b.p + gfx_at, 4);
    int32_t dta2 = dta + (int32_t)extra, gfx2 = gfx + (int32_t)extra;
    memcpy(b.p + dta_at, &dta2, 4);
    memcpy(b.p + gfx_at, &gfx2, 4);
    int32_t th = 0, th2 = 0, gg = 0, gg2 = 0;
    if (tex) {   // RFA_TEX_HEAP_EXTRA_MB: the world texture heap and its parent grow by the same amount
        static const char parent[] = "\xe3\x82\xb2\xe3\x83\xbc\xe3\x83\xa0\xe3\x82\xb0\xe3\x83\xa9\xe3\x83\x95"
                                     "\xe3\x82\xa3\xe3\x83\x83\xe3\x82\xaf\xe3\x82\xb9";   // ゲームグラフィックス
        size_t th_at = heap_size_field(&b, heaps, "TextureHeap"), gg_at = heap_size_field(&b, heaps, parent);
        if (th_at && gg_at) {
            memcpy(&th, b.p + th_at, 4);
            memcpy(&gg, b.p + gg_at, 4);
            th2 = th + (int32_t)tex, gg2 = gg + (int32_t)tex;
            memcpy(b.p + th_at, &th2, 4);
            memcpy(b.p + gg_at, &gg2, 4);
        } else {
            rt_log("resolution: the HeapDef table has no TextureHeap sizes; RFA_TEX_HEAP_EXTRA_MB left out");
            tex = 0;
            if (!extra) {
                free(b.p);
                return 0;
            }
        }
    }
    if (grass) {
        size_t at = heap_size_field(&b, heaps, "\xe8\x8d\x89");   // 草, the grass heap
        if (at) {
            int32_t g, g2;
            memcpy(&g, b.p + at, 4);
            g2 = g + (int32_t)grass;
            memcpy(b.p + at, &g2, 4);
            rt_log("resolution: HeapDef grass heap %d -> %d KiB (RFA_GRASS_RANGE)", g, g2);
        } else
            rt_log("resolution: the HeapDef table has no grass heap; grass_range may run out of grass memory");
    }
    size_t cap = ZSTD_compressBound(b.n);
    void *z = malloc(cap);
    size_t zn = z ? ZSTD_compress(z, cap, b.p, b.n, 9) : 0;
    free(b.p);
    if (!z || ZSTD_isError(zn)) {
        free(z);
        return 0;
    }
    *out = z;
    *out_n = zn;
    if (extra)
        rt_log("resolution: HeapDef DynamicTextureAllocatorMem %d -> %d KiB, Graphics %d -> %d KiB", dta, dta2, gfx,
               gfx2);
    if (tex)
        rt_log("resolution: HeapDef TextureHeap %d -> %d KiB and its parent %d -> %d KiB (RFA_TEX_HEAP_EXTRA_MB or a "
               "mod's HeapDef)", th, th2, gg, gg2);
    return 1;
}

void res_heapdef_served(void) { R.heapdef_ok = 1; }

// ---- sun shadow map size: each frame the engine sizes its shadow cascades to the area they cover, down to about 400 near
// the ground, which draws foliage shadows blocky, and each change of size moves the shadow texels, so leaf shadows jump.
// A fixed size (the shadow set, recomp/patches-v121.txt) keeps them still and sharper. Page +92.
static void shadow_init(uint8_t *page) {
    if (!R.shadow) {
        rt_log("resolution: sun shadow map sized by the game (RFA_SHADOW_RES=game)");
            return;
    }
    int set = rt_patch_set("shadow");
    if (set < 0) {
        rt_log("resolution: the generated C has no shadow patch set: the game sizes its shadow map");
            return;
    }
    int32_t n = (int32_t)R.shadow;
    memcpy(page + 92, &n, 4);
    rt_patch_switch(set, 1);
    rt_log("resolution: sun shadow map %ux%u (RFA_SHADOW_RES)", R.shadow, R.shadow);
}

// ---- start: the patch page and the sets
static uint64_t pack(unsigned w, unsigned h) { return (uint64_t)h << 32 | w; }

static int res_probe;   // RFA_RES_PROBE: log the hooked render-display functions as they run (res_fn_hit)
static int agl_display;   // Ring Fit: res_fn_hit sizes agl's render display, for as long as the game runs

// RFA_SHADOW_RANGE (percent, 50 to 400; 100 = the game's): the sun's shadow cascades end at 20, 40, 80 and 160 m by
// the depth shadow parameters' defaults; in the field the shadow controller computes the boundaries from the camera
// each frame instead. Other values multiply the boundaries through the cascade patch set (recomp/patches-v143.txt and
// patches-v121.txt; the controller's sites take page +64 over 20 as the factor), so the sharp first cascade reaches further and the visible steps between cascades move away from the player, at the cost of shadow
// texels per metre (RFA_SHADOW_SCALE pays that back).
static void res_shadow_range(void) {
    int pct = cfg_int("RFA_SHADOW_RANGE"), set = rt_patch_set("cascade");
    if (pct == 100) return;
    if (set < 0) {
        rt_log("resolution: the generated C has no cascade patch set; shadow_range stays 100");
            return;
    }
    float k = (float)(pct < 50 ? 50 : pct > 400 ? 400 : pct) / 100.0f, d[4] = {20 * k, 40 * k, 80 * k, 160 * k};
    memcpy((uint8_t *)rt_patch_page() + 64, d, sizeof d);
    rt_patch_switch(set, 1);
    rt_log("resolution: shadow cascades end at %g, %g, %g and %g m", d[0], d[1], d[2], d[3]);
}

// The grass map's values on page +128..+144 (the grass patch set): extent, step, the two texture sizes, and the
// half extent main+0x206340c picks instead of the extent. Texture sizes stay multiples of 32.
static void res_grass_range(void) {
    int pct = grass_pct(), set = rt_patch_set("grass");
    if (pct == 100) return;
    if (set < 0) {
        rt_log("resolution: this game version has no grass patch set; grass_range stays 100");
            return;
    }
    float k = pct / 100.0f, f[2] = {62.5f * k, 3.90625f * k}, half = 31.25f * k;
    uint32_t t[2] = {(uint32_t)(256 * pct / 100 + 16) / 32 * 32, (uint32_t)(128 * pct / 100 + 16) / 32 * 32};
    uint8_t *page = rt_patch_page();
    memcpy(page + 128, f, sizeof f);
    memcpy(page + 136, t, sizeof t);
    memcpy(page + 144, &half, sizeof half);
    rt_patch_switch(set, 1);
    rt_log("resolution: grass map %g m, textures %ux%u and %ux%u (RFA_GRASS_RANGE=%d)", f[0], t[0], t[0], t[1], t[1],
           pct);
}

// Ring Fit Adventure's output size. The game has no separate scene size setting and no HeapDef table to grow, so
// none of the machinery below applies; it is told apart from TotK by its patch table, which has an output set and no
// scene set. The set's two halves are not both found yet:
//  - The swapchain follows. The display configuration's defaults (recomp/patches-rfa120.txt, set output) read the
//    size from page +32 as one 64-bit word {width, height}; measured, the game then makes its three window textures
//    that size, so a canvas of any shape reaches the display.
//  - The frame the game composes does not. The game draws its picture into a 1920x1080 target and its 3D scene into
//    a 1536x864 one (both from the render-target factory main+0xf8d67c, called through main+0xfcf294), and neither
//    size comes from the display configuration: with the page set to a distinctive 2000x1000 only the window
//    textures changed. Those two numbers are in no 1920 or 1080 immediate of main (every movz, movk, add and orr
//    form was scanned), so the render graph computes them, and the site that decides is still to be found.
// Until it is, switching the set on only grows the canvas and leaves the picture in its top-left corner, so
// res_init leaves it to its own RFA_PATCH_OUTPUT switch (default 0) and the game keeps the 1920x1080 frame the
// present blit scales to the window. The page is written either way, so RFA_PATCH_OUTPUT=1 is all the next step on
// this needs.
static int res_init_ringfit(void) {
    int output = rt_patch_set("output");
    if (output < 0 || rt_patch_set("scene") >= 0) return 0;
    res_probe = rt_knob("RES_PROBE", "0");
    if (res_probe) g_fnprof = 1;   // the hooked functions of the table report themselves (res_fn_hit)
    decide();
    uint8_t *page = rt_patch_page();
    uint64_t out = pack(R.ow, R.oh);
    memcpy(page + 32, &out, 8);
    // The render-target heaps (main+0x1110b8 site): 8 and 96 MiB for 1920x1080, grown with the output's area and
    // rounded up to whole MiB, never below the shipped sizes.
    double area = fmax(1.0, (double)R.ow * R.oh / ((double)BASE_W * BASE_H));
    uint64_t heaps[2] = {(uint64_t)ceil(8.0 * area) << 20, (uint64_t)ceil(96.0 * area) << 20};
    memcpy(page + 160, heaps, sizeof heaps);
    // Their parent heaps (main+0x10f658 site): cSys 290 MiB with the swapchain's images (25 MiB at 1920x1080, growing
    // with the area), cGfx 220 MiB with the render-target heaps, each grown by what its contents grow by and 8 MiB.
    uint64_t categories[2] = {(290ull << 20) + ((uint64_t)ceil(26.0 * (area - 1.0)) << 20),
                              (220ull << 20) + heaps[0] + heaps[1] - (104ull << 20)};
    if (area > 1.0) categories[0] += 8ull << 20, categories[1] += 8ull << 20;
    memcpy(page + 176, categories, sizeof categories);
    const float crop[2] = {(float)R.ow, (float)R.oh};   // the frame's crop (main+0x168dc0 site)
    memcpy(page + 192, crop, sizeof crop);
    R.sw = R.ow, R.sh = R.oh;   // the scene is the output: the game has no second size
    if (!rt_patch_enabled(output)) {
        rt_log("resolution: the game's own 1920x1080, scaled to the window (its render size does not follow "
               "output_res yet; RFA_PATCH_OUTPUT=1 gives the swapchain %ux%u alone)", R.ow, R.oh);
        return 1;
    }
    R.on = 1;
    agl_display = 1;
    g_fnprof = 1;   // the render display reports itself, and res_fn_hit sizes it there
    rt_log("resolution: %ux%u (%.4f:1, 16:9 is %.4f:1); render-target heaps %llu and %llu MiB in cGfx %llu MiB, "
           "cSys %llu MiB", R.ow, R.oh, (double)R.ow / R.oh, (double)BASE_W / BASE_H,
           (unsigned long long)(heaps[0] >> 20), (unsigned long long)(heaps[1] >> 20),
           (unsigned long long)(categories[1] >> 20), (unsigned long long)(categories[0] >> 20));
    if (res_probe) {
        // What the patched sites will actually read: the page as the guest sees it, and the switch they test.
        const uint32_t *p32 = (const uint32_t *)(page + 32);
        rt_log("res probe: patch page %p +32 holds %ux%u, the set is %s", (void *)page, p32[0], p32[1],
               rt_patch_enabled(output) ? "on" : "off");
    }
    return 1;
}

void res_init(void) {
    if (res_init_ringfit()) return;
    res_shadow_range();
    res_grass_range();
    if (!bigger()) {
        rt_log("resolution: the game's own (output 1920x1080, scene 1600x900)");
        shadow_init(rt_patch_page());
            return;
    }
    int output = rt_patch_set("output"), scene = rt_patch_set("scene");
    if (output < 0 || scene < 0) {
        rt_log("resolution: the generated C has no output and scene patch sets; the game keeps its own resolution");
            return;
    }
    fs_init();   // romfs.c serves the grown HeapDef from here on (res_heapdef_served)
    if (res_heap_extra_kib() && !R.heapdef_ok) {   // sizes at or below the shipped ones fit the shipped heaps
        rt_log("resolution: no grown HeapDef table; the game keeps its own resolution");
            return;
    }
    uint8_t *page = rt_patch_page();
    double k = scene_scale();
    int scene_on = R.scene_set || (!RT_V143 && (R.ow != BASE_W || R.oh != BASE_H));
    // Handheld, 1.4.3 draws a 1280x720 canvas unless the output patch is on, whatever the output setting (measured: a
    // 1920x1080 output with the patch off composed the frame at 1280x720 and only the swapchain was 1920x1080). With
    // the scene patch on the output patch is switched on too, so the canvas is the output size that scene_scale and
    // the heap size (res_heap_extra_kib) assume.
    int output_on = R.ow != BASE_W || R.oh != BASE_H || (RT_V143 && scene_on && ov_handheld());
    float sc[2] = {(float)(R.sw / k), (float)(R.sh / k)};
    uint64_t out = pack(R.ow, R.oh), none = 0;
    memcpy(page + 16, sc, sizeof sc);
    memcpy(page + 32, &out, 8);
    memcpy(page + 40, &none, 8);
    memcpy(page + 48, &out, 8);
    rt_patch_switch(output, output_on);
    rt_patch_switch(scene, scene_on);
    R.on = 1;
    if (R.live) g_fnprof = 1;   // until the game sets its render size: res_fn_hit, or res_present gives up
    // Another shape than 16:9 (more than 1% off): the camera takes the output's ratio (recomp/patches-v121.txt and
    // patches-v143.txt, set aspect), so a 21:9 output shows more of the world at the sides instead of a stretched 16:9 view. The HUD's layouts
    // for that shape come from romfs-patches-<w>x<h> (romfs.c overlay_init, tools/make_romfs_patches.py --aspect).
    double ratio = (double)R.ow / R.oh, game = (double)BASE_W / BASE_H;
    int aspect = rt_patch_set("aspect");
    if (!res_is_16x9(R.ow, R.oh)) {
        if (aspect < 0) {
            rt_log("resolution: output %ux%u is not 16:9 and this game version has no camera aspect patch; the view "
                   "is stretched", R.ow, R.oh);
        } else {
            float r = (float)ratio;
            memcpy(page + 56, &r, sizeof r);
            rt_patch_switch(aspect, 1);
            rt_log("resolution: camera aspect ratio %.4f (16:9 is %.4f)", ratio, game);
        }
    } else {
        rt_patch_switch(aspect, 0);   // the page holds no ratio
    }
    shadow_init(page);
    rt_log("resolution: output %ux%u, scene %ux%u%s; texture heap +%llu KiB", R.ow, R.oh, R.sw, R.sh,
           scene_on ? "" : " (the game's own 5/6 of the output)", (unsigned long long)res_heap_extra_kib());
}

// DLSS upscaling: textures are sampled for the output's resolution, not the scene's (NVIDIA's DLSS guide: a mip bias
// of log2(render / output)), so their detail survives the scaling. 0 without a DLSS mode.
float res_dlss_lod_bias(void) {
    decide();
    return R.dlss_k ? (float)log2(R.dlss_k) : 0.0f;
}

// 16:9 within 1% (1366x768 counts): the shape the game's own layouts and camera are made for.
int res_is_16x9(unsigned w, unsigned h) {
    double rel = ((double)w / h) / ((double)BASE_W / BASE_H);
    return rel >= 0.99 && rel <= 1.01;
}

// The game resolution asks for a romfs-patches-<w>x<h> overlay: it is not 16:9 and the game version has the camera
// aspect patch (set aspect); the UI layouts of another shape only fit a camera that follows the same shape.
int res_wants_wide_overlay(const unsigned out[2]) {
    return !res_is_16x9(out[0], out[1]) && rt_patch_set("aspect") >= 0;
}

// Field of view (RFA_FOV, percent of the game's own, 70..140, live): the camera's vertical view angle times the factor
// on page +60 (recomp/patches-v110.txt, patches-v121.txt and patches-v143.txt, set fov). The horizontal angle follows
// through the aspect ratio. 100 switches the set off, so the camera code is the game's own. Runs on a settings change
// (gfx_present.c window_settings_live), the first time at the first present.
#define FOV_MIN 70
#define FOV_MAX 140
void res_fov_live(void) {
    static int set = -2, shown = 100;
    if (set == -2) set = rt_patch_set("fov");
    int pct = cfg_int("RFA_FOV");
    pct = pct < FOV_MIN ? FOV_MIN : pct > FOV_MAX ? FOV_MAX : pct;
    if (pct == shown) return;
    shown = pct;
    if (set < 0) {
        rt_log("resolution: this game version has no field-of-view patch; RFA_FOV=%d does nothing", pct);
            return;
    }
    float k = pct / 100.0f;
    memcpy((uint8_t *)rt_patch_page() + 60, &k, sizeof k);   // before the switch: a site that sees it on reads k
    rt_patch_switch(set, pct != 100);
    rt_log("resolution: field of view %d%% of the game's", pct);
}

// RFA_DYNAMIC_RES = 0 holds the game's dynamic resolution at 100 % (patches-v110.txt, patches-v121.txt and patches-v143.txt,
// set fixres), so the scene renders at the size render_scale chose. The game picks its tier (100, 90 or 80 %) mostly
// from a fixed cost model made for the Switch: one term grows with the object counts, one with (scene width / 1600)
// squared. The GPU time it also measures (two NVN report timestamps, a frame apart) only lowers that prediction when the
// GPU is slower than the model says, which a PC GPU never is, so the model alone decides. Measured on 1.2.1: a
// 2867-wide scene stays at 100 %, one wider than about 2970 does not, and a 4267-wide one (5120x1440 at render_scale
// 83) fits no tier and falls back to 80 % every frame, whatever the GPU's load. 1 (the default) leaves the game's own
// stepping and the set off. Runs on a settings change (gfx_present.c window_settings_live), like res_fov_live.
// FSR 3.1 as the scene upscaler holds it at 100 % whatever dynamic_res says, as codexx-dev's pull request #1245 does
// for its FSR: each tier is a scene of another size, so every step starts FSR's history again, and below 100 % the
// game ends its frame another way (a frame log on 1.4.3: its copy shader scales the scene straight into the
// output-sized target instead of the scaling FXAA draw), which #1245 measured as a picture that went soft and sharp in
// turns at a 2560x1440 scene. A 1280x720 scene (1080p, quality) stayed at 100 % through a 70 s town run, so it gains
// nothing there; the hold matters for the wide scenes the cost model steps down.
void res_dynres_live(void) {
    static int set = -2, shown = -1;
    if (set == -2) set = rt_patch_set("fixres");
    int fsr = vk_upscaler_on() && vk_upscaler_engine() == UPSCALER_FSR3;
    int dyn = cfg_bool("RFA_DYNAMIC_RES") && !fsr;
    int state = dyn | fsr << 1;
    if (state == shown) return;
    shown = state;
    if (set < 0) {
        if (!dyn) rt_log("resolution: this game version has no fixed-resolution patch; the game keeps its dynamic resolution");
            return;
    }
    rt_patch_switch(set, !dyn);
    rt_log("resolution: dynamic resolution %s",
           dyn   ? "on: the game's own 100, 90 or 80 %"
           : fsr ? "off while FSR 3.1 upscales the scene: the scene stays at 100 %"
                 : "off: the scene stays at 100 %");
}

void res_wanted(unsigned out[2]) {
    decide();
    out[0] = R.ow, out[1] = R.oh;
}

void res_asked(unsigned out[2]) {
    decide();
    out[0] = R.aw, out[1] = R.ah;
}

// A RFA_DLSS change while the game runs (vk_dlaa.c, at a present): the new scene size goes to the patch page, where
// the game reads it when it sets its render size (main+0x585e48). 1.4.3 does that once, at start: its renderer setup
// (main+0x7000e67028) calls main+0x585bd0(renderer, force), which picks the console mode's sizes and flags the render
// targets for re-creation. The setup call is caught through the function-entry hook (res_fn_hit, on only until then),
// and the next nvnQueuePresentTexture on the game's thread calls it again with force set (res_present), between frames
// as at start. The heap was sized for the largest scene a mode asks for. 1 when the size changed.
#define SET_RENDER_SIZE 0x7000585bd0ull
static uint64_t renderer;          // x0 of the game's own call of SET_RENDER_SIZE
static volatile int size_pending;  // the page holds a size the game has not set yet

// The size agl composes the frame in. Its setter (main+0xfed600) takes a pointer to a pair of floats in x1,
// stores them at the display's +0x6b8 and builds the viewport rect from them, and the creator (main+0xfed840)
// reads that field back to make the colour and depth targets. Replacing the pair at the setter's entry is what
// gives the game the whole window: the viewport, the targets and the camera all follow from this one pair, the
// camera because main+0xfedef4 takes its aspect by dividing this width by this height. The patch table's site on
// the caller (main+0xfed460) feeds the same pointer but is overridden before the setter reads it, so the size goes
// in here instead, where nothing comes after it.
// Both sites are needed. Between them something puts the game's own size back at +0x6b8, so the setter alone
// gives a correct viewport in targets that are still 1920x1080, and the creator alone makes targets the size of
// the window with the viewport still in its top-left corner. Writing at each gives both. What restores the field
// in between is still to be found; the same thing overrides the patch table's site on main+0xfed460.
#define AGL_SET_DISPLAY_SIZE (MOD_MAIN_BASE + 0xfed600ull)      // (this, const float size[2], ...)
#define AGL_CREATE_TARGETS (MOD_MAIN_BASE + 0xfed840ull)        // (this, ...), reading the size back from +0x6b8
#define AGL_DISPLAY_SIZE 0x6b8

// The display's own output size, two 32-bit ints its bring-up (main+0xf0cb60) converts to the floats the present
// blit uses. Without this the game composes the whole window correctly and then copies only the top-left
// 1920x1080 of it to the screen.
#define DISPLAY_BRING_UP (MOD_MAIN_BASE + 0xf0cb60ull)
#define DISPLAY_OUTPUT_SIZE 0xb4

// Put the wanted size in a pair of floats, and say so the first time.
static void res_agl_size(const char *where, float *size) {
    if (!size || size[0] <= 0 || size[1] <= 0) return;
    static int said[2];
    int i = where[0] == 's' ? 0 : 1;
    if (said[i]++ < 2)
        rt_log("resolution: %s saw %.0fx%.0f, composing at %ux%u", where, (double)size[0], (double)size[1], R.sw,
               R.sh);
    size[0] = (float)R.sw, size[1] = (float)R.sh;
}

// sead's projections (Ring Fit): the matrix builds of PerspectiveProjection (main+0xf39b40, aspect at +0xb0) and
// OrthoProjection (main+0xf39f70, top and bottom at +0xa0 and +0xa4, left and right at +0xa8 and +0xac). The game
// gives its 3D cameras a constant 16:9 aspect (main+0xc2cf88, main+0xc21aa4) and its 2D layouts a 1280x720 ortho, so
// on a wider output both come out stretched sideways. A projection that is exactly 16:9 when its matrix is built gets
// the output's shape instead: the 3D view shows more at the sides, and a layout keeps its proportions in the middle
// 16:9 of the screen. Projections already sized from the output are not 16:9 and stay as they are.
#define SEAD_PERSPECTIVE_UPDATE (MOD_MAIN_BASE + 0xf39b40ull)
#define SEAD_ORTHO_UPDATE (MOD_MAIN_BASE + 0xf39f70ull)
#define SEAD_PERSPECTIVE_ASPECT 0xb0
#define SEAD_ORTHO_EXTENTS 0xa0

static int res_is_wide(void) { return R.on && R.sh && !res_is_16x9(R.sw, R.sh); }
int res_layouts_widened(void) { return res_is_wide(); }

static void res_projection(uint64_t addr, uint64_t proj) {
    const float base = (float)BASE_W / BASE_H, want = (float)R.sw / (float)R.sh;
    static int said[2];
    if (addr == SEAD_PERSPECTIVE_UPDATE) {
        float *aspect = (float *)(uintptr_t)(proj + SEAD_PERSPECTIVE_ASPECT);
        if (fabsf(*aspect - base) > 1e-3f) return;
        *aspect = want;
        if (!said[0]++) rt_log("resolution: a 16:9 camera takes the output's aspect %.4f", want);
        return;
    }
    float *e = (float *)(uintptr_t)(proj + SEAD_ORTHO_EXTENTS);   // top, bottom, left, right
    float w = e[3] - e[2], h = e[0] - e[1];
    if (h == 0 || fabsf(fabsf(w / h) - base) > 1e-3f) return;
    float centre = (e[2] + e[3]) / 2, half = w / 2 * (want / base);
    e[2] = centre - half, e[3] = centre + half;
    if (!said[1]++)
        rt_log("resolution: a 16:9 layout projection (%.0fx%.0f) widened to %.0fx%.0f", (double)fabsf(w),
               (double)fabsf(h), (double)fabsf(2 * half), (double)fabsf(h));
}

extern __thread uint64_t res_hit_lr, res_hit_x2, res_hit_x3;
void res_fn_hit(uint64_t addr, uint64_t x0, uint64_t x1) {
    if ((addr == SEAD_PERSPECTIVE_UPDATE || addr == SEAD_ORTHO_UPDATE) && x0) {
        if (res_is_wide()) res_projection(addr, x0);
        return;
    }
    if (R.on && addr == AGL_SET_DISPLAY_SIZE && x1) res_agl_size("setter", (float *)(uintptr_t)x1);
    if (R.on && addr == AGL_CREATE_TARGETS && x0) res_agl_size("creator", (float *)(uintptr_t)(x0 + AGL_DISPLAY_SIZE));
    if (R.on && addr == DISPLAY_BRING_UP && x0) {
        uint32_t *out = (uint32_t *)(uintptr_t)(x0 + DISPLAY_OUTPUT_SIZE);
        if (out[0] && out[1]) {
            rt_log("resolution: the screen takes %ux%u (the display held %ux%u)", R.ow, R.oh, out[0], out[1]);
            out[0] = R.ow, out[1] = R.oh;
        }
    }
    // RFA_RES_PROBE=1 (Ring Fit): the hooked functions of recomp/patches-rfa120.txt, each logged the first few
    // times with its x0, to see which of the render-display paths the game actually takes.
    if (res_probe) {
        static unsigned hits[8];
        unsigned slot = (unsigned)((addr >> 4) & 7);
        // The Ring-Con subsystem's functions, each logged the first two times it runs, so the one the game stops
        // before shows itself. main+0x10d350 is the bring-up that asks nn::hidbus for the rail; main+0xf4ff50
        // assigns the controller kind its gate tests.
        static const uint64_t rc[] = {0x101dd0, 0x104390, 0x104740, 0xfc380, 0xfd580, 0xfc710, 0xf9520, 0xf95c0, 0xf9600, 0xf9610, 0xf9670, 0xf96a0, 0xf9790, 0xf9850, 0xf99c0, 0xf9ae0, 0xf9cc0, 0xf9e20, 0xfa080, 0xfa160, 0xfa290, 0xfa5e0, 0xfa790, 0xfab80, 0xfac00, 0xfaec0, 0xfaf00, 0xfaf60, 0xfaf90, 0x10cd10, 0x8ea3f0, 0x10d4e0, 0x10d7e0, 0x10d350, 0x10d1c0, 0x10bbf0, 0x10c930, 0xf4ff50, 0x10cb20, 0xfc1d0, 0x10e690,
                                      0x10e780, 0x10ebe0, 0xfa6c0, 0xc69df0, 0xc6a270, 0xc6a700, 0xc6a790, 0xfb680,
                                      0xfb060, 0x45f890, 0x9b31b0, 0x45e7b0, 0x817020, 0x817170, 0x8ea3e0, 0x4183b0,
                                      0x418b20, 0x41d5c0, 0x617670, 0x7ff0e0};
        static unsigned rc_hits[sizeof rc / sizeof *rc];
        if (addr == MOD_MAIN_BASE + 0xfb680ull && x0) {
            // The controller manager's connection state machine (seven states at +0xa48, a Ring-Con handshake
            // among them): logged on every change, to show which state the game stays in.
            static uint32_t last = 0xffffffffu;
            static unsigned said;
            uint32_t st = *(const uint32_t *)(uintptr_t)(x0 + 0xa48);
            if (st != last && said++ < 40) {
                rt_log("res probe: controller manager state %u -> %u (+0x10 %u)", last, st,
                       *(const uint32_t *)(uintptr_t)(x0 + 0x10));
                last = st;
            }
            static uint32_t lastf = 0xffffffffu;
            uint64_t slot = *(const uint64_t *)(uintptr_t)(MOD_MAIN_BASE + 0x22823a8ull);
            uint64_t obj = slot ? *(const uint64_t *)(uintptr_t)slot : 0;
            uint32_t fl = obj ? *(const uint32_t *)(uintptr_t)(obj + 0x13c) : 0xdeadbeefu;
            if (fl != lastf) {
                rt_log("res probe: event flags object %#llx +0x13c = %#x; manager vtable main+%#llx, owner +0x38 of ?",
                       (unsigned long long)obj, fl, (unsigned long long)(*(const uint64_t *)(uintptr_t)x0 - MOD_MAIN_BASE));
                lastf = fl;
            }
        }
        if (addr == MOD_MAIN_BASE + 0xfca50ull && x0) {
            // The Attachment Guide's upright check (leg strap, Ring-Con): counts frames while the y axis of
            // controller slot 0 (flag +0x60 == 2) or 1 (+0x68 == 2) stands upright (the floats at +0x174, +0x184,
            // +0x194 of the slot's motion object, dotted with 0, 1, 0, over 0.9), unless the gate main+0x10d040 on
            // the device at +0x50 (+0x58 for slot 1) holds it: type 4 with +0x174 == 0. Logged twice a second.
            static uint64_t next;
            static int burst;
            uint64_t now = plat_now_ns();
            if (now >= next || burst) {
                if (now >= next) next = now + 3000000000ull, burst = 10;
                burst--;
                const uint8_t *o = (const uint8_t *)(uintptr_t)x0;
                uint64_t mgr = *(const uint64_t *)(uintptr_t)(MOD_MAIN_BASE + 0x2282258ull);
                mgr = mgr ? *(const uint64_t *)(uintptr_t)mgr : 0;
                for (int k = 0; k < 2; k++) {
                    uint64_t dev = *(const uint64_t *)(o + 0x50 + 8 * k);
                    uint32_t type = dev ? *(const uint32_t *)(uintptr_t)(dev + 0x10) : 0xffffffffu;
                    uint32_t f174 = dev ? *(const uint32_t *)(uintptr_t)(dev + 0x174) : 0xffffffffu;
                    float v[3] = {0, 0, 0};
                    uint64_t m = 0;
                    if (mgr) {
                        uint32_t cnt = *(const uint32_t *)(uintptr_t)(mgr + 0x330);
                        uint64_t arr = *(const uint64_t *)(uintptr_t)(mgr + 0x338);
                        if (arr) m = *(const uint64_t *)(uintptr_t)(arr + 8 * ((uint32_t)k < cnt ? k : 0));
                    }
                    if (m)
                        for (int i = 0; i < 3; i++) v[i] = *(const float *)(uintptr_t)(m + 0x174 + 0x10 * i);
                    rt_log("res probe: upright check slot %d: on %u flag %u count %u/%u, gate device type %u +0x174 %u, "
                           "y axis %.2f %.2f %.2f (needs the middle over 0.9)", k, o[0x64 + 8 * k],
                           *(const uint32_t *)(o + 0x60 + 8 * k), *(const uint32_t *)(o + 0x70 + 0xc * k),
                           *(const uint32_t *)(o + 0x74 + 0xc * k), type, f174, v[0], v[1], v[2]);
                }
            }
        }
        if (addr == MOD_MAIN_BASE + 0x9ba580ull || addr == MOD_MAIN_BASE + 0x983880ull ||
            addr == MOD_MAIN_BASE + 0x983f90ull) {
            static unsigned said;
            if (addr == MOD_MAIN_BASE + 0x9ba580ull && x0 < 8) {
                const uint64_t *row = (const uint64_t *)(uintptr_t)(MOD_MAIN_BASE + 0x2387410ull + x0 * 0x28);
                for (int k = 0; k < 5; k++) {
                    const char *str = (row[k] > 0x100000000ull && row[k] < 0x7100000000ull) ? (const char *)(uintptr_t)row[k] : "";
                    rt_log("res probe: message row %u [%d] %#llx", (unsigned)x0, k, (unsigned long long)row[k]);
                    (void)str;
                }
            }
            if (said++ < 40)
                rt_log("res probe: main+%#llx (x0 %#llx, x1 %#llx) from main+%#llx",
                       (unsigned long long)(addr - MOD_MAIN_BASE), (unsigned long long)x0, (unsigned long long)x1,
                       (unsigned long long)(res_hit_lr - MOD_MAIN_BASE));
            return;
        }
        if (addr == MOD_MAIN_BASE + 0xf9610ull && x0) {
            // The Ring-Con setup flow's ConSupWait state: the fields its exit test (main+0xfc710) reads.
            static unsigned n;
            if (n++ % 300 == 0) {
                const uint8_t *t = (const uint8_t *)(uintptr_t)x0;
                const uint8_t *ring = *(const uint8_t *const *)(t + 0x50);
                uint64_t g1 = *(const uint64_t *)(uintptr_t)*(const uint64_t *)(uintptr_t)(MOD_MAIN_BASE + 0x227d5a8ull);
                uint64_t g1b = g1 ? *(const uint64_t *)(uintptr_t)(g1 + 0x60c8) : 0;
                uint64_t g2 = *(const uint64_t *)(uintptr_t)*(const uint64_t *)(uintptr_t)(MOD_MAIN_BASE + 0x22823b8ull);
                rt_log("res probe: ConSupWait a30 %#x a3e %u a3f %u a40 %u | 60 %u 64 %u 68 %u 6c %u | ring +10 %u +17c %u +17d %u"
                       " | ui %u busy %u",
                       t[0xa30], t[0xa3e], t[0xa3f], *(const uint32_t *)(t + 0xa40), *(const uint32_t *)(t + 0x60),
                       t[0x64], *(const uint32_t *)(t + 0x68), t[0x6c], ring ? *(const uint32_t *)(ring + 0x10) : 99,
                       ring ? *(const uint32_t *)(ring + 0x17c) : 99, ring ? ring[0x17d] : 99,
                       g1b ? *(const uint8_t *)(uintptr_t)(g1b + 0x1b8) : 99, g2 ? *(const uint8_t *)(uintptr_t)(g2 + 0x1489) : 99);
                uint64_t sys = *(const uint64_t *)(uintptr_t)*(const uint64_t *)(uintptr_t)(MOD_MAIN_BASE + 0x2282258ull);
                if (sys) {
                    uint32_t cnt = *(const uint32_t *)(uintptr_t)(sys + 0x330);
                    const uint64_t *arr = *(const uint64_t *const *)(uintptr_t)(sys + 0x338);
                    for (uint32_t k = 0; k < cnt && k < 10 && arr; k++) {
                        uint64_t ctl = arr[k];
                        uint64_t sub = ctl ? *(const uint64_t *)(uintptr_t)(ctl + 0xc20) : 0;
                        rt_log("res probe:   controller %u obj %#llx sub %#llx +17c %u +17d %u", k, (unsigned long long)ctl,
                               (unsigned long long)sub, sub ? *(const uint8_t *)(uintptr_t)(sub + 0x17c) : 99,
                               sub ? *(const uint8_t *)(uintptr_t)(sub + 0x17d) : 99);
                    }
                }
            }
        }
        if (addr == MOD_MAIN_BASE + 0xf9850ull && x0) {
            static unsigned n;
            if (n++ % 300 == 0) {
                const uint8_t *t = (const uint8_t *)(uintptr_t)x0;
                rt_log("res probe: RightCon a10 %u a1c %u a20 %u a30 %#x | 60 %u 64 %u 68 %u 6c %u",
                       *(const uint32_t *)(t + 0xa10), *(const uint32_t *)(t + 0xa1c), *(const uint32_t *)(t + 0xa20),
                       t[0xa30], *(const uint32_t *)(t + 0x60), t[0x64], *(const uint32_t *)(t + 0x68), t[0x6c]);
                uint64_t sys = *(const uint64_t *)(uintptr_t)*(const uint64_t *)(uintptr_t)(MOD_MAIN_BASE + 0x2282258ull);
                const uint64_t *arr = sys ? *(const uint64_t *const *)(uintptr_t)(sys + 0x338) : 0;
                const float *ref = (const float *)(uintptr_t)*(const uint64_t *)(uintptr_t)(MOD_MAIN_BASE + 0x227cee0ull);
                for (int k = 0; k < 2 && arr; k++) {
                    const float *f = (const float *)(uintptr_t)(arr[k] + 0x160);
                    rt_log("res probe:   ctl%d +160: %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f | %.2f %.2f %.2f %.2f"
                           " ref %.2f %.2f %.2f", k, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7], f[8], f[9], f[10],
                           f[11], f[12], f[13], f[14], f[15], ref[0], ref[1], ref[2]);
                }
            }
        }
        if (addr == MOD_MAIN_BASE + 0x14f5440ull) {
            uint64_t from = res_hit_lr - MOD_MAIN_BASE;
            if (1) {
                static unsigned said;
                if (said++ < 200)
                    rt_log("res probe: state change %#llx -> %u from main+%#llx", (unsigned long long)x0, (unsigned)x1,
                           (unsigned long long)from);
            }
            return;
        }
        if (addr == MOD_MAIN_BASE + 0xf9e20ull && x0) {
            static unsigned n;
            if (n++ % 300 == 0) {
                const uint8_t *t = (const uint8_t *)(uintptr_t)x0;
                uint64_t g = *(const uint64_t *)(uintptr_t)*(const uint64_t *)(uintptr_t)(MOD_MAIN_BASE + 0x227cdc8ull);
                uint64_t gd = g ? *(const uint64_t *)(uintptr_t)(g + 0x28) : 0;
                rt_log("res probe: PreZero a10 %u a14 %u a30 %#x 60 %u 64 %u 68 %u 6c %u | gd %#llx flags %#x",
                       *(const uint32_t *)(t + 0xa10), *(const uint32_t *)(t + 0xa14), t[0xa30], *(const uint32_t *)(t + 0x60),
                       t[0x64], *(const uint32_t *)(t + 0x68), t[0x6c], (unsigned long long)gd,
                       gd ? *(const uint32_t *)(uintptr_t)(gd + 0x58498) : 0);
            }
        }
        if (addr == MOD_MAIN_BASE + 0x109b30ull && x0) {
            static unsigned n;
            if (n++ % 300 == 0) {
                const uint8_t *t = (const uint8_t *)(uintptr_t)x0;
                uint64_t gd = (uint64_t)x0 - 0x58480;
                rt_log("res probe: detector #%u flags %#x c28 %u c34 %u f20 %.1f f24 %.1f f2c %.1f f30 %.1f | gd506d8 %.1f",
                       n, *(const uint32_t *)(t + 0x18), *(const uint32_t *)(t + 0x28), *(const uint32_t *)(t + 0x34),
                       (double)*(const float *)(t + 0x20), (double)*(const float *)(t + 0x24),
                       (double)*(const float *)(t + 0x2c), (double)*(const float *)(t + 0x30),
                       (double)*(const float *)(uintptr_t)(gd + 0x506d8));
            }
            return;
        }
        if (addr == MOD_MAIN_BASE + 0x104740ull && x0) {
            static unsigned n;
            if (n++ % 300 == 0) {
                const float *o = (const float *)(uintptr_t)x0;
                uint64_t gd = (uint64_t)x0 - 0x506c0;
                const uint8_t *buf = *(const uint8_t *const *)(uintptr_t)(gd + 0x28);
                int32_t cnt = *(const int32_t *)(uintptr_t)(gd + 0x30), head = *(const int32_t *)(uintptr_t)(gd + 0x34);
                const float *smp = buf ? (const float *)(buf + 0xcc * (uint32_t)head) : 0;
                if (smp) rt_log("res probe: newest sample +98 %.3f %.3f %.3f +a4 %.3f %.3f %.3f",
                                (double)smp[0x98 / 4], (double)smp[0x9c / 4], (double)smp[0xa0 / 4], (double)smp[0xa4 / 4],
                                (double)smp[0xa8 / 4], (double)smp[0xac / 4]);
                rt_log("res probe: angle obj +18 %.2f +70 %.3f %.3f %.3f +7c %.3f %.3f %.3f | hist %p n %d head %d s %.3f %.3f %.3f",
                       (double)o[6], (double)o[0x1c], (double)o[0x1d], (double)o[0x1e], (double)o[0x1f], (double)o[0x20],
                       (double)o[0x21], (const void *)buf, cnt, head, smp ? (double)smp[0] : 0.0, smp ? (double)smp[1] : 0.0,
                       smp ? (double)smp[2] : 0.0);
            }
        }
        if (addr == MOD_MAIN_BASE + 0xf7830ull && x0) {
            static unsigned n;
            if (n++ % 300 == 0) {
                const uint8_t *g = (const uint8_t *)(uintptr_t)x0;
                const uint8_t *c = *(const uint8_t *const *)(g + 8);
                int32_t idx = *(const int32_t *)(g + 0x4fb60);
                if (c && *(const uint64_t *)(c + 0xc20)) {
                    const uint64_t *vt = *(const uint64_t *const *)(uintptr_t)*(const uint64_t *)(c + 0xc20);
                    rt_log("res probe: sub vtable main+%#llx slot6 main+%#llx", (unsigned long long)((uint64_t)vt - MOD_MAIN_BASE),
                           (unsigned long long)(vt[6] - MOD_MAIN_BASE));
                }
                if (c) {
                    const uint64_t *vt = *(const uint64_t *const *)c;
                    rt_log("res probe: ctl vtable main+%#llx: %#llx %#llx %#llx %#llx %#llx %#llx %#llx %#llx", (unsigned long long)((uint64_t)vt - MOD_MAIN_BASE),
                           (unsigned long long)(vt[0] - MOD_MAIN_BASE), (unsigned long long)(vt[1] - MOD_MAIN_BASE),
                           (unsigned long long)(vt[2] - MOD_MAIN_BASE), (unsigned long long)(vt[3] - MOD_MAIN_BASE),
                           (unsigned long long)(vt[4] - MOD_MAIN_BASE), (unsigned long long)(vt[5] - MOD_MAIN_BASE),
                           (unsigned long long)(vt[6] - MOD_MAIN_BASE), (unsigned long long)(vt[7] - MOD_MAIN_BASE));
                    const float *f = (const float *)(c + 0x154);
                    rt_log("res probe: ctl +154 %.2f %.2f %.2f %.2f %.2f %.2f | +1fc %.2f %.2f %.2f %.2f | +10b0 %d +10a8 %lld",
                           f[0], f[1], f[2], f[3], f[4], f[5], f[0x2a], f[0x2b], f[0x2c], f[0x2d],
                           *(const int32_t *)(c + 0x10b0), (long long)*(const int64_t *)(c + 0x10a8));
                }
                if (c) rt_log("res probe: ctl bdc %d bd4 %d 148 %d sub17c %#x", *(const int32_t *)(c + 0xbdc),
                              *(const int32_t *)(c + 0xbd4), *(const int32_t *)(c + 0x148),
                              (*(const uint8_t *const *)(c + 0xc20))[0x17c]);
                rt_log("res probe: history push: ctl %p idx %d new %d/%d sub %p | +98 %u +9c %u",
                       (const void *)c, idx, c ? *(const int32_t *)(c + 0x14c) : -1, c ? *(const int32_t *)(c + 0x150) : -1,
                       c ? *(const void *const *)(c + 0xc20) : 0, c ? *(const uint32_t *)(c + 0x98) : 0,
                       c ? *(const uint32_t *)(c + 0x9c) : 0);
            }
            return;
        }
        if (addr == MOD_MAIN_BASE + 0xf3c0d0ull) {
            static uint64_t seen[24];
            static unsigned n;
            uint64_t lr = res_hit_lr;
            unsigned i = 0;
            for (; i < n; i++)
                if (seen[i] == lr) break;
            if (i == n && n < 24) {
                seen[n++] = lr;
                const float *v = (const float *)(uintptr_t)x0;
                const float *b = (const float *)(uintptr_t)res_hit_x2;
                rt_log("res probe: viewport apply from main+%#llx: rect %g,%g..%g,%g type %u | buffer virt %gx%g phys %g,%g..%g,%g",
                       (unsigned long long)(lr - MOD_MAIN_BASE), v[2], v[3], v[4], v[5], *(const uint32_t *)(uintptr_t)(x0 + 0x18),
                       b[2], b[3], b[4], b[5], b[6], b[7]);
            }
            return;
        }
        if (addr == MOD_MAIN_BASE + 0x11a6510ull) {
            static unsigned n;
            if (n++ < 6) {
                uint64_t h = (uint64_t)res_hit_x3;
                const uint64_t *w = (const uint64_t *)(uintptr_t)h;
                rt_log("res probe: 11a6510 heap %#llx words %#llx %#llx %#llx %#llx %#llx %#llx %#llx %#llx", (unsigned long long)h,
                       (unsigned long long)w[0], (unsigned long long)w[1], (unsigned long long)w[2], (unsigned long long)w[3],
                       (unsigned long long)w[4], (unsigned long long)w[5], (unsigned long long)w[6], (unsigned long long)w[7]);
                for (int k = 2; k < 16; k++) {
                    uint64_t p = w[k];
                    if (p >= 0x7000000000ull && p < 0x7004000000ull) {
                        const char *s = (const char *)(uintptr_t)p;
                        if (s[0] > 32 && s[0] < 127) rt_log("res probe:   +%#x -> \"%.40s\"", k * 8, s);
                    }
                }
            }
            return;
        }
        if (addr == MOD_MAIN_BASE + 0x1266190ull || addr == MOD_MAIN_BASE + 0xeff2c0ull) {
            static uint64_t conv;
            static unsigned n;
            if (addr == MOD_MAIN_BASE + 0xeff2c0ull) { if (n < 40) rt_log("res probe: seq read-states"); return; }
            if (!conv && x0 == 0x1373e2f48ull) conv = 0x1373e2598ull;
            if (conv && x0 == 0x1373e2f48ull && n++ < 40)
                rt_log("res probe: seq ctl-update, converter count %d last %lld", *(const int32_t *)(uintptr_t)(conv + 0x4b0),
                       (long long)*(const int64_t *)(uintptr_t)(conv + 0x4a8));
            return;
        }
        if (addr == MOD_MAIN_BASE + 0xf510d0ull && x0) {
            static unsigned m;
            if (x0 == 0x1373e2598ull && m++ < 40) rt_log("res probe: seq converter");
            static unsigned n;
            const uint8_t *o0 = (const uint8_t *)(uintptr_t)x0;
            const uint8_t *sb0 = *(const uint8_t *const *)(o0 + 0x20);
            if (sb0 && *(const int32_t *)(sb0 + 0x178) == 1 && n++ % 120 == 0) {
                const uint8_t *o = (const uint8_t *)(uintptr_t)x0;
                const uint8_t *sb = *(const uint8_t *const *)(o + 0x20);
                rt_log("res probe: converter %p sub %p type %u player %d | 4a8 %lld 4b0 %d 4b4 %u 4b7 %u",
                       (const void *)o, (const void *)sb, sb ? sb[0x17d] : 99, sb ? *(const int32_t *)(sb + 0x178) : -9,
                       (long long)*(const int64_t *)(o + 0x4a8), *(const int32_t *)(o + 0x4b0), o[0x4b4], o[0x4b7]);
            }
            return;
        }
        if (addr == MOD_MAIN_BASE + 0x84a330ull) {
            static unsigned said;
            if (said++ < 30)
                rt_log("res probe: assert-ish call w0 %#x w1 %u", (unsigned)x0, (unsigned)x1);
            return;
        }
        if (addr == MOD_MAIN_BASE + 0x1587540ull || addr == MOD_MAIN_BASE + 0x15879b0ull) {
            static unsigned said;
            if (said++ < 30)
                rt_log("res probe: hidbus helper main+%#llx", (unsigned long long)(addr - MOD_MAIN_BASE));
            return;
        }
        if (addr == MOD_MAIN_BASE + 0x84ea90ull && x1) {
            static unsigned said;
            if (said++ < 40)
                rt_log("res probe: event flag %u set", *(const uint32_t *)(uintptr_t)x1);
            return;
        }
        for (unsigned i = 0; i < sizeof rc / sizeof *rc; i++)
            if (addr == MOD_MAIN_BASE + rc[i]) {
                unsigned hc = ++rc_hits[i];
                if (hc <= 2 || hc == 10 || hc == 100 || hc == 1000 || hc == 5000) {
                    rt_log("res probe: ring-con main+%#llx hit %u (x0 %#llx, x1 %#llx) called from main+%#llx", (unsigned long long)rc[i], hc,
                           (unsigned long long)x0, (unsigned long long)x1, (unsigned long long)(res_hit_lr - MOD_MAIN_BASE));
                    if (rc[i] == 0x10c930 && x0) {
                        // The state machine's own fields: the player index (+0x50), the style it waits to see at
                        // +0x10 (it needs 4, a Joy-Con pair) and its state (+0x184, 1 is waiting).
                        const uint32_t *o = (const uint32_t *)(uintptr_t)x0;
                        rt_log("res probe: ring-con object: +0x10 %u, +0x50 %u, +0x184 %u", o[4], o[0x14], o[0x61]);
                    }
                }
                return;
            }
        if (hits[slot]++ < 3) {
            // The render display keeps the size it was given as two floats at +0x6b8, and makes its targets from
            // them (main+0xfed840): reading them here says what the size patch actually left behind.
            const float *size = (const float *)(uintptr_t)(x0 + 0x6b8);
            rt_log("res probe: main+%#llx (x0 %#llx, +0x6b8 %.0fx%.0f)", (unsigned long long)(addr - MOD_MAIN_BASE),
                   (unsigned long long)x0, (double)size[0], (double)size[1]);
        }
    }
    if (addr != SET_RENDER_SIZE) return;
    renderer = x0;
    g_fnprof = 0;
    rt_log("resolution: renderer at %#llx; the scene size can change while the game runs", (unsigned long long)x0);
}

void res_present(Cpu *c) {
    // Should the game set its render size before res_init or never, the hook (FN_ENTER of the hooked functions,
    // recomp/patches-v143.txt `hook`) stops after 1800 presents (half a minute at 60 fps) and modes change at the
    // next start.
    static unsigned waited;
    // Ring Fit keeps its hooks for the whole run: the game re-creates its render display long after the half
    // minute below, and an unhooked re-creation puts the frame back at the game's own size (res_fn_hit).
    if (g_fnprof && !agl_display && !renderer && ++waited == 1800) {
        g_fnprof = 0;
        rt_log("resolution: the game's render size setup was not seen; DLSS modes change at the next start");
    }
    if (!size_pending || !renderer) return;
    size_pending = 0;
    Cpu keep = *c;   // the guest's registers as at the present call: the setup runs as if it never happened
    rt_call(c, SET_RENDER_SIZE, 2, (uint64_t)renderer, (uint64_t)1);
    memcpy(c->x, keep.x, sizeof c->x);
    memcpy(c->v, keep.v, sizeof c->v);
    c->nzcv = keep.nzcv, c->fpsr = keep.fpsr;
    rt_log("resolution: the game set the scene size %ux%u", R.sw, R.sh);
}

int res_dlss_mode(const char *m) {
    decide();
    double k = dlss_share(m);
    if (k == R.dlss_k || !R.on) return 0;
    if (!RT_V143 || !renderer) {
        rt_log("resolution: DLSS %s takes effect at the next start (the game set its render size already)", m);
        return 0;
    }
    R.dlss_k = k;
    unsigned w, h;
    scene_for(k ? k : R.base_k, &w, &h);
    if (w == R.sw && h == R.sh) return 0;
    double s = scene_scale();
    float sc[2] = {(float)(w / s), (float)(h / s)};
    memcpy((uint8_t *)rt_patch_page() + 16, sc, sizeof sc);
    R.sw = w, R.sh = h;
    size_pending = 1;
    rt_log("resolution: DLSS %s: scene %ux%u", m, w, h);
    return 1;
}

void res_sizes(unsigned out[2], unsigned scene[2]) {
    decide();
    out[0] = R.on ? R.ow : BASE_W, out[1] = R.on ? R.oh : BASE_H;
    scene[0] = R.on ? R.sw : SCENE_W, scene[1] = R.on ? R.sh : SCENE_H;
}
