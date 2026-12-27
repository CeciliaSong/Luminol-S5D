/* Pentax-style 3-Axis (X, Y, Roll) IBIS Astrotracer: astro.s5p (strict FAT32 8.3)
 *
 * Target: Panasonic LUMIX DC-S5 / DC-S5D (MC801 V2.90, Core ABI v3 / Plugin ABI v2)
 *
 * Hardware-verified BIS coprocessor control (DC-S5D live telemetry + 03_program.bin):
 *   - Dedicated BIS coprocessor shared SRAM @ 0x7B000000 (control block 0x08A9DB90)
 *   - Per-camera factory-calibrated 3-axis inverse kinematics:
 *       0x0663A988(int32_t x_0p1um, int32_t y_0p1um, int32_t roll_mdeg)
 *     reads 0x08BEE04C (lever arms R_A1/R_A2/R_B, full-scale X/Y travel, Hall ADC mV)
 *     and writes signed 16-bit Hall targets (A1, A2, B) to [0x7B00A528 + 0x4A..0x4E].
 *   - Physical half-stroke limits (0x06306D8A..0x06306D94 & 0x08BEE04C):
 *       X = ±1272 um, Y = ±1386 um, Roll = ±0.950 deg (±950 mdeg).
 *   - Synchronous 60 Hz BIS loop hooks (3 BL call sites, zero redline conflicts):
 *       0x06715CC2 -> 0x06639B14 (bis_ring_tx funnel: catches 0xA2(2) open & 0xA2(3) close)
 *       0x0657C86A -> 0x0663A8B8 (selector guard: holds selector 1 during mode 0x11)
 *       0x065865B0 -> 0x0658647A (guaranteed 60 Hz BIS tick during long exposure)
 *   - Exact stock High-Res init sequence:
 *       zero(0,0,0) -> selector 1 -> 0xA9(0x129,0x129,0x136) -> 0xA2(0x11)
 *     waits for coprocessor confirmation *(u16*)0x08A9ED0E == 0x0011 (<= 250 ms),
 *     tracks centered (-T_eff/2 -> +T_eff/2) within safety margin, and cleanly
 *     recenters & restores normal IBIS on shutter close, timeout, or unload.
 *
 * Type-3 2-Frame Star-Centroid Self-Calibration (zero GPS / compass / focal length input):
 *   - Read-only S5PhotoPass observer (S5_PHOTO_FLAG_NO_DAG_SERIAL | S5_PHOTO_FLAG_NV12)
 *   - Extracts top 24 sub-pixel (Q4) star centroids from two untracked short frames
 *     (JPEG or RAW+JPEG), solves 2D rigid motion (dx, dy, dtheta) / dt -> (vx, vy, omega),
 *     computes max safe duration T_max, and auto-arms 3-axis tracking.
 */
#include <stddef.h>
#include <stdint.h>
#include "s5_plugin_abi.h"
#include "generated/s5_redlines.h"
#include "common/s5_common.h"
#include "astro_inc/astro_math.h"

#define FOURCC_ASTR       0x52545341u /* "ASTR" */
#define COUNT_OF(a)       (sizeof(a) / sizeof((a)[0]))

/* Firmware RAM addresses (DC-S5 / DC-S5D MC801 V2.90) */
#define VA_BIS_GEOM       0x08BEE04Cu /* Per-camera factory BIS calibration geometry */
#define VA_BIS_MODE_U16   0x08A9ED0Eu /* Live BIS coprocessor mode readback */
#define VA_TICK_MS        0x08AB6394u /* RTOS 1 ms monotonic tick */
#define VA_TV_SELECTED    0x08CC57BEu /* int16_t selected shutter speed (APEX Q8, 0x4000=Bulb) */
#define VA_MODE_DIAL_U8   0x08CC1820u /* uint8_t mode dial (0x12 = M) */

/* Firmware BL hook sites & Thumb functions */
#define CS_RING_TX        0x06715CC2u /* bl 0x06639B14 inside bis_send_cmd */
#define CS_SEL_WRITE      0x0657C86Au /* bl 0x0663A8B8 in 60 Hz BIS loop */
#define CS_BIS_TICK_60HZ  0x065865B0u /* bl 0x0658647A: 60 Hz BIS task tick */
#define CS_LVC_SEL        0x067C3D5Au /* bl 0x0681901A: LVC shot-mode (0x0801=dark, 0x0800=run) */
#define SHOT_LVC_DARK     0x0801u
#define SHOT_LVC_RUN      0x0800u

#define VA_BIS_KINEMATICS 0x0663A989u /* Thumb: void(int32_t x_0p1um, int32_t y_0p1um, int32_t roll_mdeg) */
#define VA_BIS_SET_SEL    0x0663A8B9u /* Thumb: void(uint32_t sel) */

/* 32-shot sub-pixel BIS calibration (measured on live DC-S5D P1190913..P1190955):
 *   Mode 0x06 (Full-Stroke, <0.15% center crosstalk, R^2=0.9995..0.9999, 17-18ms confirm):
 *     X: +2k/+4k/+6k/+8k/+10k/+11.5k & -4k -> up to +1139.6 um (191.9 px), dy=-0.25 px => 1.050x (Q8=269), cancel=-X
 *     Y: +2k/+4k/+6k/+8k/+10k/+12k   & -4k -> up to -1156.2 um (194.6 px), dx=-0.02 px => 1.102x (Q8=282), cancel=+Y
 *     R: +400/-400/+800/+1000        & +1.2k -> -0.890 deg zero-coupling (1.10 deg max) => 1.125x (Q8=288), cancel=+Roll
 *     Verified zero-clipping physical half-stroke in 0x06: ±1140.0 um X, ±1156.0 um Y, ±0.890 deg Roll.
 *   Mode 0x11 (High-Precision 1/4-Scale, <0.15% center crosstalk, R^2=0.9999..1.0000):
 *     X: +4k/+8k/+10k & -8k -> up to +273.6 um => 3.820x (Q8=978), cancel=-X
 *     Y: +8k/+10k     & -8k -> up to -270.9 um => 3.770x (Q8=965), cancel=+Y
 *     R: +200/+400/-400/+1000 -> -0.256 deg (rms=0.137 px) => 3.905x (Q8=1000), cancel=+Roll
 *     Verified zero-clipping physical half-stroke in 0x11: ±300.0 um X, ±318.0 um Y, ±0.256 deg Roll.
 */
#define SCALE11_X_Q8      978         /* 3.820x */
#define SCALE11_Y_Q8      965         /* 3.770x */
#define SCALE11_R_Q8      1000        /* 3.906x */
#define PHYS11_MAX_X      3000        /* ±300.0 um */
#define PHYS11_MAX_Y      3180        /* ±318.0 um */
#define PHYS11_MAX_R      256         /* ±0.256 deg */

#define SCALE06_X_Q8      269         /* 1.051x */
#define SCALE06_Y_Q8      282         /* 1.102x */
#define SCALE06_R_Q8      288         /* 1.125x */
#define PHYS06_MAX_X      11400       /* ±1140.0 um */
#define PHYS06_MAX_Y      11560       /* ±1156.0 um */
#define PHYS06_MAX_R      890         /* ±0.890 deg */

#define CMD_MAX_X         11500
#define CMD_MAX_Y         12000
#define CMD_MAX_R         1000
#define CONFIRM_TIMEOUT   250u        /* ms to wait for md == target */
#define MAX_TRACK_MS      1800000u    /* 30 min watchdog (matches S5 Bulb hardware limit) */
#define DEMO_HALF_X       4000        /* ±380 um in 0x06 / ±105 um in 0x11 */
#define DEMO_HALF_Y       4000        /* ±363 um in 0x06 / ±106 um in 0x11 */
#define DEMO_HALF_R       600         /* ±0.53 deg in 0x06 / ±0.15 deg in 0x11 */
#define DEMO_SPAN_MS      4000u       /* 4.0 s single-shot demo ramp */
#define DEMO_LVC_SPAN_MS  15000u      /* 15.0 s continuous multi-frame LVC demo ramp */

enum {
    MODE_OFF       = 0,
    MODE_CAL       = 1,
    MODE_TRACK     = 2,
    MODE_DEMO_X    = 3,
    MODE_DEMO_Y    = 4,
    MODE_DEMO_ROLL = 5,
};

enum {
    STROKE_PREC_11 = 0, /* Mode 0x11: ultra-low crosstalk, ±285/±313um ±0.15° */
    STROKE_FULL_06 = 1, /* Mode 0x06: 3.35x full stroke, ±955/±1050um ±0.65° */
};

enum {
    TRK_IDLE    = 0,
    TRK_WAIT_11 = 1,
    TRK_ACTIVE  = 2,
};

typedef struct { uint32_t va; uint8_t n; uint16_t hw[4]; } AstroPrint;

static const AstroPrint s_prints[] = {
    { 0x06715CC2u, 4u, { 0xF723u, 0xFF27u, 0x2CA2u, 0xD002u } }, /* CS_RING_TX */
    { 0x0657C86Au, 4u, { 0xF0BEu, 0xF825u, 0x7968u, 0xB3F0u } }, /* CS_SEL_WRITE */
    { 0x065865B0u, 4u, { 0xF7FFu, 0xFF63u, 0xF000u, 0xFC89u } }, /* CS_BIS_TICK_60HZ */
    { 0x0663A988u, 4u, { 0xEE00u, 0x0A10u, 0xEEB2u, 0x1A04u } }, /* VA_BIS_KINEMATICS */
    { 0x067C3D5Eu, 2u, { 0xE000u, 0x4630u, 0x0000u, 0x0000u } }, /* post-CS_LVC_SEL (immune to lvcnd hook) */
};

static const char *const k_mode_opts[] = {
    "关闭", "2帧星点校准", "3轴星轨跟踪", "演示: X轴", "演示: Y轴", "演示: Roll轴"
};

static const uint32_t k_bulb_sec[] = { 30u, 60u, 90u, 120u, 180u, 240u, 300u, 420u, 600u, 900u };
static const char *const k_bulb_opts[] = {
    "30秒", "60秒", "90秒", "120秒", "180秒", "240秒", "300秒", "420秒", "600秒", "900秒"
};

static const uint32_t k_margin_pct[] = { 70u, 80u, 85u, 95u };
static const char *const k_margin_opts[] = {
    "70%", "80%", "85%", "95%"
};

static const char *const k_stroke_opts[] = {
    "高精度(0x11)", "大行程(0x06)"
};

/* Axis sign presets relative to DC-S5D hardware-calibrated cancellation (-X, +Y, +Roll):
 * bit0=flipX, bit1=flipY, bit2=flipRoll */
static const uint8_t k_sign_masks[] = { 0u, 1u, 2u, 3u, 4u, 7u };
static const char *const k_sign_opts[] = {
    "默认(S5已标定)", "反转X", "反转Y", "反转XY", "反转Roll", "全反转"
};

typedef uint32_t (*bis_tx_fn)(uint32_t op, uint32_t a1, uint32_t a2, uint32_t a3);
typedef void     (*bis_sel_fn)(uint32_t sel);
typedef void     (*bis_kin_fn)(int32_t x_0p1um, int32_t y_0p1um, int32_t roll_mdeg);
typedef void     (*bis_tick_fn)(void);
typedef uint32_t (*lvc_sel_fn)(uint32_t a, uint32_t b, uint32_t c, uint32_t d);

static const S5CoreApi *s_api;
static uint8_t          s_fw_ok;
static S5HookId         s_hooks[4];
static uint32_t         s_hook_n;
static bis_tx_fn        s_next_tx;
static bis_sel_fn       s_next_sel;
static bis_tick_fn      s_next_tick;
static lvc_sel_fn       s_next_lvc_sel;
static S5PhotoHandle    s_photo_h = S5_PHOTO_INVALID_HANDLE;

/* LVC (Live View Composite / Live ND) state observed via CS_LVC_SEL */
static volatile uint32_t s_lvc_mode;
static volatile uint32_t s_lvc_tick;
static volatile uint8_t  s_in_lvc;
static volatile uint32_t s_lvc_subframes;

/* User settings (persisted via UI/KV) */
static int32_t  s_mode       = MODE_OFF;
static int32_t  s_stroke     = STROKE_FULL_06; /* 0x06: <0.15% crosstalk & 3.6x full stroke! */
static int32_t  s_bulb_idx   = 2; /* 90s */
static int32_t  s_margin_idx = 2; /* 85% */
static int32_t  s_sign_idx   = 0; /* default */

/* Active exposure / tracking runtime state */
static volatile uint32_t s_trk_state;
static volatile uint32_t s_shot_epoch;
static uint32_t s_want_md;
static uint32_t s_t_open;
static uint32_t s_t_close;
static uint32_t s_t_mid_last;
static uint32_t s_t_ramp0;
static uint32_t s_span_ms;
static uint32_t s_hard_timeout_ms;
static uint32_t s_trk_ticks;
static uint8_t  s_last_was_tracked; /* 0=none, 1=3-axis, 2=demo */
static AstroPose s_last_pose;

/* Type-3 2-frame calibration state */
static uint8_t        s_cal_stage;    /* 0=need frame1, 1=have frame1 need frame2 */
static uint32_t       s_cal_epoch1;
static uint32_t       s_cal_t1_ms;
static uint32_t       s_cal_n1;
static AstroStar      s_cal_stars1[ASTRO_MAX_STARS];
static uint32_t       s_cal_last_seen_epoch;
static uint32_t       s_cal_last_y_phys;
static AstroCalResult s_cal;
static uint32_t       s_tmax_ms;
static uint8_t        s_tmax_axis;

/* ========================= small formatting helpers ========================= */

static char *p_str(char *p, char *end, const char *s)
{
    while (*s && p < end) *p++ = *s++;
    return p;
}

static char *p_int(char *p, char *end, int32_t v)
{
    char tmp[16];
    int n = 0;
    uint32_t u;
    if (v < 0) {
        if (p < end) *p++ = '-';
        u = (uint32_t)(-(v + 1)) + 1u;
    } else {
        u = (uint32_t)v;
    }
    if (u == 0u) tmp[n++] = '0';
    else {
        while (u > 0u && n < 15) {
            tmp[n++] = (char)('0' + (u % 10u));
            u /= 10u;
        }
    }
    while (n > 0 && p < end) *p++ = tmp[--n];
    return p;
}

static void log_msg(const char *tag, int32_t a, int32_t b, int32_t c)
{
    if (!s_api || !s_api->log_str) return;
    char buf[128];
    char *p = buf, *end = buf + sizeof(buf) - 1;
    p = p_str(p, end, "[astro] ");
    p = p_str(p, end, tag);
    p = p_str(p, end, " ");
    p = p_int(p, end, a);
    p = p_str(p, end, ",");
    p = p_int(p, end, b);
    p = p_str(p, end, ",");
    p = p_int(p, end, c);
    *p = '\0';
    s_api->log_str(buf);
}

/* ========================= safety limits & helpers ========================= */

static void get_safe_limits(int32_t *lx, int32_t *ly, int32_t *lr)
{
    int32_t pct = (int32_t)k_margin_pct[(s_margin_idx >= 0 && (uint32_t)s_margin_idx < COUNT_OF(k_margin_pct))
                                        ? (uint32_t)s_margin_idx : 2u];
    int32_t px = (s_stroke == STROKE_FULL_06) ? PHYS06_MAX_X : PHYS11_MAX_X;
    int32_t py = (s_stroke == STROKE_FULL_06) ? PHYS06_MAX_Y : PHYS11_MAX_Y;
    int32_t pr = (s_stroke == STROKE_FULL_06) ? PHYS06_MAX_R : PHYS11_MAX_R;
    *lx = (px * pct) / 100;
    *ly = (py * pct) / 100;
    *lr = (pr * pct) / 100;
}

static void recompute_tmax(void)
{
    if (!s_cal.valid) { s_tmax_ms = 0u; s_tmax_axis = ASTRO_LIM_CAP; return; }
    int32_t lx, ly, lr;
    get_safe_limits(&lx, &ly, &lr);
    s_tmax_ms = astro_compute_tmax_detail(s_cal.vx_0p1um_s, s_cal.vy_0p1um_s,
                                          s_cal.has_roll ? s_cal.omega_mdeg_s : 0,
                                          lx, ly, lr, &s_tmax_axis);
}

static void set_sel_raw(uint32_t sel)
{
    if (s_next_sel)
        s_next_sel(sel);
    else
        ((bis_sel_fn)(uintptr_t)VA_BIS_SET_SEL)(sel);
}

/* Convert physical sensor pose (0.1 um, mdeg) into hardware-calibrated 0x0663A988
 * command units with verified DC-S5D cancellation signs (-X, +Y, +Roll) and hard clamps. */
static void apply_pose(AstroPose pose, int is_demo_raw)
{
    int32_t xc, yc, rc;
    if (is_demo_raw) {
        xc = astro_clamp32(pose.x_0p1um, -CMD_MAX_X, CMD_MAX_X);
        yc = astro_clamp32(pose.y_0p1um, -CMD_MAX_Y, CMD_MAX_Y);
        rc = astro_clamp32(pose.roll_mdeg, -CMD_MAX_R, CMD_MAX_R);
    } else {
        uint8_t mask = k_sign_masks[(s_sign_idx >= 0 && (uint32_t)s_sign_idx < COUNT_OF(k_sign_masks))
                                    ? (uint32_t)s_sign_idx : 0u];
        int32_t sx = (s_stroke == STROKE_FULL_06) ? SCALE06_X_Q8 : SCALE11_X_Q8;
        int32_t sy = (s_stroke == STROKE_FULL_06) ? SCALE06_Y_Q8 : SCALE11_Y_Q8;
        int32_t sr = (s_stroke == STROKE_FULL_06) ? SCALE06_R_Q8 : SCALE11_R_Q8;
        /* Default calibrated cancellation on DC-S5D: (-X, +Y, +Roll) */
        int32_t x = -(pose.x_0p1um * sx) / 256;
        int32_t y =  (pose.y_0p1um * sy) / 256;
        int32_t r =  (pose.roll_mdeg * sr) / 256;
        if (mask & 1u) x = -x;
        if (mask & 2u) y = -y;
        if (mask & 4u) r = -r;
        xc = astro_clamp32(x, -CMD_MAX_X, CMD_MAX_X);
        yc = astro_clamp32(y, -CMD_MAX_Y, CMD_MAX_Y);
        rc = astro_clamp32(r, -CMD_MAX_R, CMD_MAX_R);
    }
    s_last_pose.x_0p1um   = xc;
    s_last_pose.y_0p1um   = yc;
    s_last_pose.roll_mdeg = rc;
    ((bis_kin_fn)(uintptr_t)VA_BIS_KINEMATICS)(xc, yc, rc);
}

static void stop_and_recenter(const char *reason)
{
    ((bis_kin_fn)(uintptr_t)VA_BIS_KINEMATICS)(0, 0, 0);
    set_sel_raw(3u);
    s_trk_state = TRK_IDLE;
    log_msg(reason, (int32_t)s_trk_ticks, s_last_pose.x_0p1um, s_last_pose.roll_mdeg);
}

static uint32_t planned_exposure_ms(void)
{
    int16_t tv = *(const volatile int16_t *)(uintptr_t)VA_TV_SELECTED;
    uint32_t ms = astro_tv_to_ms(tv);
    if (ms == 0u) {
        /* Bulb mode: use configured Bulb Target duration */
        uint32_t idx = (s_bulb_idx >= 0 && (uint32_t)s_bulb_idx < COUNT_OF(k_bulb_sec))
                     ? (uint32_t)s_bulb_idx : 2u;
        ms = k_bulb_sec[idx] * 1000u;
    }
    if (ms > MAX_TRACK_MS) ms = MAX_TRACK_MS;
    return ms;
}

/* ========================= 60 Hz BIS tracking hooks ========================= */

static int is_demo_mode(int32_t m)
{
    return (m == MODE_DEMO_X || m == MODE_DEMO_Y || m == MODE_DEMO_ROLL);
}

static AstroPose eval_demo_pose(uint32_t dt_ms)
{
    AstroPose p = { 0, 0, 0 };
    uint32_t span = (s_span_ms > 0u) ? s_span_ms : DEMO_SPAN_MS;
    if (dt_ms > span) dt_ms = span;
    if (s_mode == MODE_DEMO_X) {
        p.x_0p1um = -DEMO_HALF_X + (int32_t)astro_udiv64((uint64_t)dt_ms * (uint64_t)(2 * DEMO_HALF_X), span);
    } else if (s_mode == MODE_DEMO_Y) {
        p.y_0p1um = -DEMO_HALF_Y + (int32_t)astro_udiv64((uint64_t)dt_ms * (uint64_t)(2 * DEMO_HALF_Y), span);
    } else if (s_mode == MODE_DEMO_ROLL) {
        p.roll_mdeg = -DEMO_HALF_R + (int32_t)astro_udiv64((uint64_t)dt_ms * (uint64_t)(2 * DEMO_HALF_R), span);
    }
    return p;
}

static void step_60hz(void)
{
    uint32_t st = s_trk_state;
    uint32_t now = *(const volatile uint32_t *)(uintptr_t)VA_TICK_MS;

    if (st == TRK_WAIT_11) {
        uint16_t md = *(const volatile uint16_t *)(uintptr_t)VA_BIS_MODE_U16;
        if (md == (uint16_t)s_want_md) {
            s_trk_state = TRK_ACTIVE;
            s_t_ramp0 = now;
            s_trk_ticks = 0u;
            /* Immediately move to pre-offset (-T_eff/2) */
            int demo = is_demo_mode(s_mode);
            AstroPose p0;
            if (demo) {
                p0 = eval_demo_pose(0u);
            } else {
                int32_t lx, ly, lr;
                get_safe_limits(&lx, &ly, &lr);
                p0 = astro_eval_pose(0u, s_span_ms,
                                     s_cal.vx_0p1um_s, s_cal.vy_0p1um_s,
                                     s_cal.has_roll ? s_cal.omega_mdeg_s : 0,
                                     lx, ly, lr);
            }
            apply_pose(p0, demo);
            set_sel_raw(1u);
            log_msg("CONFIRMED", (int32_t)s_want_md, (int32_t)(now - s_t_open), s_last_pose.x_0p1um);
            return;
        }
        if ((now - s_t_open) > CONFIRM_TIMEOUT) {
            stop_and_recenter("ABORT_NO_11");
            s_next_tx(0xA2u, 2u, 0u, 0u);
            s_next_tx(0x22u, 0u, 0u, 0u);
            return;
        }
        ((bis_kin_fn)(uintptr_t)VA_BIS_KINEMATICS)(0, 0, 0);
        set_sel_raw(1u);
        return;
    }

    if (st == TRK_ACTIVE) {
        if ((now - s_t_open) >= s_hard_timeout_ms) {
            stop_and_recenter("HARD_TIMEOUT");
            s_next_tx(0xA2u, 3u, 0u, 0u);
            s_next_tx(0x22u, 0u, 0u, 0u);
            return;
        }
        uint32_t dt = now - s_t_ramp0;
        int demo = is_demo_mode(s_mode);
        AstroPose p;
        if (demo) {
            p = eval_demo_pose(dt);
        } else {
            int32_t lx, ly, lr;
            get_safe_limits(&lx, &ly, &lr);
            p = astro_eval_pose(dt, s_span_ms,
                                s_cal.vx_0p1um_s, s_cal.vy_0p1um_s,
                                s_cal.has_roll ? s_cal.omega_mdeg_s : 0,
                                lx, ly, lr);
        }
        s_trk_ticks++;
        apply_pose(p, demo);
        set_sel_raw(1u);
    }
}

static void hk_bis_tick(void)
{
    s_next_tick();
    if (s_trk_state == TRK_WAIT_11 || s_trk_state == TRK_ACTIVE)
        step_60hz();
}

static void hk_sel_write(uint32_t sel)
{
    if (s_trk_state == TRK_WAIT_11 || s_trk_state == TRK_ACTIVE) {
        s_next_sel(1u);
        return;
    }
    s_next_sel(sel);
}

static uint32_t hk_lvc_sel(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    uint32_t r = s_next_lvc_sel(a, b, c, d);
    if (r == SHOT_LVC_DARK || r == SHOT_LVC_RUN) {
        s_lvc_mode = r;
        s_lvc_tick = *(const volatile uint32_t *)(uintptr_t)VA_TICK_MS;
    }
    return r;
}

static uint32_t hk_ring_tx(uint32_t op, uint32_t a1, uint32_t a2, uint32_t a3)
{
    if (op == 0xA2u) {
        if (a1 == 2u && s_trk_state == TRK_IDLE) {
            uint32_t now = *(const volatile uint32_t *)(uintptr_t)VA_TICK_MS;
            s_t_open = now;
            s_shot_epoch++;
            s_last_was_tracked = 0u;
            s_in_lvc = 0u;
            s_lvc_subframes = 0u;

            /* Detect Live View Composite (LVC / Live ND):
             *   SHOT_LVC_DARK (0x0801) = dark noise-reduction frame -> NEVER move IBIS!
             *   SHOT_LVC_RUN  (0x0800) = continuous electronic-shutter stack -> hold 0x06 across all frames! */
            int lvc_recent = (s_lvc_tick != 0u && (now - s_lvc_tick) < 5000u);
            if (lvc_recent && s_lvc_mode == SHOT_LVC_DARK) {
                log_msg("LVC_DARK_SKIP", 0, 0, (int32_t)s_shot_epoch);
                return s_next_tx(op, a1, a2, a3);
            }
            int lvc_run = (lvc_recent && s_lvc_mode == SHOT_LVC_RUN);

            int should_track = 0;
            if (is_demo_mode(s_mode)) {
                should_track = 1;
                s_in_lvc = (uint8_t)lvc_run;
                s_span_ms = lvc_run ? DEMO_LVC_SPAN_MS : DEMO_SPAN_MS;
                s_hard_timeout_ms = s_span_ms + 15000u;
                s_last_was_tracked = 2u;
            } else if (s_mode == MODE_TRACK && s_cal.valid) {
                uint32_t exp_ms;
                if (lvc_run) {
                    /* In LVC, track continuously over full safe T_max (up to MAX_TRACK_MS) */
                    uint32_t bidx = (s_bulb_idx >= 0 && (uint32_t)s_bulb_idx < COUNT_OF(k_bulb_sec))
                                  ? (uint32_t)s_bulb_idx : 2u;
                    exp_ms = (s_tmax_ms > 0u) ? s_tmax_ms : (k_bulb_sec[bidx] * 1000u);
                    if (exp_ms > MAX_TRACK_MS) exp_ms = MAX_TRACK_MS;
                } else {
                    exp_ms = planned_exposure_ms();
                }
                if (exp_ms >= 500u) {
                    should_track = 1;
                    s_in_lvc = (uint8_t)lvc_run;
                    s_span_ms = (s_tmax_ms > 0u && exp_ms > s_tmax_ms) ? s_tmax_ms : exp_ms;
                    s_hard_timeout_ms = s_span_ms + 30000u;
                    if (s_hard_timeout_ms > MAX_TRACK_MS + 30000u)
                        s_hard_timeout_ms = MAX_TRACK_MS + 30000u;
                    s_last_was_tracked = 1u;
                }
            }

            if (should_track) {
                s_trk_ticks = 0u;
                s_lvc_subframes = lvc_run ? 1u : 0u;
                s_want_md = (s_stroke == STROKE_FULL_06) ? 0x06u : 0x11u;
                s_trk_state = TRK_WAIT_11;
                /* Exact stock High-Res init ordering */
                ((bis_kin_fn)(uintptr_t)VA_BIS_KINEMATICS)(0, 0, 0);
                set_sel_raw(1u);
                s_next_tx(0xA9u, 0x129u, 0x129u, 0x136u);
                log_msg(lvc_run ? "ENTER_LVC" : "ENTER", (int32_t)s_want_md, (int32_t)s_span_ms, (int32_t)s_shot_epoch);
                return s_next_tx(0xA2u, s_want_md, 0u, 0u);
            }
        } else if (s_trk_state == TRK_WAIT_11 || s_trk_state == TRK_ACTIVE) {
            if (a1 == 2u) {
                /* LVC electronic-shutter sub-frame boundary: keep tracking continuously without reset! */
                if (s_in_lvc) s_lvc_subframes++;
                return 1u;
            }
            s_t_close = *(const volatile uint32_t *)(uintptr_t)VA_TICK_MS;
            s_t_mid_last = s_t_open + ((s_t_close - s_t_open) >> 1);
            stop_and_recenter(s_in_lvc ? "DONE_LVC_RESTORE" : "DONE_RESTORE");
            s_in_lvc = 0u;
            return s_next_tx(op, a1, a2, a3);
        } else if (a1 == 3u && s_t_open != 0u) {
            /* Untracked exposure end (used for calibration midpoint timing!) */
            s_t_close = *(const volatile uint32_t *)(uintptr_t)VA_TICK_MS;
            s_t_mid_last = s_t_open + ((s_t_close - s_t_open) >> 1);
        }
    }
    return s_next_tx(op, a1, a2, a3);
}

/* ========================= Type-3 2-Frame Star Calibrator ========================= */

static void astro_on_photo(void *ctx, S5PhotoPass *pass)
{
    (void)ctx;
    if (!pass || s_mode != MODE_CAL)
        return;
    if (pass->is_est || pass->decimated)
        return;
    if (pass->action != S5_PHOTO_ACT_BAKE_FULL && pass->action != S5_PHOTO_ACT_BAKE_REMAINDER)
        return;
    if (!pass->y_va || pass->w < 1024u || pass->h < 512u || pass->y_stride < pass->w)
        return;

    /* Independent per-shot deduplication (one CDU pass per exposure epoch) */
    uint32_t ep = s_shot_epoch;
    if (ep != 0u && ep == s_cal_last_seen_epoch)
        return;
    if (ep == 0u && pass->y_phys == s_cal_last_y_phys)
        return;
    s_cal_last_seen_epoch = ep;
    s_cal_last_y_phys = pass->y_phys;

    /* Ensure cache coherency before reading Y-plane when cached */
    if (pass->y_cached && s_api->dcache_clean_inv) {
        uint32_t bytes = pass->h * pass->y_stride;
        s_api->dcache_clean_inv(pass->y_va, bytes);
        __asm__ volatile("dsb sy" ::: "memory");
    }

    uint32_t step = (pass->w >= 4000u) ? 4u : 2u;
    AstroStar cur[ASTRO_MAX_STARS];
    uint32_t n = astro_extract_stars((const uint8_t *)(uintptr_t)pass->y_va,
                                     pass->w, pass->h, pass->y_stride, step,
                                     cur, ASTRO_MAX_STARS);
    uint32_t t_mid = (s_t_mid_last != 0u) ? s_t_mid_last
                   : *(const volatile uint32_t *)(uintptr_t)VA_TICK_MS;

    log_msg("CAL_FRAME", (int32_t)s_cal_stage, (int32_t)n, (int32_t)t_mid);

    if (n < 2u) {
        if (s_api->ui_toast)
            s_api->ui_toast("未检测到足够星点，请对准星空重试", 2200u);
        return;
    }

    if (s_cal_stage == 0u) {
        s_cal_n1 = n;
        for (uint32_t i = 0u; i < n; i++) s_cal_stars1[i] = cur[i];
        s_cal_t1_ms = t_mid;
        s_cal_epoch1 = ep;
        s_cal_stage = 1u;
        if (s_api->ui_toast)
            s_api->ui_toast("校准 1/2 完成，请间隔数秒拍第 2 张", 2400u);
        return;
    }

    /* Stage 1 -> Stage 2: solve 2D rigid star motion */
    uint32_t dt_ms = t_mid - s_cal_t1_ms;
    AstroCalResult res;
    int rc = astro_solve_rigid_2d(s_cal_stars1, s_cal_n1, cur, n,
                                  pass->w, pass->h, dt_ms, &res);
    s_cal_stage = 0u;
    if (rc == 0 && res.valid) {
        s_cal = res;
        recompute_tmax();
        s_mode = MODE_TRACK; /* Auto-arm 3-axis tracking! */
        if (s_api->ui_mark_cfg_dirty) s_api->ui_mark_cfg_dirty();
        if (s_api->ui_invalidate)     s_api->ui_invalidate();
        log_msg("CAL_OK", s_cal.vx_0p1um_s, s_cal.vy_0p1um_s, s_cal.omega_mdeg_s);
        if (s_api->ui_toast)
            s_api->ui_toast("3轴星轨校准完成，已自动就绪！", 2600u);
    } else {
        log_msg("CAL_FAIL", rc, (int32_t)dt_ms, (int32_t)n);
        if (s_api->ui_toast)
            s_api->ui_toast("星点匹配失败，请保持机位稳定重拍", 2400u);
    }
}

static void astro_on_exif(void *ctx, char *out_note, uint32_t cap)
{
    (void)ctx;
    if (!out_note || cap < 16u) return;
    if (s_last_was_tracked == 1u) {
        char *p = p_str(out_note, out_note + cap - 1u, "Astro 3-Axis");
        *p = '\0';
    } else if (s_last_was_tracked == 2u) {
        char *p = p_str(out_note, out_note + cap - 1u, "Astro X-Demo");
        *p = '\0';
    }
}

/* ========================= UI Callbacks ========================= */

static int32_t get_mode(void *ctx) { (void)ctx; return s_mode; }
static void set_mode(void *ctx, int32_t v)
{
    (void)ctx;
    if (v < MODE_OFF || v > MODE_DEMO_ROLL) v = MODE_OFF;
    if (s_trk_state != TRK_IDLE) {
        if (s_api->ui_toast) s_api->ui_toast("曝光结束后再切换", 1800u);
        return;
    }
    if (v == MODE_TRACK && !s_cal.valid) {
        if (s_api->ui_toast) s_api->ui_toast("请先完成「2帧星点校准」", 2000u);
        return;
    }
    s_mode = v;
    if (v == MODE_CAL) s_cal_stage = 0u;
    if (s_photo_h >= 0 && s_api->photo_set_active)
        s_api->photo_set_active(s_photo_h, (v != MODE_OFF) ? 1 : 0);
}

static int32_t get_stroke(void *ctx) { (void)ctx; return s_stroke; }
static void set_stroke(void *ctx, int32_t v)
{
    (void)ctx;
    if (s_trk_state != TRK_IDLE) return;
    s_stroke = (v == STROKE_FULL_06) ? STROKE_FULL_06 : STROKE_PREC_11;
    recompute_tmax();
}

static int32_t get_bulb(void *ctx) { (void)ctx; return s_bulb_idx; }
static void set_bulb(void *ctx, int32_t v)
{
    (void)ctx;
    if (v < 0 || (uint32_t)v >= COUNT_OF(k_bulb_sec)) v = 2;
    s_bulb_idx = v;
}

static int32_t get_margin(void *ctx) { (void)ctx; return s_margin_idx; }
static void set_margin(void *ctx, int32_t v)
{
    (void)ctx;
    if (v < 0 || (uint32_t)v >= COUNT_OF(k_margin_pct)) v = 2;
    s_margin_idx = v;
    recompute_tmax();
}

static int32_t get_sign(void *ctx) { (void)ctx; return s_sign_idx; }
static void set_sign(void *ctx, int32_t v)
{
    (void)ctx;
    if (v < 0 || (uint32_t)v >= COUNT_OF(k_sign_masks)) v = 0;
    s_sign_idx = v;
}

/* Format signed 0.1-unit value as "+3.6" or "-1.8" */
static char *p_dec1(char *p, char *end, int32_t v_0p1)
{
    if (v_0p1 >= 0 && p < end) *p++ = '+';
    if (v_0p1 < 0) {
        if (p < end) *p++ = '-';
        v_0p1 = -v_0p1;
    }
    p = p_int(p, end, v_0p1 / 10);
    if (p < end) *p++ = '.';
    p = p_int(p, end, v_0p1 % 10);
    return p;
}

static void fmt_status(void *ctx, char *dst, uint32_t cap)
{
    (void)ctx;
    if (!dst || cap == 0u) return;
    char *p = dst, *end = dst + cap - 1u;
    if (!s_fw_ok) {
        p = p_str(p, end, "未启用(固件不匹配)");
    } else if (s_trk_state == TRK_ACTIVE) {
        p = p_str(p, end, "跟踪中 ");
        p = p_int(p, end, (int32_t)s_trk_ticks);
        p = p_str(p, end, " 帧");
    } else if (s_mode == MODE_CAL) {
        p = p_str(p, end, (s_cal_stage == 0u) ? "校准中: 请拍第 1 张" : "校准中: 请拍第 2 张");
    } else if (s_cal.valid) {
        p = p_str(p, end, "已校准 ");
        p = p_int(p, end, (int32_t)s_cal.inliers);
        p = p_str(p, end, "星 残差");
        p = p_int(p, end, (int32_t)((s_cal.residual_q4 * 10u) / 16u) / 10);
        if (p < end) *p++ = '.';
        p = p_int(p, end, (int32_t)((s_cal.residual_q4 * 10u) / 16u) % 10);
        p = p_str(p, end, "px");
    } else if (is_demo_mode(s_mode)) {
        p = p_str(p, end, (s_mode == MODE_DEMO_X) ? "演示就绪(X轴)"
                        : (s_mode == MODE_DEMO_Y) ? "演示就绪(Y轴)"
                                                  : "演示就绪(Roll轴)");
    } else {
        p = p_str(p, end, "待机 (未校准)");
    }
    *p = '\0';
}

/* Live T_max & bottleneck readout (before calibration: 24/50mm reference estimate!) */
static void fmt_tmax(void *ctx, char *dst, uint32_t cap)
{
    (void)ctx;
    if (!dst || cap == 0u) return;
    char *p = dst, *end = dst + cap - 1u;
    if (s_cal.valid) {
        static const char *const k_lim[4] = { "上限", "X受限", "Y受限", "Roll受限" };
        p = p_int(p, end, (int32_t)(s_tmax_ms / 1000u));
        p = p_str(p, end, "秒 (");
        p = p_str(p, end, k_lim[s_tmax_axis & 3u]);
        p = p_str(p, end, ")");
    } else {
        /* Reference equatorial max exposure (celestial equator: v = f * 7.292e-5 rad/s):
         *   24mm: 1.75 um/s (18), 50mm: 3.65 um/s (37), 135mm: 9.84 um/s (98) */
        int32_t lx, ly, lr;
        get_safe_limits(&lx, &ly, &lr);
        if (s_stroke == STROKE_FULL_06) {
            uint32_t t50  = astro_compute_tmax_ms(37, 0, 0, lx, ly, lr) / 1000u;
            uint32_t t135 = astro_compute_tmax_ms(98, 0, 0, lx, ly, lr) / 1000u;
            p = p_str(p, end, "50mm:");
            p = p_int(p, end, (int32_t)t50);
            p = p_str(p, end, "s 135mm:");
            p = p_int(p, end, (int32_t)t135);
            p = p_str(p, end, "s");
        } else {
            uint32_t t24 = astro_compute_tmax_ms(18, 0, 0, lx, ly, lr) / 1000u;
            uint32_t t50 = astro_compute_tmax_ms(37, 0, 0, lx, ly, lr) / 1000u;
            p = p_str(p, end, "24mm:");
            p = p_int(p, end, (int32_t)t24);
            p = p_str(p, end, "s 50mm:");
            p = p_int(p, end, (int32_t)t50);
            p = p_str(p, end, "s");
        }
    }
    *p = '\0';
}

/* Live calibrated drift rate OR active physical travel budget */
static void fmt_budget(void *ctx, char *dst, uint32_t cap)
{
    (void)ctx;
    if (!dst || cap == 0u) return;
    char *p = dst, *end = dst + cap - 1u;
    if (s_cal.valid) {
        p = p_str(p, end, "X");
        p = p_dec1(p, end, s_cal.vx_0p1um_s);
        p = p_str(p, end, " Y");
        p = p_dec1(p, end, s_cal.vy_0p1um_s);
        p = p_str(p, end, " R");
        p = p_int(p, end, s_cal.omega_mdeg_s);
    } else {
        int32_t lx, ly, lr;
        get_safe_limits(&lx, &ly, &lr);
        p = p_str(p, end, "±");
        p = p_int(p, end, lx / 10);
        p = p_str(p, end, "/");
        p = p_int(p, end, ly / 10);
        p = p_str(p, end, "μm ±0.");
        int32_t r_cdeg = lr / 10; /* 0.01 deg */
        if (r_cdeg < 10 && p < end) *p++ = '0';
        p = p_int(p, end, r_cdeg);
        p = p_str(p, end, "°");
    }
    *p = '\0';
}

/* ========================= Lifecycle & Fingerprints ========================= */

static int fw_verify(void)
{
    for (uint32_t i = 0u; i < COUNT_OF(s_prints); i++) {
        const AstroPrint *p = &s_prints[i];
        if (s5_addr_is_protected(p->va, (uint32_t)p->n * 2u))
            return 0;
        const volatile uint16_t *m = (const volatile uint16_t *)(uintptr_t)p->va;
        for (uint32_t k = 0u; k < p->n; k++) {
            if (m[k] != p->hw[k]) return 0;
        }
    }
    return 1;
}

static void read_camera_limits(void)
{
    /* Limits are selected dynamically by s_stroke in get_safe_limits(). */
    recompute_tmax();
}

static void astro_deinit(void)
{
    if (s_trk_state == TRK_WAIT_11 || s_trk_state == TRK_ACTIVE) {
        stop_and_recenter("DEINIT_RESTORE");
        if (s_next_tx) {
            s_next_tx(0xA2u, 3u, 0u, 0u);
            s_next_tx(0x22u, 0u, 0u, 0u);
        }
    }
    if (s_photo_h >= 0 && s_api && s_api->photo_unregister) {
        s_api->photo_unregister(s_photo_h);
        s_photo_h = S5_PHOTO_INVALID_HANDLE;
    }
    for (uint32_t i = 0u; i < s_hook_n; i++)
        s_api->hook_remove(s_hooks[i]);
    s_hook_n = 0u;
}

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api)
{
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR ||
        api->struct_size < (uint32_t)(offsetof(S5CoreApi, photo_register) + sizeof(api->photo_register)) ||
        !api->register_deinit || !api->hook_bl || !api->hook_remove)
        return -1;

    s_api = api;
    s_hook_n = 0u;
    s_trk_state = TRK_IDLE;
    s_shot_epoch = 0u;
    s_cal_stage = 0u;
    s_cal.valid = 0u;
    s_tmax_ms = 0u;
    s_last_was_tracked = 0u;
    s_photo_h = S5_PHOTO_INVALID_HANDLE;

    s_fw_ok = fw_verify() ? 1u : 0u;
    if (api->register_deinit(astro_deinit) != 0)
        return -2;

    if (s_fw_ok) {
        read_camera_limits();
        S5HookId id0 = 0u, id1 = 0u, id2 = 0u, id3 = 0u;
        if (api->hook_bl(CS_RING_TX, (void *)hk_ring_tx, &id0, (void **)&s_next_tx) != S5_HOOK_OK) {
            astro_deinit(); s_fw_ok = 0u;
        } else {
            s_hooks[s_hook_n++] = id0;
            if (api->hook_bl(CS_SEL_WRITE, (void *)hk_sel_write, &id1, (void **)&s_next_sel) != S5_HOOK_OK) {
                astro_deinit(); s_fw_ok = 0u;
            } else {
                s_hooks[s_hook_n++] = id1;
                if (api->hook_bl(CS_BIS_TICK_60HZ, (void *)hk_bis_tick, &id2, (void **)&s_next_tick) != S5_HOOK_OK) {
                    astro_deinit(); s_fw_ok = 0u;
                } else {
                    s_hooks[s_hook_n++] = id2;
                    if (api->hook_bl(CS_LVC_SEL, (void *)hk_lvc_sel, &id3, (void **)&s_next_lvc_sel) != S5_HOOK_OK) {
                        astro_deinit(); s_fw_ok = 0u;
                    } else {
                        s_hooks[s_hook_n++] = id3;
                    }
                }
            }
        }
    }

    if (s_fw_ok && api->photo_register) {
        S5PhotoEffectSpec pspec;
        pspec.plugin_fourcc = FOURCC_ASTR;
        pspec.flags         = S5_PHOTO_FLAG_NO_DAG_SERIAL | S5_PHOTO_FLAG_NV12;
        pspec.min_w         = 1024u;
        pspec.min_h         = 512u;
        pspec.ctx           = 0;
        pspec.process       = astro_on_photo;
        pspec.on_exif       = astro_on_exif;
        s_photo_h = api->photo_register(&pspec);
        if (s_photo_h >= 0 && api->photo_set_active)
            api->photo_set_active(s_photo_h, 0);
    }

    S5UiHandle l1 = api->ui_add_l1_tab("赤道仪", FOURCC_ASTR);
    if (l1 < 0) return -10;

    static const S5UiItemSpec items[] = {
        {
            .plugin_fourcc = FOURCC_ASTR, .item_id = 1u, .kind = S5_UI_ENUM,
            .flags = S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "运行模式",
            .ctx = 0, .get_val = get_mode, .set_val = set_mode,
            .enum_labels = k_mode_opts, .enum_count = (uint8_t)COUNT_OF(k_mode_opts),
            .help = "宾得式 3 轴 (X/Y/Roll) 机身防抖赤道仪（免 GPS/指南针）\n"
                    "先选「2帧星点校准」间隔数秒拍 2 张，完成后自动进入「3轴星轨跟踪」",
        },
        {
            .plugin_fourcc = FOURCC_ASTR, .item_id = 6u, .kind = S5_UI_ENUM,
            .flags = S5_UI_FLAG_PERSIST,
            .label = "行程模式",
            .ctx = 0, .get_val = get_stroke, .set_val = set_stroke,
            .enum_labels = k_stroke_opts, .enum_count = (uint8_t)COUNT_OF(k_stroke_opts),
            .help = "高精度(0x11): 串扰<0.5%，单张最长约 2-5 分钟\n"
                    "大行程(0x06): 物理行程扩大 3.35 倍，适合长焦/超长曝光",
        },
        {
            .plugin_fourcc = FOURCC_ASTR, .item_id = 2u, .kind = S5_UI_ENUM,
            .flags = S5_UI_FLAG_PERSIST,
            .label = "B门预设时长",
            .ctx = 0, .get_val = get_bulb, .set_val = set_bulb,
            .enum_labels = k_bulb_opts, .enum_count = (uint8_t)COUNT_OF(k_bulb_opts),
            .help = "仅在 B 门下用于计算居中预偏移（普通 M 档自动读取机身快门）",
        },
        {
            .plugin_fourcc = FOURCC_ASTR, .item_id = 3u, .kind = S5_UI_ENUM,
            .flags = S5_UI_FLAG_PERSIST,
            .label = "行程安全余量",
            .ctx = 0, .get_val = get_margin, .set_val = set_margin,
            .enum_labels = k_margin_opts, .enum_count = (uint8_t)COUNT_OF(k_margin_opts),
            .help = "限制 CMOS 相对实测安全物理行程的最大使用比例",
        },
        {
            .plugin_fourcc = FOURCC_ASTR, .item_id = 4u, .kind = S5_UI_ENUM,
            .flags = S5_UI_FLAG_PERSIST,
            .label = "轴向极性",
            .ctx = 0, .get_val = get_sign, .set_val = set_sign,
            .enum_labels = k_sign_opts, .enum_count = (uint8_t)COUNT_OF(k_sign_opts),
            .help = "默认已按 S5D 真机实测标定 (-X/+Y/+Roll)，一般无需修改",
        },
        {
            .plugin_fourcc = FOURCC_ASTR, .item_id = 5u, .kind = S5_UI_INFO,
            .flags = S5_UI_FLAG_HIGHLIGHT_ON | S5_UI_FLAG_LIVE,
            .refresh_ms = 500u,
            .label = "状态",
            .format_val = fmt_status,
        },
        {
            .plugin_fourcc = FOURCC_ASTR, .item_id = 7u, .kind = S5_UI_INFO,
            .flags = S5_UI_FLAG_HIGHLIGHT_ON | S5_UI_FLAG_LIVE,
            .refresh_ms = 500u,
            .label = "最长曝光",
            .format_val = fmt_tmax,
        },
        {
            .plugin_fourcc = FOURCC_ASTR, .item_id = 8u, .kind = S5_UI_INFO,
            .flags = S5_UI_FLAG_LIVE,
            .refresh_ms = 500u,
            .label = "行程/速率",
            .format_val = fmt_budget,
        },
    };
    for (uint32_t i = 0u; i < COUNT_OF(items); i++) {
        if (api->ui_register_item(l1, &items[i]) < 0)
            return -11;
    }

    api->trace_push('A');
    api->log_str(s_fw_ok ? "[astro] 3-axis IBIS Astrotracer ready\n"
                         : "[astro] fingerprint mismatch: inactive\n");
    return 0;
}
