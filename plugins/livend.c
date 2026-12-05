/* Live ND (multi-exposure auto-sequence) Plugin: livend.s5p (strict FAT32 8.3)  [EXPERIMENTAL]
 *
 * Stock DC-S5 Multiple Exposure with "Auto Gain: ON" averages frames: the stock parameter
 * builder 0x0676BB0A sets the next-frame weight to 0x400/(n+1) (Q10) in 0x08C52510+2, i.e. a
 * running mean. Averaging N frames of the same scene = a log2(N)-stop ND for moving parts.
 * The stock UI needs a shutter press plus "Next" after every frame and stops at 4 frames
 * (4 full-frame retake slots at 0x08FA8A54, ~49 MB each).
 *
 * This plugin only presses stock keys for the user (no firmware state is written):
 *   user starts Multiple Exposure in the stock menu and takes frame 1 ->
 *   plugin: [wait for the review popup] SET ("Next") -> shutter -> ... until N frames ->
 *   finish: N == 4 -> SET (popup shows Retake/Exit with Exit focused);
 *           N <  4 -> DOWN, DOWN, SET ("Next"/"Retake"/"Exit" -> Exit).
 *
 * Firmware facts (V2.90, verified on camera 2026-12-03 over DevLink):
 *   0x08F80C30 +0 u16 frames taken, +4 u8 session active (0x0676C24C init, 0x06774D94 ++).
 *   Popup after each frame: Next / Retake / Exit, "Next" focused; after frame 4: Retake / Exit,
 *   "Exit" focused. SET = bank 0 mask 0x10, shutter half+full = bank 0 mask 0x300.
 */
#include <stddef.h>
#include <stdint.h>
#include "s5_plugin_abi.h"
#include "common/s5_common.h"

#define FOURCC_LVND          0x444E564Cu /* "LVND" */

#define VA_ME_STATE          0x08F80C30u
#define ME_COUNT_U16(b)      (*(const volatile uint16_t *)(uintptr_t)((b) + 0u))
#define ME_ACTIVE_U8(b)      (*(const volatile uint8_t *)(uintptr_t)((b) + 4u))
#define ME_STOCK_MAX         4u

#define K_BANK               0u
#define K_SET                0x00000010u
#define K_DOWN               0x00000008u
#define K_SHUTTER            0x00000300u

#define LVN_POPUP_WAIT_MS    1500u   /* frame counted -> review popup ready */
#define LVN_NEXT_WAIT_MS     1200u   /* "Next" -> live view ready for the next frame */
#define LVN_SHOT_TIMEOUT_MS  180000u /* covers long manual exposures + processing */
#define LVN_PRESS_POLLS      3u      /* ~60 ms */
#define LVN_SHUTTER_POLLS    100u    /* ~2 s: half+full together; AF-S needs time to lock (300 ms never fired) */

enum { PH_IDLE = 0, PH_POPUP, PH_NEXT, PH_SHOT, PH_DONE };

static const S5CoreApi *s_api      = 0;
static int              s_tick     = -1;
static volatile uint8_t s_deinited = 0u;

static int32_t s_enable = 0;
static int32_t s_frames = 2;   /* index: 0 -> 2 frames, 1 -> 3, 2 -> 4 */
static const char *const FRAME_LABELS[] = { "2 张 (1 档)", "3 张 (1.6 档)", "4 张 (2 档)" };

static uint8_t  s_phase   = PH_IDLE;
static uint8_t  s_active  = 0u;
static uint16_t s_last    = 0u;
static uint32_t s_due     = 0u;
static uint32_t s_presses = 0u;
static uint8_t  s_fail    = 0u;

static uint32_t target_frames(void) {
    uint32_t i = (s_frames >= 0 && s_frames <= 2) ? (uint32_t)s_frames : 2u;
    return 2u + i;
}

static int due(uint32_t now) { return (int32_t)(now - s_due) >= 0; }

static int press(uint32_t mask, uint32_t polls) {
    if (s_api->key_remote_press(K_BANK, mask, polls) != 0)
        return -1;
    s_presses++;
    return 0;
}

static int can_press(void) {
    if (s_api->ui_is_open && s_api->ui_is_open())
        return 0;  /* Luminol menu would swallow the key */
    return s_api->key_remote_pending() == 0u;
}

static void lvn_tick(void *ctx, uint32_t now) {
    (void)ctx;
    if (s_deinited)
        return;
    uint8_t  active = ME_ACTIVE_U8(VA_ME_STATE) ? 1u : 0u;
    uint16_t n      = ME_COUNT_U16(VA_ME_STATE);

    if (!s_enable || !active) {
        s_active = active;
        s_last   = n;
        s_phase  = PH_IDLE;
        return;
    }
    if (!s_active) {          /* a new stock session started */
        s_active = 1u;
        s_last   = n;
        s_phase  = PH_IDLE;
        s_fail   = 0u;
    }
    if (n < s_last) {         /* user chose "Retake": wait for the user's own re-shot */
        s_last  = n;
        s_phase = PH_IDLE;
        return;
    }
    if (n > s_last) {         /* a frame was just counted */
        s_last  = n;
        s_phase = (n >= 1u) ? PH_POPUP : PH_IDLE;
        s_due   = now + LVN_POPUP_WAIT_MS;
        return;
    }

    switch (s_phase) {
    case PH_POPUP:
        if (!due(now) || !can_press())
            return;
        if (n < target_frames() && n < ME_STOCK_MAX) {
            if (press(K_SET, LVN_PRESS_POLLS) == 0) {         /* "Next" */
                s_phase = PH_NEXT;
                s_due   = now + LVN_NEXT_WAIT_MS;
            }
        } else {
            int rc = 0;
            if (n < ME_STOCK_MAX) {                           /* focus "Exit" */
                rc |= press(K_DOWN, LVN_PRESS_POLLS);
                rc |= press(K_DOWN, LVN_PRESS_POLLS);
            }
            rc |= press(K_SET, LVN_PRESS_POLLS);              /* "Exit" -> stock save */
            (void)rc;
            s_phase = PH_DONE;
        }
        return;
    case PH_NEXT:
        if (!due(now) || !can_press())
            return;
        if (press(K_SHUTTER, LVN_SHUTTER_POLLS) == 0) {
            s_phase = PH_SHOT;
            s_due   = now + LVN_SHOT_TIMEOUT_MS;
        }
        return;
    case PH_SHOT:
        if (due(now)) {       /* no frame counted: stop, leave the session to the user */
            s_phase = PH_DONE;
            s_fail  = 1u;
            if (s_api->ui_toast)
                s_api->ui_toast("Live ND：快门没有触发，已停止自动连拍", 2500u);
        }
        return;
    default:
        return;
    }
}

/* ========================= UI ========================= */

static int32_t get_i32(void *ctx) { return *(int32_t *)ctx; }
static void set_i32(void *ctx, int32_t v) { *(int32_t *)ctx = v; }

static void fmt_status(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    static const char *const PH[] = { "等第 1 张", "等弹窗", "下一个", "拍摄中", "完成" };
    uint32_t p = 0u;
    if (!buf || cap < 8u) return;
    buf[0] = '\0';
    s5_str_append(buf, &p, cap, ME_ACTIVE_U8(VA_ME_STATE) ? "多重曝光中 " : "未开始 ");
    s5_str_append_u32(buf, &p, cap, ME_COUNT_U16(VA_ME_STATE));
    s5_str_append(buf, &p, cap, "/");
    s5_str_append_u32(buf, &p, cap, target_frames());
    s5_str_append(buf, &p, cap, " ");
    s5_str_append(buf, &p, cap, PH[s_phase < 5u ? s_phase : 0u]);
    if (s_fail) s5_str_append(buf, &p, cap, "(超时)");
    s5_str_append(buf, &p, cap, " 按:");
    s5_str_append_u32(buf, &p, cap, s_presses);
}

static void lvn_on_deinit(void) {
    s_deinited = 1u;
    __asm__ volatile("dmb ish" ::: "memory");
    if (s_api && s_tick >= 0 && s_api->tick_remove)
        (void)s_api->tick_remove(s_tick);
    s_tick = -1;
}

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api) {
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR)
        return -1;
    if (api->struct_size < (uint32_t)(offsetof(S5CoreApi, key_remote_pending) + sizeof(api->key_remote_pending)) ||
        !api->tick_add || !api->tick_remove || !api->key_remote_press || !api->key_remote_pending)
        return -2; /* needs a Core with heartbeat ticks + remote key presses */
    s_api = api;
    s_deinited = 0u;
    s_phase = PH_IDLE;
    s_active = 0u;
    s_last = 0u;
    s_presses = 0u;
    s_fail = 0u;

    if (api->struct_size >= (uint32_t)(offsetof(S5CoreApi, register_deinit) + sizeof(api->register_deinit)) &&
        api->register_deinit)
        (void)api->register_deinit(lvn_on_deinit);

    S5UiHandle l1 = api->ui_add_l1_tab("Live ND", FOURCC_LVND);
    if (l1 < 0) return -10;

    static const S5UiItemSpec items[3] = {
        {
            .plugin_fourcc = FOURCC_LVND, .item_id = 1u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "多重曝光自动连拍(实验)",
            .ctx = &s_enable, .get_val = get_i32, .set_val = set_i32,
            .help = "原厂菜单：多重曝光 → 自动增益 ON → 开始\n自己拍第 1 张，之后插件自动按「下一个」和快门\n拍够张数后自动「退出」保存；需三脚架",
        },
        {
            .plugin_fourcc = FOURCC_LVND, .item_id = 2u, .kind = S5_UI_ENUM,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "张数",
            .enum_labels = FRAME_LABELS, .enum_count = 3u,
            .ctx = &s_frames, .get_val = get_i32, .set_val = set_i32,
            .help = "原厂多重曝光最多 4 张",
        },
        {
            .plugin_fourcc = FOURCC_LVND, .item_id = 3u, .kind = S5_UI_INFO,
            .flags = S5_UI_FLAG_HIGHLIGHT_ON | S5_UI_FLAG_LIVE,
            .refresh_ms = 250u,
            .label = "状态",
            .format_val = fmt_status,
        },
    };
    for (uint32_t i = 0u; i < 3u; ++i)
        if (api->ui_register_item(l1, &items[i]) < 0)
            return -11;

    s_tick = api->tick_add(lvn_tick, 0);
    if (s_tick < 0)
        return -12;

    api->trace_push('N');
    api->log_str("[livend] multi-exposure auto-sequence ready (experimental)\n");
    return 0;
}
