/* Handheld High Resolution (menu toggle) Plugin: hhrs.s5p (strict FAT32 8.3)  [EXPERIMENTAL]
 *
 * DC-S5 V2.90 still contains the full stock handheld High Resolution path (shot mode 0x502,
 * IPU HandHeldModeSW, hheld_* tuning). The only thing missing is a menu entry: the hidden
 * setting byte 0x08CC57C8 is never written by the S5 UI. Stock code already treats
 * 0x08CC57C8 != 0 as "handheld HRS": 0x066866D0 keeps IBIS enabled in HRS, 0x06784148 uses the
 * handheld shutter range, and the mode selector picks 0x502. See docs/research/HANDHELD_HIGHRES.md.
 *
 * This plugin only exposes that byte as a Luminol menu toggle (RAM only, no NAND):
 *   ON  -> remember the stock value, write 1;
 *   OFF / unload / shutdown -> restore the stock value.
 * Use: turn it ON, keep the body Image Stabilizer ON, then enter High Resolution Mode from the
 * stock menu (or an Fn key). Not yet verified on a real camera.
 */
#include <stddef.h>
#include <stdint.h>
#include "s5_plugin_abi.h"
#include "common/s5_common.h"

#define FOURCC_HHRS           0x53524848u /* "HHRS" */

#define VA_HRS_ON_U8          0x08CC57C2u /* stock: 1 = High Resolution Mode active */
#define VA_HRS_HANDHELD_U8    0x08CC57C8u /* stock hidden setting: != 0 -> handheld HRS */
#define VA_REC_CTX_PP         0x08FA84B0u /* *(*(pp)+4) = rec_cmn_prm */
#define REC_SHOT_MODE_OFF     0x5B8u      /* rec_cmn_prm->sShotModeInfo.eREC_ShotMode */

static const S5CoreApi *s_api = 0;
static int32_t  s_handheld = 0;
static uint8_t  s_saved    = 0u;
static uint8_t  s_orig     = 0u;

static uint8_t rd8(uint32_t va) { return *(const volatile uint8_t *)(uintptr_t)va; }
static void wr8(uint32_t va, uint8_t v) {
    *(volatile uint8_t *)(uintptr_t)va = v;
    __asm__ volatile("dmb ish" ::: "memory");
}

static void hh_apply(void) {
    if (s_saved)
        return;
    s_orig  = rd8(VA_HRS_HANDHELD_U8);
    s_saved = 1u;
    wr8(VA_HRS_HANDHELD_U8, 1u);
}

static void hh_restore(void) {
    if (!s_saved)
        return;
    wr8(VA_HRS_HANDHELD_U8, s_orig);
    s_saved = 0u;
}

static int ram_ptr_ok(uint32_t p) { return p >= 0x08000000u && p < 0x0C000000u && (p & 3u) == 0u; }

static uint32_t shot_mode(void) {
    uint32_t pp = *(const volatile uint32_t *)(uintptr_t)VA_REC_CTX_PP;
    if (!ram_ptr_ok(pp)) return 0u;
    uint32_t rec = *(const volatile uint32_t *)(uintptr_t)(pp + 4u);
    if (!ram_ptr_ok(rec)) return 0u;
    return *(const volatile uint32_t *)(uintptr_t)(rec + REC_SHOT_MODE_OFF);
}

/* ========================= UI ========================= */

static int32_t get_handheld(void *ctx) { (void)ctx; return s_handheld; }
static void set_handheld(void *ctx, int32_t v) {
    (void)ctx;
    s_handheld = v ? 1 : 0;
    if (s_handheld) hh_apply();
    else            hh_restore();
}

static void fmt_status(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    uint32_t p = 0u;
    if (!buf || cap < 8u) return;
    buf[0] = '\0';
    s5_str_append(buf, &p, cap, rd8(VA_HRS_ON_U8) == 1u ? "高像素:开 " : "高像素:关 ");
    s5_str_append(buf, &p, cap, "手持位:");
    s5_str_append_u32(buf, &p, cap, rd8(VA_HRS_HANDHELD_U8));
    uint32_t m = shot_mode();
    s5_str_append(buf, &p, cap, " 模式:");
    s5_str_append(buf, &p, cap, m == 0x502u ? "手持" : (m == 0x501u ? "三脚架" : "-"));
}

static void hh_on_deinit(void) {
    hh_restore();
}

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api) {
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR)
        return -1;
    s_api = api;
    s_saved = 0u;
    s_handheld = 0;

    if (api->struct_size >= (uint32_t)(offsetof(S5CoreApi, register_deinit) + sizeof(api->register_deinit)) &&
        api->register_deinit)
        (void)api->register_deinit(hh_on_deinit);

    S5UiHandle l1 = api->ui_add_l1_tab("手持高像素", FOURCC_HHRS);
    if (l1 < 0) return -10;

    static const S5UiItemSpec items[2] = {
        {
            .plugin_fourcc = FOURCC_HHRS, .item_id = 1u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "手持高像素(实验)",
            .ctx = 0, .get_val = get_handheld, .set_val = set_handheld,
            .help = "打开原厂隐藏的手持高像素路径（只改内存，关闭或卸载即恢复）\n"
                    "需开启机身防抖；之后从原厂菜单或 Fn 键进入高像素模式",
        },
        {
            .plugin_fourcc = FOURCC_HHRS, .item_id = 2u, .kind = S5_UI_INFO,
            .flags = S5_UI_FLAG_HIGHLIGHT_ON | S5_UI_FLAG_LIVE,
            .refresh_ms = 500u,
            .label = "状态",
            .format_val = fmt_status,
        },
    };
    for (uint32_t i = 0u; i < 2u; ++i)
        if (api->ui_register_item(l1, &items[i]) < 0)
            return -11;

    api->trace_push('R');
    api->log_str("[hhrs] handheld high-res menu toggle ready (experimental)\n");
    return 0;
}
