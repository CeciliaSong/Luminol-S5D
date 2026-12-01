/* Lumix DC-S5D / DC-S5 (V2.90) Pure-RAM Language Unlock Plugin (cn_lang.s5p)
 *
 * Unlocks native Panasonic Simplified Chinese, Traditional Chinese, and Japanese
 * menus on EU/US DC-S5D/DC-S5 bodies with ZERO EEPROM writes and ZERO NAND writes!
 *
 * Verified directly against S5D__V29.bin / S5___V29.bin (bit-for-bit identical):
 *   - 20_osdover.bin already ships all 29 languages (13,622 UTF-16LE strings/lang)
 *     plus all 21,107 Simplified Chinese FDL vector glyphs (U+4E00..U+9FA5).
 *   - 05_postboot1.bin @ 0x0736368A (osd_set_lang(uint8_t lang_id)) loads BOTH the
 *     13,622 strings (0x07363494) and the matching FDL CJK font bank (0x072F52D6 ->
 *     0x072820F8) with zero EEPROM region check!
 *   - 05_postboot1.bin @ 0x0727B8F4 (BL 0x0736368A) is the sole live GUI language
 *     update callsite; 0x073635D8 (BL 0x0682102A) is the boot-time OSD language read.
 *
 * Safety:
 *   - Default mode is Stock (EU) = 100% passthrough.
 *   - Removing the SD card reverts the camera 100% to stock EU English.
 *   - Self-healing postboot1 BL hooks tolerate async postboot1 NAND DMA load.
 */
#include <stddef.h>
#include "s5_plugin_abi.h"
#include "s5_ui_abi.h"

#define FOURCC_CNLG               0x474C4E43u /* "CNLG" */

/* Verified 05_postboot1.bin / RAM addresses (DC-S5 / DC-S5D V2.90) */
#define VA_OSD_LANG_ID            0x0B1C3D68u /* uint8_t: active OSD language ID (0=JP, 1=EN, 6=SC, 7=TC) */
#define VA_OSD_READY_FLAG         0x0B1C3D6Cu /* uint32_t: non-zero once 20_osdover.bin is mounted */
#define VA_PB1_OSD_SET_LANG       0x0736368Au /* void osd_set_lang(uint8_t lang_id) */
#define VA_PB1_SET_LANG_CALL      0x0727B8F4u /* BL 0x0736368A (stock 0xFEC9F0E7) */
#define VA_PB1_INIT_GETLANG_CALL  0x073635D8u /* BL 0x0682102A (stock 0xDD27F4BD) */

#define STOCK_OSD_SET_LANG_PROL   0x4604B510u /* push {r4, lr}; mov r4, r0 */
#define STOCK_BL_SET_LANG         0xFEC9F0E7u /* bl 0x0736368A */
#define STOCK_BL_INIT_GETLANG     0xDD27F4BDu /* bl 0x0682102A */

typedef void     (*osd_set_lang_fn)(uint32_t lang_id);
typedef uint32_t (*get_saved_lang_fn)(void);

/* Mode enum persisted in SD KV (0=Stock passthrough, 1=SC(6), 2=TC(7), 3=JP(0), 4=EN(1)) */
enum {
    MODE_STOCK = 0,
    MODE_SC    = 1,
    MODE_TC    = 2,
    MODE_JP    = 3,
    MODE_EN    = 4,
    MODE_COUNT = 5,
};

static const char *const LANG_MODE_LABELS[MODE_COUNT] = {
    "Stock (EU)",
    "Simplified CN",
    "Traditional CN",
    "Japanese",
    "English",
};

static const uint8_t MODE_TO_LANG_ID[MODE_COUNT] = {
    0xFFu, /* Stock passthrough */
    6u,    /* Simplified Chinese (20_osdover case 6, FDL bank 2) */
    7u,    /* Traditional Chinese (20_osdover case 7, FDL bank 3) */
    0u,    /* Japanese (20_osdover case 0, FDL bank 1) */
    1u,    /* English (20_osdover case 1, FDL bank 0) */
};

static const S5CoreApi    *s_api            = 0;
static int32_t             s_lang_mode      = MODE_STOCK;
static S5HookId            s_hk_set_lang    = S5_HOOK_INVALID_ID;
static S5HookId            s_hk_init_lang   = S5_HOOK_INVALID_ID;
static osd_set_lang_fn     s_next_set_lang  = 0;
static get_saved_lang_fn   s_next_init_lang = 0;

static void str_copy(char *dst, const char *src, uint32_t max_len) {
    if (!dst || max_len == 0u) return;
    uint32_t i = 0u;
    if (src) {
        while (i + 1u < max_len && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static uint32_t target_lang_id(uint32_t stock_lang) {
    if (s_lang_mode > MODE_STOCK && s_lang_mode < MODE_COUNT)
        return (uint32_t)MODE_TO_LANG_ID[s_lang_mode];
    return stock_lang;
}

static void hook_pb1_set_lang(uint32_t lang_id) {
    uint32_t eff = target_lang_id(lang_id);
    if (s_next_set_lang)
        s_next_set_lang(eff);
}

static uint32_t hook_pb1_init_getlang(void) {
    uint32_t stock = s_next_init_lang ? s_next_init_lang() : 1u;
    return target_lang_id(stock);
}

static void cn_lang_try_attach(void) {
    if (!s_api) return;
    if (*(const volatile uint32_t *)(uintptr_t)VA_PB1_SET_LANG_CALL == STOCK_BL_SET_LANG) {
        if (s_hk_set_lang != S5_HOOK_INVALID_ID) {
            (void)s_api->hook_remove(s_hk_set_lang);
            s_hk_set_lang = S5_HOOK_INVALID_ID;
        }
        (void)s_api->hook_bl(VA_PB1_SET_LANG_CALL, (void *)hook_pb1_set_lang,
                             &s_hk_set_lang, (void **)&s_next_set_lang);
    }
    if (*(const volatile uint32_t *)(uintptr_t)VA_PB1_INIT_GETLANG_CALL == STOCK_BL_INIT_GETLANG) {
        if (s_hk_init_lang != S5_HOOK_INVALID_ID) {
            (void)s_api->hook_remove(s_hk_init_lang);
            s_hk_init_lang = S5_HOOK_INVALID_ID;
        }
        (void)s_api->hook_bl(VA_PB1_INIT_GETLANG_CALL, (void *)hook_pb1_init_getlang,
                             &s_hk_init_lang, (void **)&s_next_init_lang);
    }
}

static int apply_live_lang_if_ready(void) {
    cn_lang_try_attach();
    if (s_lang_mode <= MODE_STOCK || s_lang_mode >= MODE_COUNT)
        return 0;
    if (*(const volatile uint32_t *)(uintptr_t)VA_OSD_READY_FLAG == 0u)
        return -1;
    if (*(const volatile uint32_t *)(uintptr_t)VA_PB1_OSD_SET_LANG != STOCK_OSD_SET_LANG_PROL)
        return -2;

    uint32_t want = (uint32_t)MODE_TO_LANG_ID[s_lang_mode];
    if (*(const volatile uint8_t *)(uintptr_t)VA_OSD_LANG_ID == (uint8_t)want)
        return 1;

    osd_set_lang_fn fn = (osd_set_lang_fn)(uintptr_t)(VA_PB1_OSD_SET_LANG | 1u);
    fn(want);
    return 1;
}

static int32_t get_lang_mode(void *ctx) {
    (void)ctx;
    return s_lang_mode;
}

static void set_lang_mode(void *ctx, int32_t v) {
    (void)ctx;
    if (v < MODE_STOCK) v = MODE_STOCK;
    if (v >= MODE_COUNT) v = MODE_COUNT - 1;
    s_lang_mode = v;
    (void)apply_live_lang_if_ready();
}

static void format_active_osd_lang(void *ctx, char *buf, uint32_t max_len) {
    (void)ctx;
    cn_lang_try_attach();
    uint8_t cur = *(const volatile uint8_t *)(uintptr_t)VA_OSD_LANG_ID;
    if (cur == 6u) {
        str_copy(buf, "CN (ID 6)", max_len);
    } else if (cur == 7u) {
        str_copy(buf, "TC (ID 7)", max_len);
    } else if (cur == 0u) {
        str_copy(buf, "JP (ID 0)", max_len);
    } else if (cur == 1u) {
        str_copy(buf, "EN (ID 1)", max_len);
    } else {
        char tmp[16];
        tmp[0] = 'I'; tmp[1] = 'D'; tmp[2] = ' ';
        uint32_t p = 3u;
        if (cur >= 10u) tmp[p++] = (char)('0' + (cur / 10u));
        tmp[p++] = (char)('0' + (cur % 10u));
        tmp[p] = '\0';
        str_copy(buf, tmp, max_len);
    }
}

static void on_apply_now(void *ctx) {
    (void)ctx;
    if (!s_api) return;
    if (s_lang_mode == MODE_STOCK) {
        s_api->ui_toast("Stock EU mode active", 1400u);
        return;
    }
    int rc = apply_live_lang_if_ready();
    if (rc > 0)
        s_api->ui_toast("OSD language switched", 1400u);
    else
        s_api->ui_toast("OSD pending boot init", 1400u);
}

static void cn_lang_on_deinit(void) {
    if (!s_api) return;
    if (s_hk_set_lang != S5_HOOK_INVALID_ID) {
        (void)s_api->hook_remove(s_hk_set_lang);
        s_hk_set_lang = S5_HOOK_INVALID_ID;
    }
    if (s_hk_init_lang != S5_HOOK_INVALID_ID) {
        (void)s_api->hook_remove(s_hk_init_lang);
        s_hk_init_lang = S5_HOOK_INVALID_ID;
    }
}

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api) {
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR)
        return -1;
    s_api = api;

    cn_lang_try_attach();

    if (api->struct_size >= (uint32_t)(offsetof(S5CoreApi, register_deinit) + sizeof(api->register_deinit)) &&
        api->register_deinit) {
        (void)api->register_deinit(cn_lang_on_deinit);
    }

    S5UiHandle l1 = api->ui_add_l1_tab("Language Unlock", FOURCC_CNLG);
    if (l1 < 0)
        return -2;

    static const S5UiItemSpec it_mode = {
        .plugin_fourcc = FOURCC_CNLG, .item_id = 1u, .kind = S5_UI_ENUM,
        .flags         = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
        .label         = "Menu Language",
        .enum_labels   = LANG_MODE_LABELS,
        .enum_count    = MODE_COUNT,
        .get_val       = get_lang_mode,
        .set_val       = set_lang_mode,
        .help          = "Switch menu language in\npure RAM (CN/TC/JP/EN)\nwith zero EEPROM writes.",
    };
    static const S5UiItemSpec it_cur = {
        .plugin_fourcc = FOURCC_CNLG, .item_id = 2u, .kind = S5_UI_INFO,
        .flags         = S5_UI_FLAG_LIVE, .refresh_ms = 500u,
        .label         = "Active OSD Lang",
        .format_val    = format_active_osd_lang,
        .help          = "Shows the live language\nID active in the OSD\ntext engine.",
    };
    static const S5UiItemSpec it_apply = {
        .plugin_fourcc = FOURCC_CNLG, .item_id = 3u, .kind = S5_UI_ACTION,
        .label         = "Apply Language Now",
        .on_action     = on_apply_now,
        .help          = "Apply selected language\nimmediately in RAM.\nReverts when SD removed.",
    };

    if (api->ui_register_item(l1, &it_mode)  < 0) return -10;
    if (api->ui_register_item(l1, &it_cur)   < 0) return -11;
    if (api->ui_register_item(l1, &it_apply) < 0) return -12;

    api->log_str("[cn_lang] initialized (zero-EEPROM pure-RAM EU CN/TC/JP language unlock)\n");
    return 0;
}
