/* hwmon.s5p - device monitor page (DC-S5D, MC801 V2.90)
 *
 * One Luminol page「设备状态」with live read-only rows, refreshed once a second
 * while the page is on screen (nothing runs when the menu is closed, no hooks):
 *
 *   电量（估算）  约 95 %      电池电压  8.30 V
 *   主板温度      44 °C        机身温度  36 °C
 *   电池温度      32 °C        充电后拍摄  128 张
 *
 * Battery voltage: u16 pack voltage in 10 mV at 0x062A9200, written by the
 * stock battery task (0x064495BE: ldr r4,=0x062A9200; ldrh r1,[r4]); read
 * 8.41 V right after a full charge. The stock firmware has no fine battery
 * percentage: it compares the filtered voltage with a few thresholds (table at
 * 0x06319000), and PTP BatteryLevel (0x5001) stayed at 100 % from 8.41 V down
 * to 8.30 V. The level shown here is an estimate ("curve compensation"):
 *   - sampled at most once a second;
 *   - exponential smoothing (1/8 per sample) against short load dips;
 *     restarts from the raw value after a 30 s gap;
 *   - piecewise-linear under-load discharge curve anchored directly to the
 *     stock DC-S5 V2.90 ROM battery table at 0x063194C0 / 0x06319420
 *     (8.40 V = 100 %, 8.04 V = 80 %, 7.73 V = 60 %, 7.42 V = 40 %,
 *      7.12 V = 20 %, 6.76 V = 5 % red warning, 6.56 V = 0 % cutoff);
 *   - the shown value follows drops at once but only rises after a 3 % jump.
 *   It reads low under heavy load (recording, burst) and in the cold.
 *
 * Temperatures:
 *   主板  NTC ADC 0x08C9A3FC (overheat channel the stock governor reads,
 *         0x06F1C87C holds this address), converted with the stock 8-segment
 *         NTC table at 0x06F48D84 (read from firmware, not copied);
 *   机身  higher of the two body NTC channels 0x08C9A42A / 0x08C9A42C, same table;
 *   电池  battery temperature in kelvin, u16 at 0x062A9226.
 * 充电后拍摄 (photos since the last charge): the stock still counter at
 * 0x062BF004 (incremented by 0x0657A57A, saturating; counts photos only, not
 * movies; kept across power cycles) minus a baseline saved with Core KV.
 * A charge cannot be seen directly (the camera is off while charging), so:
 *   - a heartbeat tick samples the battery every 10 s (1/8 smoothing) and
 *     keeps the lowest level seen ("vmin", saved when it falls by 0.10 V,
 *     never while recording or right after a shot);
 *   - 5 s after power-on, a resting voltage at least 0.30 V above vmin counts
 *     as a charge (or a fuller battery): the baseline becomes the current
 *     count. Small top-ups below 0.30 V are not detected.
 *
 * Code, literals and the NTC table are fingerprint-checked at init; on a
 * mismatch every row shows "未启用(固件不匹配)". No FPU, no heap.
 *
 * Credit: the temperature and battery-voltage locations and the NTC table
 * were first found by iamydp for the cinhud status bar; checked again on a
 * DC-S5D before use here.
 */
#include <stddef.h>
#include <stdint.h>
#include "s5_plugin_abi.h"
#include "common/s5_common.h"

#define FOURCC_HWMN     0x4E4D5748u /* "HWMN" */
#define COUNT_OF(a)     (sizeof(a) / sizeof((a)[0]))

#define VA_BATT_10MV    0x062A9200u
#define VA_TICK_MS      0x08AB6394u /* RTOS 1 ms tick */
#define VA_NTC_MAIN     0x08C9A3FCu
#define VA_NTC_BODY1    0x08C9A42Cu
#define VA_NTC_BODY2    0x08C9A42Au
#define VA_BATT_K       0x062A9226u
#define VA_NTC_TABLE    0x06F48D84u /* 8 x { s16 lo, hi, slope, off } */
#define VA_SHOT_COUNT   0x062BF004u /* u32 stock still counter */
#define VA_MOVIE_REC    0x0B3939D8u /* u8: 1 while recording */
#define VA_VA_MODE_U8   0x08AA0CA7u /* 1=Rec/LV, 2=Playback */
#define VA_OSD_BASE     0x0B392E90u
#define VA_OSD_SCR_ID   0x0B392E98u /* 0x1001=LiveView */

#define BOOT_CHECK_MS   5000u
#define TRACK_MS        10000u
#define CHARGE_RISE     30u         /* 0.30 V */
#define VMIN_STEP       10u         /* save vmin every 0.10 V drop */

#define SAMPLE_MS       1000u
#define RESTART_MS      30000u
#define RISE_PCT        3

typedef struct { uint32_t va; uint8_t n; uint16_t hw[4]; } BtPrint;

static const BtPrint s_prints[] = {
    { 0x064495BEu, 2u, { 0x4C3Bu, 0x6A68u } }, /* ldr r4,=lit ; ldr r0,[r5,#36] */
    { 0x064495C4u, 1u, { 0x8821u } },          /* ldrh r1,[r4,#0] (pack voltage) */
    { 0x064496ACu, 2u, { 0x9200u, 0x062Au } }, /* literal 0x062A9200 */
    { 0x06F1C87Cu, 2u, { 0xA3FCu, 0x08C9u } }, /* literal 0x08C9A3FC (main NTC) */
    { 0x06715C6Cu, 2u, { 0x9222u, 0x062Au } }, /* literal 0x062A9222 (temperature block) */
    { 0x06F48D84u, 4u, { 0x0000u, 0x0068u, 0xFDA8u, 0x01ABu } }, /* NTC table seg 0 */
    { 0x06F48DBCu, 4u, { 0x0358u, 0x03FFu, 0xFF09u, 0x01DBu } }, /* NTC table seg 7 */
    { 0x0657A57Au, 4u, { 0x499Bu, 0x6848u, 0x1C43u, 0xD001u } }, /* ldr r1,=lit; ldr r0,[r1,#4]; adds; beq */
    { 0x0657A582u, 2u, { 0x1C40u, 0x6048u } },                   /* adds r0,#1; str r0,[r1,#4] */
    { 0x0657A7E8u, 2u, { 0xF000u, 0x062Bu } },                   /* literal 0x062BF000 */
};

/* Pack voltage (10 mV) -> percent, descending.
 * Anchored directly to stock MC801 V2.90 under-load battery table @ 0x063194C0
 * & bar hysteresis table @ 0x06319420 (79/59/39/19/4%):
 *   80% = 8.04 V, 60% = 7.73 V, 40% = 7.42 V, 20% = 7.12 V, 5% (red) = 6.76 V, 0% (cutoff) = 6.56 V. */
static const uint16_t k_mv[]  = { 840, 822, 804, 788, 773, 757, 742, 727, 712, 694, 676, 656 };
static const uint8_t  k_pct[] = { 100,  90,  80,  70,  60,  50,  40,  30,  20,  12,   5,   0 };

static uint8_t  s_fw_ok;
static uint8_t  s_have;
static uint32_t s_last_ms;
static uint32_t s_ema16;    /* smoothed voltage, 10 mV << 4 */
static int32_t  s_shown = -1;

static const S5CoreApi *s_api;
static S5KvHandle s_kv = S5_KV_INVALID_HANDLE;
static S5UiHandle s_hud = S5_UI_INVALID_HANDLE;
static int32_t  s_osd_pct = 1; /* Live View Sony-style battery % overlay (default ON) */
static uint8_t  s_started;
static uint32_t s_next_ms;     /* next heartbeat work */
static uint8_t  s_cnt_ready;   /* baseline known */
static uint8_t  s_dirty;
static uint32_t s_base;        /* still count at the last charge */
static uint32_t s_vmin;        /* lowest smoothed voltage since then, 10 mV */
static uint32_t s_vmin_saved;
static uint32_t s_trk16;       /* 10 s smoothed voltage, 10 mV << 4 */
static uint32_t s_last_cnt;
static uint32_t s_cnt_ms;      /* when the count last changed */

static uint32_t now_ms(void) { return *(const volatile uint32_t *)(uintptr_t)VA_TICK_MS; }

static uint32_t raw_10mv(void) {
    uint32_t v = *(const volatile uint16_t *)(uintptr_t)VA_BATT_10MV;
    return (v >= 500u && v <= 900u) ? v : 0u;
}

static int32_t curve_pct(uint32_t v16) {
    if (v16 >= (uint32_t)k_mv[0] << 4) return 100;
    for (uint32_t i = 1u; i < COUNT_OF(k_mv); ++i) {
        uint32_t lo = (uint32_t)k_mv[i] << 4;
        if (v16 >= lo) {
            uint32_t hi = (uint32_t)k_mv[i - 1u] << 4;
            int32_t p = k_pct[i] + (int32_t)(((v16 - lo) * (uint32_t)(k_pct[i - 1u] - k_pct[i]) + (hi - lo) / 2u) / (hi - lo));
            return p;
        }
    }
    return 0;
}

/* Called from both format callbacks; samples at most once per SAMPLE_MS. */
static void update(void) {
    uint32_t t = now_ms();
    if (s_have && (t - s_last_ms) < SAMPLE_MS) return;
    uint32_t v = raw_10mv();
    if (!v) { s_have = 0u; s_shown = -1; return; }
    if (!s_have || (t - s_last_ms) > RESTART_MS) {
        s_ema16 = v << 4;
        s_shown = -1;
    } else {
        int32_t d = (int32_t)(v << 4) - (int32_t)s_ema16;
        s_ema16 = (uint32_t)((int32_t)s_ema16 + (d >= 0 ? (d + 7) / 8 : (d - 7) / 8));
    }
    s_have = 1u;
    s_last_ms = t;
    int32_t p = curve_pct(s_ema16);
    if (s_shown < 0 || p < s_shown || p >= s_shown + RISE_PCT) s_shown = p;
}

static void fmt_pct(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    uint32_t pos = 0u;
    buf[0] = '\0';
    if (!s_fw_ok) { s5_str_append(buf, &pos, cap, S5_L("Off: firmware mismatch", "固件版本不符，未启用")); return; }
    update();
    if (s_shown < 0) { s5_str_append(buf, &pos, cap, "--"); return; }
    s5_str_append(buf, &pos, cap, S5_L("~", "约 "));
    s5_str_append_u32(buf, &pos, cap, (uint32_t)s_shown);
    s5_str_append(buf, &pos, cap, "%");
}

static void fmt_volt(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    uint32_t pos = 0u;
    buf[0] = '\0';
    if (!s_fw_ok) { s5_str_append(buf, &pos, cap, "--"); return; }
    update();
    uint32_t v = raw_10mv();
    if (!v) { s5_str_append(buf, &pos, cap, "--"); return; }
    s5_str_append_u32(buf, &pos, cap, v / 100u);
    s5_str_append_ch(buf, &pos, cap, '.');
    s5_str_append_ch(buf, &pos, cap, (char)('0' + (v / 10u) % 10u));
    s5_str_append_ch(buf, &pos, cap, (char)('0' + v % 10u));
    s5_str_append(buf, &pos, cap, " V");
}

/* Stock NTC table: 0.1 K = adc * slope / 100 + off * 10. */
static int ntc_c(uint32_t va, int32_t *out) {
    uint32_t adc = *(const volatile uint16_t *)(uintptr_t)va;
    if (adc < 1u || adc > 1022u) return 0;
    const volatile int16_t *t = (const volatile int16_t *)(uintptr_t)VA_NTC_TABLE;
    for (uint32_t i = 0u; i < 8u; ++i, t += 4) {
        if ((int32_t)adc > t[0] && (int32_t)adc <= t[1]) {
            int32_t dc = (int32_t)adc * t[2] / 100 + t[3] * 10 - 2730;
            int32_t c = dc >= 0 ? (dc + 5) / 10 : (dc - 5) / 10;
            if (c < -30 || c > 125) return 0;
            *out = c;
            return 1;
        }
    }
    return 0;
}

static void put_c(char *buf, uint32_t cap, int ok, int32_t c) {
    uint32_t pos = 0u;
    buf[0] = '\0';
    if (!s_fw_ok) { s5_str_append(buf, &pos, cap, "--"); return; }
    if (!ok) { s5_str_append(buf, &pos, cap, "--"); return; }
    s5_str_append_i32(buf, &pos, cap, c);
    s5_str_append(buf, &pos, cap, "°C");
}

static void fmt_main(void *ctx, char *buf, uint32_t cap) {
    (void)ctx; int32_t c = 0; int ok = s_fw_ok && ntc_c(VA_NTC_MAIN, &c); put_c(buf, cap, ok, c);
}

static void fmt_body(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    int32_t a = 0, b = 0;
    int oa = s_fw_ok && ntc_c(VA_NTC_BODY1, &a), ob = s_fw_ok && ntc_c(VA_NTC_BODY2, &b);
    put_c(buf, cap, oa || ob, (oa && ob) ? (a > b ? a : b) : (oa ? a : b));
}

static void fmt_batt_t(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    uint32_t k = *(const volatile uint16_t *)(uintptr_t)VA_BATT_K;
    int ok = s_fw_ok && k >= 243u && k <= 398u;
    put_c(buf, cap, ok, (int32_t)k - 273);
}

static uint32_t shot_count(void) { return *(const volatile uint32_t *)(uintptr_t)VA_SHOT_COUNT; }

static void fmt_shots(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    uint32_t pos = 0u;
    buf[0] = '\0';
    if (!s_fw_ok || !s_cnt_ready) { s5_str_append(buf, &pos, cap, "--"); return; }
    uint32_t c = shot_count();
    s5_str_append_u32(buf, &pos, cap, c >= s_base ? c - s_base : c);
    s5_str_append(buf, &pos, cap, S5_L(" shots", " 张"));
}

static void save_state(uint32_t now) {
    if (s_kv == S5_KV_INVALID_HANDLE || !s_dirty) return;
    if (*(const volatile uint8_t *)(uintptr_t)VA_MOVIE_REC != 0u) return;
    if ((now - s_cnt_ms) < TRACK_MS) return;          /* a shot was just taken */
    if (s_api->kv_set_u32(s_kv, "base", s_base) == S5_KV_OK &&
        s_api->kv_set_u32(s_kv, "vmin", s_vmin) == S5_KV_OK &&
        s_api->kv_flush() == S5_KV_OK) {
        s_dirty = 0u;
        s_vmin_saved = s_vmin;
    }
}

static int hw_is_clean_lv(void);

/* Heartbeat (~20 ms on uiTSK): real work only every 10 s. */
static void hw_tick(void *ctx, uint32_t now) {
    (void)ctx;
    if (!s_started) { s_started = 1u; s_next_ms = now + BOOT_CHECK_MS; s_cnt_ms = now; return; }
    if ((int32_t)(now - s_next_ms) < 0) return;
    s_next_ms = now + TRACK_MS;
    uint32_t c = shot_count();
    if (c != s_last_cnt) { s_last_cnt = c; s_cnt_ms = now; }
    uint32_t v = raw_10mv();
    if (!v) return;
    if (!s_cnt_ready) {                                /* first run, >= 5 s after init */
        uint32_t base = 0u, vmin = 0u;
        int have = s_kv != S5_KV_INVALID_HANDLE &&
                   s_api->kv_get_u32(s_kv, "base", &base) == S5_KV_OK &&
                   s_api->kv_get_u32(s_kv, "vmin", &vmin) == S5_KV_OK;
        if (!have || v >= vmin + CHARGE_RISE || c < base) {
            s_base = c; s_vmin = v; s_dirty = 1u;
            if (s_api->log_str) s_api->log_str(have ? "[hwmon] charge detected: shot count restarts\n"
                                                    : "[hwmon] first run: shot count starts\n");
        } else {
            s_base = base; s_vmin = vmin; s_vmin_saved = vmin;
        }
        s_trk16 = v << 4;
        s_cnt_ready = 1u;
        s_cnt_ms = now - TRACK_MS;
    } else {
        int32_t d = (int32_t)(v << 4) - (int32_t)s_trk16;
        s_trk16 = (uint32_t)((int32_t)s_trk16 + (d >= 0 ? (d + 7) / 8 : (d - 7) / 8));
        uint32_t t = s_trk16 >> 4;
        if (t < s_vmin) s_vmin = t;
        if (s_vmin + VMIN_STEP <= s_vmin_saved) s_dirty = 1u;
        if (c < s_base) { s_base = c; s_dirty = 1u; }
    }
    save_state(now);
    /* P1-16: Event-driven HUD redraw — only wake GPU when displayed % actually changes! */
    if (s_osd_pct && s_hud >= 0 && hw_is_clean_lv()) {
        int32_t prev = s_shown;
        update();
        if (s_shown != prev && s_api && s_api->ui_invalidate)
            s_api->ui_invalidate();
    }
}

/* ========================= Sony-Style Live View Battery % HUD ========================= */

static inline uint8_t hw_rd8(uint32_t va) { return *(const volatile uint8_t *)(uintptr_t)va; }
static inline uint16_t hw_rd16(uint32_t va) { return *(const volatile uint16_t *)(uintptr_t)va; }

static int hw_is_clean_lv(void) {
    if (s_api && s_api->ui_is_open && s_api->ui_is_open()) return 0;
    if (hw_rd8(VA_VA_MODE_U8) == 2u) return 0;
    if (hw_rd16(VA_OSD_SCR_ID) != 0x1001u) return 0;
    if (hw_rd8(VA_OSD_BASE + 0u) != 0u || hw_rd8(VA_OSD_BASE + 1u) != 0u ||
        hw_rd8(VA_OSD_BASE + 2u) != 0u) return 0;
    if (hw_rd16(VA_OSD_BASE + 4u) != 0u) return 0;
    if (hw_rd8(VA_OSD_BASE + 0x43u) != 0u || hw_rd8(VA_OSD_BASE + 0x44u) != 0u) return 0;
    return 1;
}

/* Single-path S5_GFX_NATIVE_OSD_TEXT when Core has it (88.9% fewer FDL path constructions). */
static void hw_draw_osd(int32_t x, int32_t y, uint32_t col, const char *txt) {
    if (s_api->struct_size >= (uint32_t)(offsetof(S5CoreApi, gfx_draw_native) + sizeof(s_api->gfx_draw_native)) &&
        s_api->gfx_draw_native)
        s_api->gfx_draw_native(S5_GFX_NATIVE_OSD_TEXT, x, y, 6, (int32_t)col, (uint32_t)(uintptr_t)txt);
    else
        s_api->gfx_draw_text(x, y, 6u, col, txt);
}

static void hw_hud_render(void *ctx, int32_t vp_w, int32_t vp_h) {
    (void)ctx;
    if (!s_fw_ok || !s_osd_pct || !s_api || !s_api->gfx_draw_text) return;
    if (vp_w < 320 || vp_h < 240 || !hw_is_clean_lv()) return;

    update();
    if (s_shown < 0) return;

    char txt[8];
    uint32_t pos = 0u;
    txt[0] = '\0';
    s5_str_append_u32(txt, &pos, sizeof(txt), (uint32_t)s_shown);
    s5_str_append_ch(txt, &pos, sizeof(txt), '%');

    /* Style 6 (S5_FDL_SIZE_S5_TICK = 27u): compact Sony-style numerals, clear of AF box. */
    int32_t tw = (s_api->gfx_measure_text) ? s_api->gfx_measure_text(6u, txt) : (int32_t)(pos * 10u);
    if (tw <= 0) tw = (int32_t)(pos * 10u);

    int32_t x = vp_w - tw - 4;
    int32_t y = vp_h - 62;
    uint32_t col = (s_shown <= 15) ? S5_UI_COL_RED : S5_UI_COL_WHITE;
    if (s_shown < 100) {
        hw_draw_osd(x, y, col, txt);
        return;
    }
    /* "100%" only just fits right of the stock USB-power plug icon (x 892..903 of 960):
     * use the right margin and close up the wide gap after the "1". */
    int32_t w1 = (s_api->gfx_measure_text) ? s_api->gfx_measure_text(6u, "1") : 10;
    hw_draw_osd(x + 5 + 3, y, col, "1");
    hw_draw_osd(x + 5 + w1, y, col, "00%");
}

static int32_t get_osd_pct(void *ctx) { (void)ctx; return s_osd_pct; }
static void set_osd_pct(void *ctx, int32_t v) {
    (void)ctx;
    s_osd_pct = v ? 1 : 0;
    if (s_api && s_hud >= 0 && s_api->ui_set_hud_visible)
        (void)s_api->ui_set_hud_visible(s_hud, s_osd_pct);
}

static void hw_on_deinit(void) {
    if (s_api && s_hud >= 0 && s_api->ui_set_hud_visible) {
        (void)s_api->ui_set_hud_visible(s_hud, 0);
        s_hud = S5_UI_INVALID_HANDLE;
    }
}

static int fw_verify(void) {
    for (uint32_t i = 0u; i < COUNT_OF(s_prints); ++i) {
        const volatile uint16_t *m = (const volatile uint16_t *)(uintptr_t)s_prints[i].va;
        for (uint32_t k = 0u; k < s_prints[i].n; ++k)
            if (m[k] != s_prints[i].hw[k]) return 0;
    }
    return 1;
}

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api) {
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR || !api->ui_add_l1_tab || !api->ui_register_item)
        return -1;
    s_api = api;
    s_fw_ok = fw_verify() ? 1u : 0u;
    s_have = 0u;
    s_shown = -1;
    s_osd_pct = 1;
    s_hud = S5_UI_INVALID_HANDLE;
    s_cnt_ready = 0u;
    s_dirty = 0u;
    s_started = 0u;
    s_last_cnt = s_fw_ok ? shot_count() : 0u;
    s_kv = (api->kv_open_self) ? api->kv_open_self() : S5_KV_INVALID_HANDLE;
    if (api->struct_size >= (uint32_t)(offsetof(S5CoreApi, register_deinit) + sizeof(api->register_deinit)) &&
        api->register_deinit)
        (void)api->register_deinit(hw_on_deinit);
    if (s_fw_ok && api->struct_size >= (uint32_t)(offsetof(S5CoreApi, tick_add) + sizeof(api->tick_add)) &&
        api->tick_add && s_kv != S5_KV_INVALID_HANDLE)
        (void)api->tick_add(hw_tick, 0);

    if (s_fw_ok && api->ui_register_hud) {
        static const S5UiHudSpec hud_spec = {
            .plugin_fourcc = FOURCC_HWMN,
            .name          = "Battery % HUD",
            .refresh_ms    = 0u, /* P1-16: Event-driven (0 periodic GPU wakeups in idle Live View!) */
            .ctx           = 0,
            .on_render     = hw_hud_render,
            .on_key        = 0,
        };
        s_hud = api->ui_register_hud(&hud_spec);
        if (s_hud >= 0 && api->ui_set_hud_visible)
            (void)api->ui_set_hud_visible(s_hud, s_osd_pct);
    }

    S5UiHandle l1 = api->ui_add_l1_tab(S5_L("Camera Status", "设备状态"), FOURCC_HWMN);
    if (l1 < 0) return -10;
#define ROW(id, lbl, fn, hlp) { .plugin_fourcc = FOURCC_HWMN, .item_id = (id), .kind = S5_UI_INFO, \
        .flags = S5_UI_FLAG_LIVE, .refresh_ms = 1000u, .label = (lbl), .format_val = (fn), .help = (hlp) }
    static const S5UiItemSpec items[] = {
        {
            .plugin_fourcc = FOURCC_HWMN, .item_id = 7u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = S5_L("Battery % on Screen", "电量百分比显示"),
            .ctx = 0, .get_val = get_osd_pct, .set_val = set_osd_pct,
            .help = S5_L("Shows the battery level in % on the battery icon. Turns red at 15% or less.",
                         "在电池图标上显示剩余电量百分比，15% 以下变为红色。"),
        },
        ROW(1u, S5_L("Battery (estimated)", "剩余电量（估算）"), fmt_pct,
            S5_L("Estimated from the pack voltage with the camera's own level thresholds.",
                 "参照相机自身的电量分级，由电池电压估算得出。")),
        ROW(2u, S5_L("Battery Voltage", "电池电压"), fmt_volt, S5_L("Voltage of the battery pack. About 8.4 V when fully charged.",
                                       "电池组电压，充满时约为 8.4 V。")),
        ROW(3u, S5_L("Main Board Temp.", "主板温度"), fmt_main, S5_L("Sensor the camera uses for its overheat protection.", "相机过热保护所使用的温度传感器。")),
        ROW(4u, S5_L("Body Temp.", "机身温度"), fmt_body, S5_L("The higher of the two sensors inside the body.", "机身内两个温度传感器中较高的读数。")),
        ROW(5u, S5_L("Battery Temp.", "电池温度"), fmt_batt_t, S5_L("Battery Temp.", "电池温度")),
        ROW(6u, S5_L("Shots Since Charge", "充电后拍摄张数"), fmt_shots,
            S5_L("Photos taken since the last charge or battery change. Videos are not counted.",
                 "上次充电或更换电池后拍摄的照片张数，不含视频。")),
    };
#undef ROW
    for (uint32_t i = 0u; i < COUNT_OF(items); ++i)
        if (api->ui_register_item(l1, &items[i]) < 0) return -11 - (int)i;

    if (api->log_str)
        api->log_str(s_fw_ok ? "[hwmon] device monitor ready\n" : "[hwmon] fingerprint mismatch: inactive\n");
    return 0;
}
