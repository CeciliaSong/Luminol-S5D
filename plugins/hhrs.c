/* Handheld High Resolution (menu toggle) Plugin: hhrs.s5p (strict FAT32 8.3)  [EXPERIMENTAL]
 *
 * DC-S5 V2.90 still contains the full stock handheld High Resolution path (shot mode 0x502,
 * IPU HandHeldModeSW, hheld_* tuning) that the S5II exposes as "Handheld High Resolution".
 * The S5 UI never writes the hidden setting. It lives in two places:
 *   store  0x062AFD48 (persistent settings block, read by the menu getter 0x06466658)
 *   mirror 0x08CC57C8 (read by the IBIS gate 0x066866D0, shutter range 0x06784148, mode select)
 * The stock setter 0x06466660 writes both, raises the rec-param dirty flag (0x066B16D6:
 * *(0x08CA8078+0x48C)=1) and runs the settings-change notifier 0x0645CED6, so the camera
 * re-derives the shot mode (0x501 tripod -> 0x502 handheld) and keeps IBIS on.
 * v1 only poked the mirror: nothing was re-derived and entering HRS reverted to the tripod path
 * (EXIF "Image Stabilizer: Off", OSD IBIS OFF). v2 calls the stock setter, like the S5 network
 * settings path (setting id 0x5A, 0x068AB6DE) does.
 *
 *   ON  -> setter(1)    OFF -> setter(0) (stock S5 value)
 *   unload / power-off -> plain RAM restore of store + mirror (no notifier during shutdown)
 * The setter is fingerprint-checked; on a mismatch the plugin stays read-only.
 */
#include <stddef.h>
#include <stdint.h>
#include "s5_plugin_abi.h"
#include "common/s5_common.h"

#define FOURCC_HHRS           0x53524848u /* "HHRS" */

#define VA_HRS_ON_U8          0x08CC57C2u /* stock: 1 = High Resolution Mode active */
#define VA_HRS_HH_MIRROR_U8   0x08CC57C8u /* stock hidden setting mirror: != 0 -> handheld HRS */
#define VA_HRS_HH_STORE_U8    0x062AFD48u /* stock hidden setting store (persistent block) */
#define VA_HRS_HH_SET_FN      0x06466660u /* void set(u8 v): store + mirror + dirty + notify */
#define VA_REC_CTX_PP         0x08FA84B0u /* *(*(pp)+4) = rec_cmn_prm */
#define REC_SHOT_MODE_OFF     0x5B8u      /* rec_cmn_prm->sShotModeInfo.eREC_ShotMode */

typedef void (*hh_set_fn)(uint32_t v);

static const S5CoreApi *s_api = 0;
static int32_t  s_handheld = 0;
static uint8_t  s_touched  = 0u;
static uint8_t  s_fw_ok    = 0u;

static uint8_t rd8(uint32_t va) { return *(const volatile uint8_t *)(uintptr_t)va; }
static uint32_t rd32(uint32_t va) { return *(const volatile uint32_t *)(uintptr_t)va; }
static void wr8(uint32_t va, uint8_t v) {
    *(volatile uint8_t *)(uintptr_t)va = v;
    __asm__ volatile("dmb ish" ::: "memory");
}

/* MC801 V2.90 0x06466660: ldr r1,=0x062AFD9B; push {r4,lr}; subs r1,#0x53; strb r0,[r1];
 * ldr r1,=0x08CC57D0; subs r1,#8; strb r0,[r1]; bl 0x066B16D6 ... b.w 0x0645CED6 */
static int hh_fw_verify(void) {
    return rd32(VA_HRS_HH_SET_FN + 0x0u) == 0xB5104932u &&
           rd32(VA_HRS_HH_SET_FN + 0x4u) == 0x70083953u &&
           rd32(VA_HRS_HH_SET_FN + 0x8u) == 0x3908492Du &&
           rd32(VA_HRS_HH_SET_FN + 0xCu) == 0xF24B7008u &&
           rd32(0x0646672Cu) == 0x062AFD9Bu &&
           rd32(0x06466720u) == 0x08CC57D0u;
}

static void hh_set(uint8_t v) {
    if (!s_fw_ok) return;
    ((hh_set_fn)(uintptr_t)(VA_HRS_HH_SET_FN | 1u))((uint32_t)v);
    s_touched = 1u;
}

/* Shutdown/unload: RAM only, no notifier (the stock S5 value is 0) */
static void hh_restore_raw(void) {
    if (!s_touched || !s_fw_ok) return;
    wr8(VA_HRS_HH_STORE_U8, 0u);
    wr8(VA_HRS_HH_MIRROR_U8, 0u);
    s_touched = 0u;
}

static int ram_ptr_ok(uint32_t p) { return p >= 0x08000000u && p < 0x0C000000u && (p & 3u) == 0u; }

static uint32_t shot_mode(void) {
    uint32_t pp = rd32(VA_REC_CTX_PP);
    if (!ram_ptr_ok(pp)) return 0u;
    uint32_t rec = rd32(pp + 4u);
    if (!ram_ptr_ok(rec)) return 0u;
    return rd32(rec + REC_SHOT_MODE_OFF);
}

/* ========================= UI ========================= */

static int32_t get_handheld(void *ctx) { (void)ctx; return s_handheld; }
static void set_handheld(void *ctx, int32_t v) {
    (void)ctx;
    s_handheld = v ? 1 : 0;
    if (!s_fw_ok) return;
    /* Persisted OFF at boot must not touch a camera that was never switched on */
    if (!s_handheld && !s_touched && rd8(VA_HRS_HH_STORE_U8) == 0u && rd8(VA_HRS_HH_MIRROR_U8) == 0u)
        return;
    hh_set(s_handheld ? 1u : 0u);
}

/* "高像素:开 手持:1/1 防抖:保持 模式:手持"  store/mirror, IBIS gate 0x066866D0, rec shot mode */
static void fmt_status(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    uint32_t p = 0u;
    if (!buf || cap < 8u) return;
    buf[0] = '\0';
    if (!s_fw_ok) {
        s5_str_append(buf, &p, cap, "固件不匹配,未启用");
        return;
    }
    uint8_t hrs = rd8(VA_HRS_ON_U8) == 1u;
    uint8_t mir = rd8(VA_HRS_HH_MIRROR_U8);
    s5_str_append(buf, &p, cap, hrs ? "高像素:开 " : "高像素:关 ");
    s5_str_append(buf, &p, cap, "手持:");
    s5_str_append_u32(buf, &p, cap, rd8(VA_HRS_HH_STORE_U8));
    s5_str_append(buf, &p, cap, "/");
    s5_str_append_u32(buf, &p, cap, mir);
    if (hrs) {
        s5_str_append(buf, &p, cap, mir ? " 防抖:保持" : " 防抖:强制关");
        uint32_t m = shot_mode();
        s5_str_append(buf, &p, cap, m == 0x502u ? " 模式:手持" : (m == 0x501u ? " 模式:三脚架" : " 模式:-"));
    }
}

static void hh_on_deinit(void) {
    hh_restore_raw();
}

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api) {
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR)
        return -1;
    s_api = api;
    s_touched = 0u;
    s_handheld = 0;
    s_fw_ok = hh_fw_verify() ? 1u : 0u;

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
            .help = "启用原厂隐藏的手持高像素（同 S5II）：高像素模式下保持机身防抖\n"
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
    api->log_str(s_fw_ok ? "[hhrs] v2 stock setter 0x06466660 verified\n" : "[hhrs] setter fingerprint mismatch: read-only\n");
    return 0;
}
