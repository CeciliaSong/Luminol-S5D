/* Time Lapse Shot exposure rules: timelaps.s5p (strict FAT32 8.3)
 *
 * Port of LumiMod/Luminol#66 (cnpg666, field-tested on a DC-S5 V2.90 incl. 30 s frames), with the
 * exposure planner unchanged and the UI reduced to native Luminol list items (no custom editor,
 * no EGL/OpenVG calls, no registry additions).
 *
 * Problem (LumiMod/Luminol#67): in A mode + Auto ISO the stock camera caps the shutter at 1 s and
 * then raises ISO, so day-to-night time-lapses get noisy long before the shutter has to move.
 * Rules ("曝光控制"):
 *   原厂       - stock AE (default, plugin is inert)
 *   ISO 优先   - move ISO inside its range first, then the shutter
 *   快门优先   - slow the shutter down to its limit (e.g. 30 s) first, then raise ISO
 * Switching to the second setting needs the remaining error (切换阈值) for N consecutive frames
 * (连续张数). A fixed shooting interval caps the slowest shutter below the period.
 *
 * Only active inside a running stock Time Lapse Shot (drive mode 5, type 0, state 2), A mode,
 * Auto ISO, no shutter override/compensation. The planned Tv/Sv pair is handed to the stock record
 * AE solver 0x0670F7D4 as both its min and max, so the camera still packs timing and gain itself.
 *
 * Hooks (BL call sites, verified against V2.90 03_program, restored on unload/power-off):
 *   0x066AB30C -> 0x0645CED6  Time Lapse state notification (start / pause / resume)
 *   0x066ABF9A -> 0x066BE0D0  scheduler posts the release event 0x0F000018
 *   0x0671051A -> 0x0670F7D4  stock record AE solver
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "s5_plugin_abi.h"
#include "generated/s5_redlines.h"
#include "common/s5_common.h"
#include "tlae_inc/s5_tl_exposure.h"

#define TL_FOURCC 0x45414C54u /* TLAE */
#define TL_STATE_CALL 0x066AB30Cu
#define TL_RELEASE_CALL 0x066ABF9Au
#define TL_RECORD_AE_CALL 0x0671051Au

#define TL_DRIVE_MODE 0x08CC84E1u
#define TL_TYPE 0x08CC5944u
#define TL_RUN_STATE 0x08CC1C4Du
#define TL_RUN_PHASE 0x08CC1C4Eu
#define TL_INTERVAL_HOURS 0x08CC1C4Fu
#define TL_INTERVAL_MINUTES 0x08CC1C50u
#define TL_INTERVAL_SECONDS 0x08CC1C51u
#define TL_FIXED_INTERVAL 0x08CC5817u
#define TL_START_MODE 0x08CC1C60u
#define TL_RELEASE_ACTIVE 0x08AA0E42u
#define TL_STATE_READY 1u
#define TL_STATE_RUNNING 2u
#define TL_USER_ISO 0x08CC4B6Au
#define TL_ISO_BASE 0x08B44242u
#define TL_PREVIEW_TV 0x08B44272u
#define TL_PREVIEW_SV_REL 0x08B442A8u

#define AE_CONTEXT_MODE 0x1F0u
#define AE_CONTEXT_APERTURE 0x1D0u
#define AE_CONTEXT_METER_VALID 0xB7Cu
#define AE_CONTEXT_METER_BLANK 0xB7Eu
#define AE_APERTURE_PRIORITY 0x10u
#define AE_AUTO_ISO 0u

/* 0x064AED94 fills these fields in the stock AE input block. The following
 * packet starts at +0xa4. Av, Tv and Sv entries are signed Q8 values. */
typedef union {
    uint32_t words[0xA4 / 4];
    uint8_t bytes[0xA4];
    int16_t ev[0xA4 / 2];
} NativeAeParams;

enum {
    NATIVE_METER_PROGRAM = 0x0C,
    NATIVE_PROGRAM = 0x0D,
    NATIVE_ISO_PROGRAM = 0x0E,
    NATIVE_SHUTTER_OVERRIDE = 0x11,
    NATIVE_SHUTTER_COMPENSATION = 0x1D,
    NATIVE_AV_MIN = 0x60 / 2,
    NATIVE_AV_MAX = 0x62 / 2,
    NATIVE_SV_MIN = 0x6A / 2,
    NATIVE_SV_MAX = 0x6C / 2,
    NATIVE_TV_MIN = 0x72 / 2,
    NATIVE_TV_MAX = 0x74 / 2,
};

enum {
    FACTORY_AE,
    ISO_FIRST,
    SHUTTER_FIRST,
};

typedef void (*NativeRecordAe)(
    const uint8_t *ctx, const NativeAeParams *params, const void *meter_packet,
    int32_t meter, int16_t *av, int16_t *tv, int16_t *sv, void *aux_a,
    void *aux_b, const int16_t *tv_floor, int16_t *tv_before_correction,
    int16_t *tv_correction, uint8_t *correction_flag);

static void (*s_next_state)(uint32_t state);
static void (*s_next_release)(uint32_t event);
static NativeRecordAe s_next_record_ae;
static const S5CoreApi *s_api;
static S5HookId s_hook_ids[3];
static uint32_t s_hook_n;
static uint32_t s_sequence_epoch;
static uint32_t s_release_epoch;
static uint32_t s_release_serial;
static uint32_t s_immediate_release;
static uint32_t s_run_started_now;
static uint32_t s_enabled;
static uint32_t s_applied;            /* frames this plugin planned since boot (status line) */

static int32_t s_policy = FACTORY_AE;
static int32_t s_iso_min = S5_TL_ISO_MIN_STEP;
static int32_t s_iso_max = S5_TL_ISO_MAX_STEP;
static int32_t s_shutter_min = S5_TL_SHUTTER_MIN_STEP;
static int32_t s_shutter_max = S5_TL_SHUTTER_MAX_STEP;
static int32_t s_switch_error = 1;
static int32_t s_switch_frames = 1;

/* Only the record AE task accesses the planner and cached frame. The interval
 * task supplies the epoch and release serial, including with fixed timing off. */
typedef struct {
    uint32_t epoch;
    uint32_t release;
    int16_t aperture;
    S5TlAeSequence sequence;
    S5TlAeExposure exposure;
    int16_t meter_q8;
    int16_t target_steps;
    int16_t residual_steps;
    bool meter_usable;
    bool before_start;
} TimeLapseFrame;

static TimeLapseFrame s_frame;

static uint8_t native_u8(uintptr_t address)
{
    return *(const volatile uint8_t *)address;
}

static int16_t native_ev(uintptr_t address)
{
    return *(const volatile int16_t *)address;
}

static bool timelapse_selected(void)
{
    return native_u8(TL_DRIVE_MODE) == 5 && native_u8(TL_TYPE) == 0;
}

static bool start_now_phase(void)
{
    return native_u8(TL_RUN_PHASE) == 0 && native_u8(TL_START_MODE) == 0;
}

static void publish_release(uint32_t epoch, bool immediate)
{
    __atomic_store_n(&s_immediate_release, immediate, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_release_serial, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&s_release_epoch, epoch, __ATOMIC_RELEASE);
}

static void on_interval_state(uint32_t state)
{
    /* The caller has already stored the new state. Re-arm on start or resume. */
    if (state == TL_STATE_RUNNING) {
        const uint32_t epoch = __atomic_add_fetch(&s_sequence_epoch, 1u, __ATOMIC_RELEASE);
        /* Start Now: commit the release identity the first record AE already used (see before_start) */
        const bool now = timelapse_selected() && start_now_phase();
        __atomic_store_n(&s_run_started_now, now, __ATOMIC_RELEASE);
        if (now)
            publish_release(epoch, true);
    }
    s_next_state(state);
}

static void on_interval_release(uint32_t event)
{
    /* The stock scheduler sets TL_RELEASE_ACTIVE and posts this for each S2
     * release. Advance before dispatch, which can wake the capture task. */
    if (event == 0x0F000018u && timelapse_selected() && native_u8(TL_RUN_STATE) == TL_STATE_RUNNING) {
        const uint32_t epoch = __atomic_load_n(&s_sequence_epoch, __ATOMIC_ACQUIRE);
        publish_release(epoch, false);
    }
    s_next_release(event);
}

static int32_t get_setting(void *ctx)
{
    return __atomic_load_n((const int32_t *)ctx, __ATOMIC_RELAXED);
}

static void set_setting(void *ctx, int32_t value)
{
    __atomic_store_n((int32_t *)ctx, value, __ATOMIC_RELAXED);
}

static bool same_config(const S5TlAeConfig *a, const S5TlAeConfig *b)
{
    return a->priority == b->priority && a->iso.min == b->iso.min &&
           a->iso.max == b->iso.max && a->shutter.min == b->shutter.min &&
           a->shutter.max == b->shutter.max && a->switch_error == b->switch_error &&
           a->switch_frames == b->switch_frames;
}

static uint32_t fixed_interval_ms(void)
{
    return 1000u * (3600u * native_u8(TL_INTERVAL_HOURS) +
                    60u * native_u8(TL_INTERVAL_MINUTES) +
                    native_u8(TL_INTERVAL_SECONDS));
}

static bool prepare_frame(const uint8_t *ctx, const NativeAeParams *params,
                          int32_t meter, int16_t iso_base, TimeLapseFrame *frame)
{
    const int32_t policy = get_setting(&s_policy);
    if (policy == FACTORY_AE || !__atomic_load_n(&s_enabled, __ATOMIC_ACQUIRE) ||
        !timelapse_selected() || ctx[AE_CONTEXT_MODE] != AE_APERTURE_PRIORITY)
        return false;

    /* Upstream 7f1c327 (cnpg666): a Start Now shot can freeze record AE while the scheduler is still
     * "ready". Use the identity the state callback is about to publish, so shot 1 is not stock AE. */
    const bool frozen_meter = params->bytes[NATIVE_METER_PROGRAM] == 2;
    const uint8_t state = native_u8(TL_RUN_STATE);
    const uint32_t seq = __atomic_load_n(&s_sequence_epoch, __ATOMIC_ACQUIRE);
    const uint32_t rel_epoch = __atomic_load_n(&s_release_epoch, __ATOMIC_ACQUIRE);
    const uint32_t serial = __atomic_load_n(&s_release_serial, __ATOMIC_ACQUIRE);
    const bool immediate = __atomic_load_n(&s_immediate_release, __ATOMIC_ACQUIRE) != 0;
    const bool run_started_now = __atomic_load_n(&s_run_started_now, __ATOMIC_ACQUIRE) != 0;
    const bool before_start = state == TL_STATE_READY && frozen_meter && start_now_phase();
    const bool released = state == TL_STATE_RUNNING && rel_epoch == seq &&
                          (native_u8(TL_RELEASE_ACTIVE) != 0 || (immediate && start_now_phase()));
    frame->epoch = before_start ? seq + 1u : rel_epoch;
    frame->release = serial + (uint32_t)before_start;
    if (frame->epoch == 0u || (!before_start && !released))
        return false;

    /* The previous attempt can be abandoned before the state changes: plan each pre-start call anew */
    frame->before_start = before_start;
    if (before_start && s_frame.epoch == frame->epoch)
        s_frame.epoch = 0u;

    /* 0x0645E4EC publishes the selected still ISO here. The AE settings
     * block's +0x15 holds the Auto ISO ceiling, which is often numeric. */
    if (native_u8(TL_USER_ISO) != AE_AUTO_ISO ||
        (params->bytes[NATIVE_PROGRAM] != 3 && params->bytes[NATIVE_PROGRAM] != 6) ||
        params->bytes[NATIVE_SHUTTER_OVERRIDE] != 0 ||
        params->bytes[NATIVE_SHUTTER_COMPENSATION] != 0)
        return false;

    const bool interval_fixed = native_u8(TL_FIXED_INTERVAL) == 1;
    const uint32_t interval_ms = interval_fixed ? fixed_interval_ms() : 0u;
    if (interval_fixed && interval_ms == 0u)
        return false;

    S5TlAeConfig config = {
        .priority = policy == ISO_FIRST ? S5_TL_AE_ISO_FIRST : S5_TL_AE_SHUTTER_FIRST,
        .iso = {(int16_t)get_setting(&s_iso_min), (int16_t)get_setting(&s_iso_max)},
        .shutter = {(int16_t)get_setting(&s_shutter_min),
                    (int16_t)get_setting(&s_shutter_max)},
        .switch_error = (uint16_t)get_setting(&s_switch_error),
        .switch_frames = (uint16_t)get_setting(&s_switch_frames),
    };
    if (!s5_tl_native_limits(&config, iso_base, params->ev[NATIVE_SV_MIN],
                            params->ev[NATIVE_SV_MAX], params->ev[NATIVE_TV_MIN],
                            params->ev[NATIVE_TV_MAX], interval_ms))
        return false;

    frame->aperture = *(const int16_t *)(ctx + AE_CONTEXT_APERTURE);
    if (frame->aperture < params->ev[NATIVE_AV_MIN] ||
        frame->aperture > params->ev[NATIVE_AV_MAX])
        return false;

    S5TlAeExposure held;
    if (s_frame.epoch == frame->epoch && (!s_frame.before_start || run_started_now) &&
        s_frame.aperture == frame->aperture &&
        same_config(&s_frame.sequence.config, &config)) {
        if (s_frame.release == frame->release && s_frame.meter_usable) {
            *frame = s_frame;
            return true;
        }
        frame->sequence = s_frame.sequence;
        if (frame->release - s_frame.release > 1u)
            s5_tl_ae_metering_gap(&frame->sequence);
        held = s_frame.exposure;
    } else {
        const S5TlAeExposure preview = {
            .iso = s5_tl_from_native_ev(native_ev(TL_PREVIEW_SV_REL)),
            .shutter = s5_tl_from_native_ev(-native_ev(TL_PREVIEW_TV)),
        };
        if (!s5_tl_ae_start(&frame->sequence, config, preview))
            return false;
        held.iso = s5_tl_ae_clamp(preview.iso, config.iso);
        held.shutter = s5_tl_ae_clamp(preview.shutter, config.shutter);
    }

    /* Stock meter program 2 freezes the last measured brightness during
     * release, including when the sensor no longer marks live view as ready. */
    const bool live_meter = ctx[AE_CONTEXT_METER_VALID] == 1 && ctx[AE_CONTEXT_METER_BLANK] == 0;
    frame->meter_usable = (frozen_meter || live_meter) && meter != INT16_MAX && meter != INT16_MIN;
    frame->meter_q8 = (int16_t)meter;
    if (!frame->meter_usable) {
        s5_tl_ae_metering_gap(&frame->sequence);
        frame->exposure = held;
        frame->target_steps = (int16_t)(held.iso + held.shutter);
        frame->residual_steps = 0;
        return true;
    }

    /* Stock 0x067122A4 uses Sv = Av + Tv + minSv - meter. Remove the
     * ISO 100 base and reverse Tv to get the planner's combined target. */
    const int32_t required_ev = frame->aperture + params->ev[NATIVE_SV_MIN] -
                                meter - iso_base;
    frame->target_steps = s5_tl_from_native_ev(required_ev);
    const S5TlAePlan plan = s5_tl_ae_plan(&frame->sequence, frame->target_steps);
    frame->exposure = plan.exposure;
    frame->residual_steps = (int16_t)plan.remaining_error;
    return true;
}

static void record_ae(const uint8_t *ctx, const NativeAeParams *params,
                      const void *meter_packet, int32_t meter, int16_t *av,
                      int16_t *tv, int16_t *sv, void *aux_a, void *aux_b,
                      const int16_t *tv_floor, int16_t *tv_before_correction,
                      int16_t *tv_correction, uint8_t *correction_flag)
{
    TimeLapseFrame frame;
    const int16_t iso_base = native_ev(TL_ISO_BASE);
    if (prepare_frame(ctx, params, meter, iso_base, &frame)) {
        NativeAeParams limited;
        for (size_t i = 0; i < sizeof(limited.words) / sizeof(limited.words[0]); ++i)
            limited.words[i] = params->words[i];

        const int16_t chosen_tv = s5_tl_native_tv(frame.exposure.shutter);
        const int16_t chosen_sv = (int16_t)(iso_base + s5_tl_native_sv(frame.exposure.iso));
        limited.ev[NATIVE_SV_MIN] = chosen_sv;
        limited.ev[NATIVE_SV_MAX] = chosen_sv;
        limited.ev[NATIVE_TV_MIN] = chosen_tv;
        limited.ev[NATIVE_TV_MAX] = chosen_tv;
        /* Native direct auto-ISO solver. Both stock clamps constrain it to
         * the planned pair. Keep the metered value relative to its Sv floor. */
        limited.bytes[NATIVE_ISO_PROGRAM] = 4;
        const int32_t adjusted_meter = frame.meter_usable
            ? meter + chosen_sv - params->ev[NATIVE_SV_MIN]
            : frame.aperture + chosen_tv;
        s_next_record_ae(ctx, &limited, meter_packet, adjusted_meter, av, tv, sv,
                         aux_a, aux_b, &chosen_tv, tv_before_correction,
                         tv_correction, correction_flag);
        if (*av == frame.aperture && *tv == chosen_tv && *sv == chosen_sv) {
            if (s_frame.release != frame.release || s_frame.epoch != frame.epoch)
                __atomic_add_fetch(&s_applied, 1u, __ATOMIC_RELAXED);
            s_frame = frame;
            return;
        }
    }

    /* The caller still packs the native exposure timing and sensor gain. */
    s_next_record_ae(ctx, params, meter_packet, meter, av, tv, sv, aux_a, aux_b,
                     tv_floor, tv_before_correction, tv_correction, correction_flag);
}

/* ========================= UI (native Luminol list) ========================= */

static int32_t clamp_setting(int32_t value, int32_t min, int32_t max)
{
    return s5_tl_ae_clamp(value, (S5TlAeRange){(int16_t)min, (int16_t)max});
}

static void set_policy(void *ctx, int32_t value)
{
    set_setting(ctx, value >= FACTORY_AE && value <= SHUTTER_FIRST ? value : FACTORY_AE);
}

static void set_switch_error(void *ctx, int32_t value)
{
    set_setting(ctx, clamp_setting(value, 0, 18));
}

static void set_switch_frames(void *ctx, int32_t value)
{
    set_setting(ctx, clamp_setting(value, 1, 99));
}

static void set_iso_min(void *ctx, int32_t value)
{
    set_setting(ctx, clamp_setting(value, S5_TL_ISO_MIN_STEP, get_setting(&s_iso_max)));
}

static void set_iso_max(void *ctx, int32_t value)
{
    set_setting(ctx, clamp_setting(value, get_setting(&s_iso_min), S5_TL_ISO_MAX_STEP));
}

static void set_shutter_min(void *ctx, int32_t value)
{
    set_setting(ctx, clamp_setting(value, S5_TL_SHUTTER_MIN_STEP, get_setting(&s_shutter_max)));
}

static void set_shutter_max(void *ctx, int32_t value)
{
    set_setting(ctx, clamp_setting(value, get_setting(&s_shutter_min), S5_TL_SHUTTER_MAX_STEP));
}

static void format_iso(void *ctx, char *buf, uint32_t len)
{
    static const uint16_t iso_values[] = {
        100, 125, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1250,
        1600, 2000, 2500, 3200, 4000, 5000, 6400, 8000, 10000, 12800,
        16000, 20000, 25600, 32000, 40000, 51200,
    };
    uint32_t pos = 0;
    int32_t i = clamp_setting(get_setting(ctx), S5_TL_ISO_MIN_STEP, S5_TL_ISO_MAX_STEP);
    buf[0] = '\0';
    s5_str_append(buf, &pos, len, "ISO ");
    s5_str_append_u32(buf, &pos, len, iso_values[i]);
}

/* Stock shutter notation: 1/60, 1", 1.3", 30" */
static void format_shutter(void *ctx, char *buf, uint32_t len)
{
    static const char *const speeds[] = {
        "1/16000", "1/13000", "1/10000", "1/8000", "1/6400", "1/5000",
        "1/4000", "1/3200", "1/2500", "1/2000", "1/1600", "1/1250",
        "1/1000", "1/800", "1/640", "1/500", "1/400", "1/320", "1/250",
        "1/200", "1/160", "1/125", "1/100", "1/80", "1/60", "1/50", "1/40",
        "1/30", "1/25", "1/20", "1/15", "1/13", "1/10", "1/8", "1/6",
        "1/5", "1/4", "1/3.2", "1/2.5", "1/2", "1/1.6", "1/1.3",
        "1\"", "1.3\"", "1.6\"", "2\"", "2.5\"", "3.2\"", "4\"", "5\"",
        "6\"", "8\"", "10\"", "13\"", "15\"", "20\"", "25\"", "30\"",
        "40\"", "50\"", "60\"",
    };
    int32_t i = clamp_setting(get_setting(ctx), S5_TL_SHUTTER_MIN_STEP, S5_TL_SHUTTER_MAX_STEP);
    s5_strcpy_lim(buf, speeds[i - S5_TL_SHUTTER_MIN_STEP], len);
}

static void format_ev(void *ctx, char *buf, uint32_t len)
{
    const uint32_t steps = (uint32_t)get_setting(ctx);
    const uint32_t remainder = steps % 3u;
    uint32_t pos = 0;
    buf[0] = '\0';
    if (steps >= 3u || remainder == 0)
        s5_str_append_u32(buf, &pos, len, steps / 3u);
    if (steps >= 3u && remainder != 0)
        s5_str_append_ch(buf, &pos, len, ' ');
    if (remainder != 0) {
        s5_str_append_u32(buf, &pos, len, remainder);
        s5_str_append(buf, &pos, len, "/3");
    }
    s5_str_append(buf, &pos, len, " EV");
}

static void format_frames(void *ctx, char *buf, uint32_t len)
{
    uint32_t pos = 0;
    buf[0] = '\0';
    s5_str_append_u32(buf, &pos, len, (uint32_t)get_setting(ctx));
    s5_str_append(buf, &pos, len, get_setting(ctx) == 1 ? S5_L(" shot", " 张") : S5_L(" shots", " 张"));
}

/* "未生效:需 A 档+自动 ISO" / "拍摄中:已接管 12 张" / "待机" */
static void format_status(void *ctx, char *buf, uint32_t len)
{
    (void)ctx;
    uint32_t pos = 0;
    buf[0] = '\0';
    if (get_setting(&s_policy) == FACTORY_AE) {
        s5_str_append(buf, &pos, len, S5_L("Stock AE", "原厂自动曝光"));
    } else if (timelapse_selected() && native_u8(TL_RUN_STATE) == TL_STATE_RUNNING) {
        s5_str_append(buf, &pos, len, S5_L("Shooting", "拍摄中"));
    } else {
        s5_str_append(buf, &pos, len, native_u8(TL_USER_ISO) == AE_AUTO_ISO ? S5_L("Standby", "待机") : S5_L("Set ISO to AUTO", "请将 ISO 设为 AUTO"));
    }
    const uint32_t n = __atomic_load_n(&s_applied, __ATOMIC_RELAXED);
    if (n) {
        s5_str_append(buf, &pos, len, S5_L("  Applied: ", "  已生效 "));
        s5_str_append_u32(buf, &pos, len, n);
        s5_str_append(buf, &pos, len, S5_L(" shots", " 张"));
    }
}

static const char *const s_policies[] = {S5_L("Stock", "原厂"), S5_L("ISO First", "ISO 优先"), S5_L("Shutter First", "快门优先")};
static const S5UiItemSpec s_items[] = {
    {
        .plugin_fourcc = TL_FOURCC, .item_id = 1, .kind = S5_UI_ENUM,
        .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON, .label = S5_L("Exposure Control", "曝光控制"),
        .enum_labels = s_policies, .enum_count = 3,
        .ctx = &s_policy, .get_val = get_setting, .set_val = set_policy,
        .help = S5_L("For Time Lapse Shot, A mode, ISO AUTO. Shutter First: slower shutter first, then ISO.",
                     "用于 A 模式、自动 ISO 的定时拍摄。快门优先：先放慢快门，再提高 ISO。"),
    }, {
        .plugin_fourcc = TL_FOURCC, .item_id = 2, .kind = S5_UI_INT,
        .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON, .label = S5_L("ISO Lower Limit", "ISO 下限"),
        .int_min = S5_TL_ISO_MIN_STEP, .int_max = S5_TL_ISO_MAX_STEP,
        .int_step = 1, .int_fast_step = 3, .format_val = format_iso,
        .ctx = &s_iso_min, .get_val = get_setting, .set_val = set_iso_min,
    }, {
        .plugin_fourcc = TL_FOURCC, .item_id = 3, .kind = S5_UI_INT,
        .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON, .label = S5_L("ISO Upper Limit", "ISO 上限"),
        .int_min = S5_TL_ISO_MIN_STEP, .int_max = S5_TL_ISO_MAX_STEP,
        .int_step = 1, .int_fast_step = 3, .format_val = format_iso,
        .ctx = &s_iso_max, .get_val = get_setting, .set_val = set_iso_max,
    }, {
        .plugin_fourcc = TL_FOURCC, .item_id = 4, .kind = S5_UI_INT,
        .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON, .label = S5_L("Fastest Shutter", "最快快门速度"),
        .int_min = S5_TL_SHUTTER_MIN_STEP, .int_max = S5_TL_SHUTTER_MAX_STEP,
        .int_step = 1, .int_fast_step = 3, .format_val = format_shutter,
        .ctx = &s_shutter_min, .get_val = get_setting, .set_val = set_shutter_min,
    }, {
        .plugin_fourcc = TL_FOURCC, .item_id = 5, .kind = S5_UI_INT,
        .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON, .label = S5_L("Slowest Shutter", "最慢快门速度"),
        .int_min = S5_TL_SHUTTER_MIN_STEP, .int_max = S5_TL_SHUTTER_MAX_STEP,
        .int_step = 1, .int_fast_step = 3, .format_val = format_shutter,
        .ctx = &s_shutter_max, .get_val = get_setting, .set_val = set_shutter_max,
        .help = S5_L("Always kept shorter than the shooting interval.", "自动限制在拍摄间隔以内。"),
    }, {
        .plugin_fourcc = TL_FOURCC, .item_id = 6, .kind = S5_UI_INT,
        .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON, .label = S5_L("Switch Threshold", "切换阈值"),
        .int_min = 0, .int_max = 18, .int_step = 1, .int_fast_step = 3,
        .ctx = &s_switch_error, .get_val = get_setting, .set_val = set_switch_error,
        .format_val = format_ev,
        .help = S5_L("Exposure error that must remain before the second setting starts to change.",
                     "第一项到达极限后，曝光误差超过此值才调整第二项。"),
    }, {
        .plugin_fourcc = TL_FOURCC, .item_id = 7, .kind = S5_UI_INT,
        .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON, .label = S5_L("Switch After", "连续张数"),
        .int_min = 1, .int_max = 99, .int_step = 1, .int_fast_step = 10,
        .ctx = &s_switch_frames, .get_val = get_setting, .set_val = set_switch_frames,
        .format_val = format_frames,
        .help = S5_L("Shots in a row that must exceed the threshold, to avoid flicker.",
                     "连续超过阈值达到此张数后才切换，以避免闪烁。"),
    }, {
        .plugin_fourcc = TL_FOURCC, .item_id = 8, .kind = S5_UI_INFO,
        .flags = S5_UI_FLAG_HIGHLIGHT_ON | S5_UI_FLAG_LIVE, .refresh_ms = 1000u,
        .label = S5_L("Status", "状态"), .format_val = format_status,
    },
};

static void load_saved_settings(const S5CoreApi *api)
{
    /* A DevLink reload runs plugin init without the Core's boot-time UI load. */
    if (!api->kv_open_self || !api->kv_get_i32)
        return;
    const S5KvHandle cfg = api->kv_open_self();
    if (cfg == S5_KV_INVALID_HANDLE)
        return;

    for (size_t i = 0; i < sizeof(s_items) / sizeof(s_items[0]); ++i) {
        const S5UiItemSpec *item = &s_items[i];
        if (!(item->flags & S5_UI_FLAG_PERSIST))
            continue;
        char key[12];
        key[0] = '_'; key[1] = 'u'; key[2] = 'i'; key[3] = '.'; key[4] = '\0';
        uint32_t pos = 4u;
        int32_t value;
        s5_str_append_u32(key, &pos, sizeof(key), item->item_id);
        if (api->kv_get_i32(cfg, key, &value) == S5_KV_OK)
            item->set_val(item->ctx, value);
    }
}

static bool stock_bl(uint32_t address, uint16_t first, uint16_t second)
{
    if (s5_addr_is_protected(address, 4u))
        return false;
    const volatile uint16_t *instruction = (const volatile uint16_t *)(uintptr_t)address;
    return instruction[0] == first && instruction[1] == second;
}

static void timelapse_deinit(void)
{
    __atomic_store_n(&s_enabled, 0u, __ATOMIC_RELEASE);
    for (uint32_t i = s_hook_n; i-- > 0u; )
        (void)s_api->hook_remove(s_hook_ids[i]);
    s_hook_n = 0u;
}

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api)
{
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR ||
        api->struct_size < offsetof(S5CoreApi, register_deinit) + sizeof(api->register_deinit) ||
        !api->register_deinit || !api->hook_bl || !api->hook_remove)
        return -1;
    s_api = api;
    s_hook_n = 0u;

    if (!stock_bl(TL_STATE_CALL, 0xF5B1u, 0xFDE3u) ||
        !stock_bl(TL_RELEASE_CALL, 0xF012u, 0xF899u) ||
        !stock_bl(TL_RECORD_AE_CALL, 0xF7FFu, 0xF95Bu)) {
        api->log_str("[timelaps] stock exposure sites differ\n");
        return -2;
    }
    if (api->register_deinit(timelapse_deinit) != 0)
        return -3;

    if (api->hook_bl(TL_STATE_CALL, (void *)on_interval_state, &s_hook_ids[s_hook_n],
                     (void **)&s_next_state) != S5_HOOK_OK)
        return -4;
    s_hook_n++;
    if (api->hook_bl(TL_RELEASE_CALL, (void *)on_interval_release, &s_hook_ids[s_hook_n],
                     (void **)&s_next_release) != S5_HOOK_OK)
        return -4;
    s_hook_n++;
    if (api->hook_bl(TL_RECORD_AE_CALL, (void *)record_ae, &s_hook_ids[s_hook_n],
                     (void **)&s_next_record_ae) != S5_HOOK_OK)
        return -4;
    s_hook_n++;

    const S5UiHandle l1 = api->ui_add_l1_tab(S5_L("Time Lapse Shot", "定时拍摄"), TL_FOURCC);
    if (l1 < 0)
        return -5;
    for (size_t i = 0; i < sizeof(s_items) / sizeof(s_items[0]); ++i) {
        if (api->ui_register_item(l1, &s_items[i]) < 0)
            return -5;
    }

    load_saved_settings(api);
    __atomic_store_n(&s_enabled, 1u, __ATOMIC_RELEASE);
    api->trace_push('T');
    api->log_str("[timelaps] Time Lapse exposure rules ready (port of #66)\n");
    return 0;
}
