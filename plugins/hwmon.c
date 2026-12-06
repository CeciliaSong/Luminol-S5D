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
 *   - piecewise-linear 2-cell Li-ion discharge curve (per cell 4.20 V = 100 %,
 *     3.84 V = 50 %, 3.69 V = 10 %, 3.40 V = 0 %): flat in the middle, steep at
 *     both ends, so a straight line would be badly off;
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

/* Pack voltage (10 mV) -> percent, descending. Per-cell open-circuit curve x2. */
static const uint16_t k_mv[]  = { 840, 830, 822, 816, 804, 796, 790, 782, 774, 770, 768,
                                  764, 760, 758, 754, 750, 746, 742, 738, 722, 680 };
static const uint8_t  k_pct[] = { 100,  95,  90,  85,  80,  75,  70,  65,  60,  55,  50,
                                   45,  40,  35,  30,  25,  20,  15,  10,   5,   0 };

static uint8_t  s_fw_ok;
static uint8_t  s_have;
static uint32_t s_last_ms;
static uint32_t s_ema16;    /* smoothed voltage, 10 mV << 4 */
static int32_t  s_shown = -1;

static const S5CoreApi *s_api;
static S5KvHandle s_kv = S5_KV_INVALID_HANDLE;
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
    if (!s_fw_ok) { s5_str_append(buf, &pos, cap, "未启用(固件不匹配)"); return; }
    update();
    if (s_shown < 0) { s5_str_append(buf, &pos, cap, "--"); return; }
    s5_str_append(buf, &pos, cap, "约 ");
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
    s5_str_append(buf, &pos, cap, " 张");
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
    s_cnt_ready = 0u;
    s_dirty = 0u;
    s_started = 0u;
    s_last_cnt = s_fw_ok ? shot_count() : 0u;
    s_kv = (api->kv_open_self) ? api->kv_open_self() : S5_KV_INVALID_HANDLE;
    if (s_fw_ok && api->struct_size >= (uint32_t)(offsetof(S5CoreApi, tick_add) + sizeof(api->tick_add)) &&
        api->tick_add && s_kv != S5_KV_INVALID_HANDLE)
        (void)api->tick_add(hw_tick, 0);

    S5UiHandle l1 = api->ui_add_l1_tab("设备状态", FOURCC_HWMN);
    if (l1 < 0) return -10;
#define ROW(id, lbl, fn, hlp) { .plugin_fourcc = FOURCC_HWMN, .item_id = (id), .kind = S5_UI_INFO, \
        .flags = S5_UI_FLAG_LIVE, .refresh_ms = 1000u, .label = (lbl), .format_val = (fn), .help = (hlp) }
    static const S5UiItemSpec items[] = {
        ROW(1u, "电量（估算）", fmt_pct,
            "原厂没有精确电量百分比，这里按电池电压和锂电池放电曲线估算。录像、连拍时电压被拉低，读数会偏低；待机一会儿后更准"),
        ROW(2u, "电池电压", fmt_volt, "电池组电压（两节锂电池串联），充满约 8.4 V"),
        ROW(3u, "主板温度", fmt_main, "原厂过热保护监测的主板温度传感器"),
        ROW(4u, "机身温度", fmt_body, "机身内两个温度传感器中较高的一个"),
        ROW(5u, "电池温度", fmt_batt_t, "电池温度"),
        ROW(6u, "充电后拍摄", fmt_shots,
            "上次充电后拍的照片张数，录像不算。开机时电压比之前最低时高出 0.3 V 以上就算充过电（或换了更满的电池），只充一点电不会重新计数"),
    };
#undef ROW
    for (uint32_t i = 0u; i < COUNT_OF(items); ++i)
        if (api->ui_register_item(l1, &items[i]) < 0) return -11 - (int)i;

    if (api->log_str)
        api->log_str(s_fw_ok ? "[hwmon] device monitor ready\n" : "[hwmon] fingerprint mismatch: inactive\n");
    return 0;
}
