/* Drive-Dial High Resolution Mode Plugin: hrdial.s5p (strict FAT32 8.3)  [EXPERIMENTAL]
 *
 * The DC-S5 drive dial has no High-Res position. This plugin turns one of the two burst
 * positions (Burst 1 / Burst 2) into a "High Resolution Mode" position:
 *
 *   1. Raw key-packet pre-filter (CoreApi.key_pkt_filter_add, runs at 0x06642F5C BEFORE the
 *      stock firmware latches the packet): while the physical dial sits on the chosen burst
 *      position, the drive-dial nibble pkt+0x30[7:4] is rewritten to SINGLE (0). The stock
 *      dial-change handler (0x06640E4E: compares against latched copy 0x08CA967C+0x30, posts
 *      event 0xCA, then latches) therefore sees "Single", so the camera never enters burst.
 *   2. High Resolution Mode itself is switched by the stock firmware: the plugin synthesizes
 *      one press (held/trig -> held -> release) of a physical Fn key that the user has assigned
 *      to "High Resolution Mode" in the official Fn settings. The plugin reads the stock HRS
 *      state byte 0x08CC57C2 (1 = on) to decide whether a press is needed and verifies it after
 *      each press, so it never toggles blindly (max 3 attempts per dial move).
 *   3. Optional "Handheld (experimental)": while active, writes 0x08CC57C8 = 1 (hidden handheld
 *      HRS setting, see docs/research/HANDHELD_HIGHRES.md) BEFORE turning HRS on, and restores
 *      the original byte when leaving / unloading. Pure RAM, no NAND writes.
 *
 * Firmware facts (V2.90 static RE, not yet hardware-verified):
 *   - Drive dial codes (stock remote key table 0x06F102E0): SINGLE=0, INTERVAL=1, POST_FOCUS=3,
 *     SELF=4, BURST=5, 6K/4K PHOTO=6, BURST2=7. Core decodes the same nibble (s5_key.c).
 *   - Effective drive mode getter 0x0664B424 falls back to this latched nibble.
 * Leaving the burst position stops the rewrite; the firmware then sees the real dial and the
 * plugin presses the Fn key once more to turn HRS off (only if it turned it on itself).
 */
#include <stddef.h>
#include <stdint.h>
#include "s5_plugin_abi.h"
#include "common/s5_common.h"

#define FOURCC_HRDL            0x4C445248u /* "HRDL" */

#define VA_HRS_ON_U8           0x08CC57C2u /* stock: 1 = High Resolution Mode on */
#define VA_HRS_HANDHELD_U8     0x08CC57C8u /* stock hidden setting: != 0 -> handheld HRS path */

#define DIAL_SINGLE            0u
#define DIAL_BURST1            5u
#define DIAL_BURST2            7u

#define HRD_SETTLE_POLLS       40u  /* ~800 ms between dial move / press and the next check */
#define HRD_HOLD_POLLS         4u   /* synthesized press held for ~80 ms */
#define HRD_MAX_ATTEMPTS       3u

/* Physical Fn keys in key packet bank b0 (pkt[0]=held, [1]=trig, [3]=release; see s5_key.c) */
static const uint32_t FN_MASKS[] = { 0x00100000u, 0x00400000u, 0x80000000u };
static const char *const FN_LABELS[] = { "Fn2 (前)", "Fn4", "Fn5" };
#define FN_COUNT               3u
static const char *const POS_LABELS[] = { "连拍 1", "连拍 2" };

static const S5CoreApi *s_api       = 0;
static int              s_filter    = -1;
static volatile uint8_t s_deinited  = 0u;

/* Persistent settings */
static int32_t s_enable   = 0;
static int32_t s_pos      = 1;  /* 0 = Burst 1, 1 = Burst 2 */
static int32_t s_fn       = 1;  /* index into FN_MASKS (default Fn4) */
static int32_t s_handheld = 0;

/* Runtime state (owned by the uiTSK poll that runs the filter) */
static uint8_t  s_on_target  = 0u;
static uint8_t  s_we_on      = 0u;  /* we switched HRS on and owe the "off" press */
static uint8_t  s_phase      = 0u;  /* 0 idle, 1 press edge, 2 holding, 3 release edge */
static uint8_t  s_hold       = 0u;
static uint8_t  s_attempts   = 0u;
static uint8_t  s_warned     = 0u;
static uint16_t s_cool       = 0u;
static uint8_t  s_last_dial  = 0xFFu;
static uint8_t  s_hh_saved   = 0u;
static uint8_t  s_hh_orig    = 0u;
static uint32_t s_presses    = 0u;

static inline uint8_t rd8(uint32_t va) { return *(const volatile uint8_t *)(uintptr_t)va; }
static inline void wr8(uint32_t va, uint8_t v) {
    *(volatile uint8_t *)(uintptr_t)va = v;
    __asm__ volatile("dmb ish" ::: "memory");
}

static uint32_t target_dial(void) { return s_pos ? DIAL_BURST2 : DIAL_BURST1; }
static uint32_t fn_mask(void) {
    uint32_t i = (s_fn >= 0 && (uint32_t)s_fn < FN_COUNT) ? (uint32_t)s_fn : 1u;
    return FN_MASKS[i];
}

static void hh_apply(void) {
    if (!s_handheld || s_hh_saved)
        return;
    s_hh_orig  = rd8(VA_HRS_HANDHELD_U8);
    s_hh_saved = 1u;
    wr8(VA_HRS_HANDHELD_U8, 1u);
}

static void hh_restore(void) {
    if (!s_hh_saved)
        return;
    wr8(VA_HRS_HANDHELD_U8, s_hh_orig);
    s_hh_saved = 0u;
}

static int hrd_can_press(const uint32_t *pkt) {
    if (s_api->ui_is_open && s_api->ui_is_open())
        return 0; /* Luminol UI would swallow the synthesized key */
    if (s_api->struct_size >= (uint32_t)(offsetof(S5CoreApi, is_live_shooting_view) + sizeof(s_api->is_live_shooting_view)) &&
        s_api->is_live_shooting_view && !s_api->is_live_shooting_view())
        return 0;
    /* never mix with a real key event in the same poll */
    return (pkt[0] | pkt[1] | pkt[3] | pkt[4] | pkt[5] | pkt[7]) == 0u;
}

static void hrd_filter(void *ctx, uint32_t *pkt) {
    (void)ctx;
    if (s_deinited || !pkt)
        return;
    uint8_t *pb   = (uint8_t *)pkt;
    uint32_t dial = (uint32_t)(pb[0x30u] >> 4) & 0x0Fu;
    s_last_dial   = (uint8_t)dial;

    uint8_t on_target = (s_enable && dial == target_dial()) ? 1u : 0u;
    if (on_target)
        pb[0x30u] = (uint8_t)((pb[0x30u] & 0x0Fu) | (DIAL_SINGLE << 4));

    if (on_target != s_on_target) {
        s_on_target = on_target;
        s_attempts  = 0u;
        s_warned    = 0u;
        s_cool      = HRD_SETTLE_POLLS;  /* let the firmware digest the (rewritten) dial move */
        if (on_target)
            hh_apply();
    }

    /* Synthesized Fn press: edge -> hold -> release */
    if (s_phase != 0u) {
        uint32_t m = fn_mask();
        if (s_phase == 1u) {
            pkt[0] |= m; pkt[1] |= m;
            s_phase = 2u; s_hold = 0u;
        } else if (s_phase == 2u) {
            pkt[0] |= m;
            if (++s_hold >= HRD_HOLD_POLLS)
                s_phase = 3u;
        } else {
            pkt[3] |= m;
            s_phase = 0u;
            s_cool  = HRD_SETTLE_POLLS;
        }
        return;
    }
    if (s_cool) {
        s_cool--;
        return;
    }

    uint8_t hrs = (rd8(VA_HRS_ON_U8) == 1u) ? 1u : 0u;
    if (!on_target) {
        if (!s_we_on || !hrs) {
            s_we_on = 0u;
            hh_restore();
            return;
        }
    } else if (hrs) {
        return;  /* already in High Resolution Mode */
    }

    if (s_attempts >= HRD_MAX_ATTEMPTS) {
        if (!s_warned && s_api->ui_toast) {
            s_warned = 1u;
            s_api->ui_toast("高像素拨盘：Fn 键没有切换高像素\n请在原厂 Fn 键设置里分配「高像素模式」", 2500u);
        }
        return;
    }
    if (!hrd_can_press(pkt))
        return;
    s_attempts++;
    s_presses++;
    if (on_target)
        s_we_on = 1u;
    uint32_t m = fn_mask();
    pkt[0] |= m; pkt[1] |= m;  /* press edge in this very poll */
    s_phase = 2u;
    s_hold  = 0u;
}

/* ========================= UI ========================= */

static int32_t get_i32(void *ctx) { return *(int32_t *)ctx; }

static void set_i32(void *ctx, int32_t v) {
    *(int32_t *)ctx = v;
    s_attempts = 0u;
    s_warned   = 0u;
}

static void set_handheld(void *ctx, int32_t v) {
    (void)ctx;
    s_handheld = v ? 1 : 0;
    if (!s_handheld)
        hh_restore();
    else if (s_on_target)
        hh_apply();
}

static void fmt_status(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    uint32_t p = 0u;
    if (!buf || cap < 8u) return;
    buf[0] = '\0';
    s5_str_append(buf, &p, cap, "拨盘:");
    if (s_last_dial == 0xFFu) s5_str_append(buf, &p, cap, "?");
    else s5_str_append_u32(buf, &p, cap, s_last_dial);
    s5_str_append(buf, &p, cap, s_on_target ? "(接管)" : "");
    s5_str_append(buf, &p, cap, " 高像素:");
    s5_str_append(buf, &p, cap, rd8(VA_HRS_ON_U8) == 1u ? "开" : "关");
    s5_str_append(buf, &p, cap, " 手持位:");
    s5_str_append_u32(buf, &p, cap, rd8(VA_HRS_HANDHELD_U8));
    s5_str_append(buf, &p, cap, " 按:");
    s5_str_append_u32(buf, &p, cap, s_presses);
}

static void hrd_on_deinit(void) {
    s_deinited = 1u;
    __asm__ volatile("dmb ish" ::: "memory");
    if (s_api && s_filter >= 0 && s_api->key_pkt_filter_remove)
        (void)s_api->key_pkt_filter_remove(s_filter);
    s_filter = -1;
    hh_restore();
}

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api) {
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR)
        return -1;
    if (api->struct_size < (uint32_t)(offsetof(S5CoreApi, key_pkt_filter_remove) + sizeof(api->key_pkt_filter_remove)) ||
        !api->key_pkt_filter_add || !api->key_pkt_filter_remove)
        return -2; /* needs a Core with the raw packet pre-filter */
    s_api = api;
    s_deinited = 0u;
    s_on_target = s_we_on = s_phase = s_attempts = s_warned = s_hh_saved = 0u;
    s_cool = 0u;
    s_last_dial = 0xFFu;
    s_presses = 0u;

    if (api->struct_size >= (uint32_t)(offsetof(S5CoreApi, register_deinit) + sizeof(api->register_deinit)) &&
        api->register_deinit)
        (void)api->register_deinit(hrd_on_deinit);

    S5UiHandle l1 = api->ui_add_l1_tab("高像素拨盘", FOURCC_HRDL);
    if (l1 < 0) return -10;

    static const S5UiItemSpec items[5] = {
        {
            .plugin_fourcc = FOURCC_HRDL, .item_id = 1u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "连拍档 → 高像素(实验)",
            .ctx = &s_enable, .get_val = get_i32, .set_val = set_i32,
            .help = "拨到所选连拍档时按单拍处理，并自动开启原厂高像素模式\n离开该档自动关闭\n需先在原厂 Fn 键设置里把下面的 Fn 分配为「高像素模式」",
        },
        {
            .plugin_fourcc = FOURCC_HRDL, .item_id = 2u, .kind = S5_UI_ENUM,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "占用的拨盘档位",
            .enum_labels = POS_LABELS, .enum_count = 2u,
            .ctx = &s_pos, .get_val = get_i32, .set_val = set_i32,
        },
        {
            .plugin_fourcc = FOURCC_HRDL, .item_id = 3u, .kind = S5_UI_ENUM,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "高像素 Fn 键",
            .enum_labels = FN_LABELS, .enum_count = FN_COUNT,
            .ctx = &s_fn, .get_val = get_i32, .set_val = set_i32,
            .help = "插件会模拟按一下这个键\n它在原厂菜单里必须设为「高像素模式」",
        },
        {
            .plugin_fourcc = FOURCC_HRDL, .item_id = 4u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "手持高像素(实验)",
            .ctx = &s_handheld, .get_val = get_i32, .set_val = set_handheld,
            .help = "接管期间把隐藏设置 0x08CC57C8 置 1（只改内存）\n需开启机身防抖；离开该档或卸载时恢复",
        },
        {
            .plugin_fourcc = FOURCC_HRDL, .item_id = 5u, .kind = S5_UI_INFO,
            .flags = S5_UI_FLAG_HIGHLIGHT_ON | S5_UI_FLAG_LIVE,
            .refresh_ms = 250u,
            .label = "状态",
            .format_val = fmt_status,
        },
    };
    for (uint32_t i = 0u; i < 5u; ++i)
        if (api->ui_register_item(l1, &items[i]) < 0)
            return -11;

    s_filter = api->key_pkt_filter_add(hrd_filter, 0);
    if (s_filter < 0)
        return -12;

    api->trace_push('H');
    api->log_str("[hrdial] drive-dial High Resolution Mode plugin ready (experimental)\n");
    return 0;
}
