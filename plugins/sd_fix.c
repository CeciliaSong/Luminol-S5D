/* sd_fix.s5p - SD card driver fixes (DC-S5D, MC801 V2.90), lean ABI v2 port
 *
 * Ported from LumiMod/Luminol PR #103 "sd_fix" by mide233 (ABI v3 original);
 * addresses, fingerprints and fix logic are theirs, the plugin shell, tick-based
 * deferral and the trimmed UI are ours. The opt-in Wi-Fi "keep UHS-II" policy is
 * left out (the lean build has no Wi-Fi stack).
 *
 * Three stock SDD driver bugs, all fixed at runtime with BL hooks (no NAND writes,
 * hot-unloadable, every hook site fingerprint-checked first):
 *
 *   1. Playback false UHS-II remount (~600 ms LV -> playback hitch):
 *      entering playback calls 0x06427E60(slot, mode=2) through 0x064335AA to
 *      restore UHS-II; stock 0x06427EC4 tests SCR.SD_SPEC4 (card type bit 14)
 *      instead of the real UHS-II status, so modern UHS-I V30/A1/A2 cards get
 *      power-cycled and retried every time. The hook skips mode 2 on slot 2
 *      (UHS-I only hardware) and on slot 1 when the ACMD41 OCR is valid and
 *      OCR[29] (UHS-II card status) is 0 with UHS-II inactive. Real UHS-II
 *      cards keep the stock path.
 *   2. UHS-I 200 mA current limit: card init asks CMD6 group 4 for 0x40
 *      (UHS-II 2.88 W); UHS-I cards answer NOT_SUPPORT (0x16) and the stock code
 *      never falls back, leaving them at 200 mA. The hook at 0x064BBE6A keeps
 *      0x40 first, then tries 0x30 (800 mA), 0x20 (600 mA), 0x10 (400 mA) and
 *      hands the negotiated level back in r5 so [ctx+0xE8] records it. Cards
 *      already mounted at boot are upgraded once through SDD_Ioctl(h, 0x33, lvl)
 *      (SDD takes its own per-slot lock) about 3 s after load.
 *   3. Slot 1 mode cache: slot 1 init caches 0x41 (UHS-II) in 0x08AB07A0 even
 *      after falling back to UHS-I, costing ~85 ms of UHS-II probing on each
 *      re-init. Set to 0x21 while a UHS-I card is mounted; the original value is
 *      put back when the fix is turned off or the plugin unloads.
 */
#include <stddef.h>
#include <stdint.h>
#include "s5_plugin_abi.h"

#define FOURCC_SDFX             0x58464453u /* "SDFX" */
#define COUNT_OF(a)             (sizeof(a) / sizeof((a)[0]))

#define VA_SDD_IOCTL            0x063BFE16u /* SDD_Ioctl(handle, id, arg1, arg2) */
#define VA_SDDS_SET_CARD_FUNC   0x064BB53Au /* Sdds_SetCardFunction(handle, val) */
#define VA_FS_SET_BUS_MODE      0x06427E60u /* fs_set_bus_mode(slot_idx, mode) */

#define VA_HOOK_GRP4_PREV       0x064BBE66u /* mov r1,r5 (0x4629); mov r0,r8 (0x4640) */
#define VA_HOOK_GRP4_BL         0x064BBE6Au /* BL 0x064BB53A */
#define VA_HOOK_S1_PREV         0x063CA3AAu /* movs r1,#6 (0x2106); adds r0,#0x30 (0x3030) */
#define VA_HOOK_S1_BL           0x063CA3AEu /* BL 0x063BFE16 */
#define VA_HOOK_PB_PREV         0x064335A6u /* ldrh r0,[r0,r1] (0x5A40); mov r1,r4 (0x4621) */
#define VA_HOOK_PB_BL           0x064335AAu /* BL 0x06427E60 */

#define VA_SLOT1_HANDLE         0x08AB07A4u /* { SddCardCtx *ctx; u8 unit=1; } */
#define VA_SLOT2_HANDLE         0x08AB076Cu /* { SddCardCtx *ctx; u8 unit=2; } */
#define VA_SLOT1_MODE_CACHE     0x08AB07A0u /* 0x41 = UHS-II, 0x21 = UHS-I */

#define CTX_OFF_SECTORS         0x008u      /* u32 512 B sectors, 0 if unmounted */
#define CTX_OFF_OCR_HI          0x031u      /* u8 OCR[31:24]: 0x80 ready, 0x20 OCR[29] */
#define CTX_OFF_MODE_E8         0x0E8u      /* u32 [3:0] speed, [7:4] current limit */
#define CTX_OFF_UHS2_ACTIVE     0x34Cu      /* u8 1 = UHS-II */

#define SDD_IOCTL_CARD_INIT     0x06u
#define SDD_IOCTL_SET_CURR_LIM  0x33u
#define SDD_ERR_NOT_SUPPORT     0x16u

#define BOOT_UPGRADE_DELAY_MS   3000u

typedef uint32_t (*sdd_ioctl_fn)(void *handle, uint32_t id, uint32_t arg1, uint32_t arg2);
typedef uint32_t (*sdds_set_func_fn)(void *handle, uint32_t val);
typedef uint32_t (*fs_set_bus_mode_fn)(uint32_t slot_idx, uint32_t mode);

static const S5CoreApi *s_api;
static S5HookId  s_hk[3];
static uint32_t  s_nhk;
static void     *s_next_grp4;
static void     *s_next_s1;
static void     *s_next_pb;
static int       s_tick = -1;

static int32_t   s_fix_pb    = 1;
static int32_t   s_fix_curr  = 1;
static int32_t   s_fix_cache = 1;

static volatile uint8_t  s_deinited;
static volatile uint8_t  s_cache_due;     /* set by the slot 1 init hook, done on the next tick */
static volatile uint32_t s_busy;
static uint8_t   s_boot_done;
static uint8_t   s_cache_patched;
static uint32_t  s_orig_cache;
static uint32_t  s_t0;
static uint32_t  s_pb_hits;
static uint32_t  s_curr_hits;

static inline uint8_t  rd8(uint32_t va)  { return *(const volatile uint8_t *)(uintptr_t)va; }
static inline uint16_t rd16(uint32_t va) { return *(const volatile uint16_t *)(uintptr_t)va; }
static inline uint32_t rd32(uint32_t va) { return *(const volatile uint32_t *)(uintptr_t)va; }

static uint32_t slot_ctx(uint32_t slot, void **out_hdl) {
    uint32_t h = slot ? VA_SLOT2_HANDLE : VA_SLOT1_HANDLE;
    if (out_hdl) *out_hdl = (void *)(uintptr_t)h;
    uint32_t ctx = rd32(h);
    if (rd8(h + 4u) != (slot ? 2u : 1u)) return 0u;
    if (ctx < 0x06000000u || ctx >= 0x10000000u || (ctx & 3u)) return 0u;
    return ctx;
}

static int fw_verify(void) {
    static const uint32_t SITES[3][3] = {
        { VA_HOOK_GRP4_PREV, 0x4629u, 0x4640u },
        { VA_HOOK_S1_PREV,   0x2106u, 0x3030u },
        { VA_HOOK_PB_PREV,   0x5A40u, 0x4621u },
    };
    for (uint32_t i = 0u; i < 3u; ++i)
        if (rd16(SITES[i][0]) != SITES[i][1] || rd16(SITES[i][0] + 2u) != SITES[i][2]) return 0;
    return 1;
}

/* ---- fix 3: slot 1 mode cache ---- */
static void cache_put(uint32_t v) {
    *(volatile uint32_t *)(uintptr_t)VA_SLOT1_MODE_CACHE = v;
    if (s_api->dcache_clean) s_api->dcache_clean(VA_SLOT1_MODE_CACHE, 4u);
}

static void cache_sync(void) {
    if (!s_fix_cache || s_deinited) {
        if (s_cache_patched) { cache_put(s_orig_cache); s_cache_patched = 0u; }
        return;
    }
    uint32_t ctx = slot_ctx(0u, 0);
    if (!ctx) return;
    if (rd32(ctx + CTX_OFF_SECTORS) && !rd8(ctx + CTX_OFF_UHS2_ACTIVE) && rd32(VA_SLOT1_MODE_CACHE) == 0x41u) {
        if (!s_cache_patched) s_orig_cache = 0x41u;
        cache_put(0x21u);
        s_cache_patched = 1u;
    }
}

/* ---- fix 2: current limit ---- */
static uint32_t upgrade_slots(void) {
    if (s_deinited || !s_fix_curr) return 0u;
    if (__sync_lock_test_and_set(&s_busy, 1u)) return 0u;
    sdd_ioctl_fn ioctl = (sdd_ioctl_fn)(uintptr_t)(VA_SDD_IOCTL | 1u);
    uint32_t n = 0u;
    for (uint32_t slot = 0u; slot < 2u && !s_deinited; ++slot) {
        void *hdl = 0;
        uint32_t ctx = slot_ctx(slot, &hdl);
        if (!ctx) continue;
        uint32_t e8 = rd32(ctx + CTX_OFF_MODE_E8);
        /* only mounted UHS-I cards (speed >= SDR12) still at 200 mA */
        if (!rd32(ctx + CTX_OFF_SECTORS) || rd8(ctx + CTX_OFF_UHS2_ACTIVE) || (e8 & 0xFu) < 2u || ((e8 >> 4) & 0xFu))
            continue;
        for (uint32_t lvl = 3u; lvl >= 1u; --lvl) {
            uint32_t rc = ioctl(hdl, SDD_IOCTL_SET_CURR_LIM, lvl, 0u);
            if (rc == 0u) { n++; break; }
            if (rc != SDD_ERR_NOT_SUPPORT) break;
        }
    }
    __sync_lock_release(&s_busy);
    return n;
}

static __attribute__((used, noinline)) uint64_t sdfix_grp4_c(void *handle, uint32_t req) {
    sdds_set_func_fn orig = (sdds_set_func_fn)(uintptr_t)(s_next_grp4 ? (uint32_t)(uintptr_t)s_next_grp4
                                                                       : (VA_SDDS_SET_CARD_FUNC | 1u));
    uint32_t rc = orig(handle, req);
    if (s_deinited || !s_fix_curr || req != 0x40u || rc != SDD_ERR_NOT_SUPPORT)
        return ((uint64_t)req << 32) | rc;
    static const uint32_t FALLBACK[3] = { 0x30u, 0x20u, 0x10u };
    for (uint32_t i = 0u; i < 3u; ++i) {
        uint32_t frc = orig(handle, FALLBACK[i]);
        if (frc == 0u) { s_curr_hits++; return (uint64_t)FALLBACK[i] << 32; }
        if (frc != SDD_ERR_NOT_SUPPORT) return ((uint64_t)req << 32) | frc;
    }
    /* nothing supported: r5 = 0x10 so the caller records 200 mA */
    return ((uint64_t)0x10u << 32) | SDD_ERR_NOT_SUPPORT;
}

/* r0 = rc, r1 -> caller's r5 (the level it stores in [ctx+0xE8]) */
static void __attribute__((naked)) hook_grp4(void) {
    __asm__ volatile(
        "push {r4, lr}\n\t"
        "bl   sdfix_grp4_c\n\t"
        "mov  r5, r1\n\t"
        "pop  {r4, pc}\n\t");
}

static uint32_t hook_s1_ioctl(void *handle, uint32_t id, uint32_t a1, uint32_t a2) {
    sdd_ioctl_fn orig = (sdd_ioctl_fn)(uintptr_t)(s_next_s1 ? (uint32_t)(uintptr_t)s_next_s1 : (VA_SDD_IOCTL | 1u));
    uint32_t rc = orig(handle, id, a1, a2);
    /* the caller writes 0x41 after this returns, so fix the cache on the next tick */
    if (!s_deinited && s_fix_cache && id == SDD_IOCTL_CARD_INIT && a1 == 0x41u &&
        (rc == 0u || rc == 0x0Cu || rc == 0x0Du))
        s_cache_due = 1u;
    return rc;
}

/* ---- fix 1: playback remount ---- */
static uint32_t hook_pb(uint32_t slot_idx, uint32_t mode) {
    if (!s_deinited && s_fix_pb && mode == 2u) {
        uint32_t slot = slot_idx & 0xFFu;
        if (slot == 1u) { s_pb_hits++; return 0u; }
        if (slot == 0u) {
            uint32_t ctx = slot_ctx(0u, 0);
            if (ctx && rd32(ctx + CTX_OFF_SECTORS) &&
                (rd8(ctx + CTX_OFF_OCR_HI) & 0xA0u) == 0x80u && !rd8(ctx + CTX_OFF_UHS2_ACTIVE)) {
                s_pb_hits++;
                return 0u;
            }
        }
    }
    fs_set_bus_mode_fn orig = (fs_set_bus_mode_fn)(uintptr_t)(s_next_pb ? (uint32_t)(uintptr_t)s_next_pb
                                                                         : (VA_FS_SET_BUS_MODE | 1u));
    return orig(slot_idx, mode);
}

static void sd_tick(void *ctx, uint32_t now) {
    (void)ctx;
    if (s_deinited) return;
    if (!s_boot_done) {
        if (!s_t0) s_t0 = now ? now : 1u;
        if ((uint32_t)(now - s_t0) < BOOT_UPGRADE_DELAY_MS) return;
        s_boot_done = 1u;
        (void)upgrade_slots();
        cache_sync();
        return;
    }
    if (s_cache_due) { s_cache_due = 0u; cache_sync(); }
}

/* ---- UI ---- */
static int32_t get_pb(void *c)    { (void)c; return s_fix_pb; }
static int32_t get_curr(void *c)  { (void)c; return s_fix_curr; }
static int32_t get_cache(void *c) { (void)c; return s_fix_cache; }
static void set_pb(void *c, int32_t v) { (void)c; s_fix_pb = v ? 1 : 0; }
static void set_curr(void *c, int32_t v) {
    (void)c;
    s_fix_curr = v ? 1 : 0;
    if (s_fix_curr && s_boot_done) (void)upgrade_slots();
}
static void set_cache(void *c, int32_t v) {
    (void)c;
    s_fix_cache = v ? 1 : 0;
    if (s_boot_done) cache_sync();
}

static void app(char *d, uint32_t *p, uint32_t cap, const char *s) {
    s = s5_tr(s);
    while (*s && *p + 1u < cap) d[(*p)++] = *s++;
    d[*p] = '\0';
}
static void app_u(char *d, uint32_t *p, uint32_t cap, uint32_t v) {
    char t[11]; uint32_t n = 0u;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v && n < sizeof(t));
    while (n && *p + 1u < cap) d[(*p)++] = t[--n];
    d[*p] = '\0';
}

static void fmt_slot(uint32_t slot, char *b, uint32_t cap) {
    uint32_t p = 0u;
    b[0] = '\0';
    uint32_t ctx = slot_ctx(slot, 0);
    if (!ctx || !rd32(ctx + CTX_OFF_SECTORS)) { app(b, &p, cap, S5_L("No card", "无存储卡")); return; }
    uint32_t e8 = rd32(ctx + CTX_OFF_MODE_E8), spd = e8 & 0xFu, cur = (e8 >> 4) & 0xFu;
    static const char *const SPD[] = { "DS", "HS", "SDR12", "SDR25", "SDR50" };
    static const char *const CUR[] = { "200mA", "400mA", "600mA", "800mA" };
    app(b, &p, cap, rd8(ctx + CTX_OFF_UHS2_ACTIVE) ? "UHS-II" : (spd < COUNT_OF(SPD) ? SPD[spd] : "UHS-I"));
    app(b, &p, cap, " ");
    app(b, &p, cap, cur < COUNT_OF(CUR) ? CUR[cur] : "2.88W");
}
static void fmt_s1(void *c, char *b, uint32_t cap) { (void)c; fmt_slot(0u, b, cap); }
static void fmt_s2(void *c, char *b, uint32_t cap) { (void)c; fmt_slot(1u, b, cap); }
static void fmt_hits(void *c, char *b, uint32_t cap) {
    (void)c;
    uint32_t p = 0u;
    b[0] = '\0';
    app(b, &p, cap, S5_L("Skipped: ", "已跳过 "));
    app_u(b, &p, cap, s_pb_hits);
    app(b, &p, cap, S5_L("", " 次"));
}

static void sd_on_deinit(void) {
    s_deinited = 1u;
    __asm__ volatile("dmb ish" ::: "memory");
    if (s_tick >= 0 && s_api->tick_remove) { (void)s_api->tick_remove(s_tick); s_tick = -1; }
    for (uint32_t i = s_nhk; i-- > 0u; ) (void)s_api->hook_remove(s_hk[i]);
    s_nhk = 0u;
    if (s_cache_patched) { cache_put(s_orig_cache); s_cache_patched = 0u; }
    /* slots upgraded above 200 mA stay so until the next card init; that is harmless */
}

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api) {
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR || !api->ui_add_l1_tab || !api->ui_register_item ||
        api->struct_size < (uint32_t)(offsetof(S5CoreApi, tick_remove) + sizeof(api->tick_remove)) ||
        !api->register_deinit || !api->hook_bl || !api->hook_remove || !api->tick_add || !api->tick_remove)
        return -1;
    s_api = api;
    s_nhk = 0u; s_tick = -1;
    s_next_grp4 = s_next_s1 = s_next_pb = 0;
    s_deinited = 0u; s_cache_due = 0u; s_busy = 0u;
    s_boot_done = 0u; s_cache_patched = 0u; s_orig_cache = 0u; s_t0 = 0u;
    s_pb_hits = 0u; s_curr_hits = 0u;
    if (!fw_verify()) {
        if (api->log_str) api->log_str("[sd_fix] fingerprint mismatch: inactive\n");
        return -3;
    }

    S5UiHandle l1 = api->ui_add_l1_tab(S5_L("SD Card Speed", "SD 卡加速"), FOURCC_SDFX);
    if (l1 < 0) return -10;
    static const S5UiItemSpec items[] = {
        { .plugin_fourcc = FOURCC_SDFX, .item_id = 1u, .kind = S5_UI_TOGGLE,
          .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON, .label = S5_L("Faster Playback", "回放加速"),
          .get_val = get_pb, .set_val = set_pb,
          .help = S5_L("With a UHS-I card, skips the re-initialization that delays Playback by about 0.6 sec.",
                       "使用 UHS-I 卡时，跳过进入回放时约 0.6 秒的重新识别。UHS-II 卡不受影响。") },
        { .plugin_fourcc = FOURCC_SDFX, .item_id = 2u, .kind = S5_UI_TOGGLE,
          .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON, .label = S5_L("UHS-I Current Limit", "UHS-I 供电上限"),
          .get_val = get_curr, .set_val = set_curr,
          .help = S5_L("Negotiates 800, 600 or 400 mA with UHS-I cards. Stock always uses 200 mA.",
                       "与 UHS-I 卡依次协商 800/600/400 mA 供电，原厂固定为 200 mA。") },
        { .plugin_fourcc = FOURCC_SDFX, .item_id = 3u, .kind = S5_UI_TOGGLE,
          .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON, .label = S5_L("Slot 1 Mode Memory", "卡槽1 模式记忆"),
          .get_val = get_cache, .set_val = set_cache,
          .help = S5_L("Remembers the UHS-I card in slot 1, saving about 85 ms each time it is detected again.",
                       "记住卡槽1 为 UHS-I 卡，再次识别时节省约 85 毫秒。") },
        { .plugin_fourcc = FOURCC_SDFX, .item_id = 4u, .kind = S5_UI_INFO, .flags = S5_UI_FLAG_LIVE,
          .refresh_ms = 1000u, .label = S5_L("Card Slot 1", "卡槽1"), .format_val = fmt_s1 },
        { .plugin_fourcc = FOURCC_SDFX, .item_id = 5u, .kind = S5_UI_INFO, .flags = S5_UI_FLAG_LIVE,
          .refresh_ms = 1000u, .label = S5_L("Card Slot 2", "卡槽2"), .format_val = fmt_s2 },
        { .plugin_fourcc = FOURCC_SDFX, .item_id = 6u, .kind = S5_UI_INFO, .flags = S5_UI_FLAG_LIVE,
          .refresh_ms = 1000u, .label = S5_L("Playback Skips", "回放加速次数"), .format_val = fmt_hits },
    };
    for (uint32_t i = 0u; i < COUNT_OF(items); ++i)
        if (api->ui_register_item(l1, &items[i]) < 0) return -11 - (int)i;

    if (api->register_deinit(sd_on_deinit) != 0) return -20;
    if (api->hook_bl(VA_HOOK_PB_BL, (void *)hook_pb, &s_hk[s_nhk], &s_next_pb) != S5_HOOK_OK) goto fail;
    s_nhk++;
    if (api->hook_bl(VA_HOOK_GRP4_BL, (void *)hook_grp4, &s_hk[s_nhk], &s_next_grp4) != S5_HOOK_OK) goto fail;
    s_nhk++;
    if (api->hook_bl(VA_HOOK_S1_BL, (void *)hook_s1_ioctl, &s_hk[s_nhk], &s_next_s1) != S5_HOOK_OK) goto fail;
    s_nhk++;
    s_tick = api->tick_add(sd_tick, 0);
    if (s_tick < 0) goto fail;

    if (api->log_str) api->log_str("[sd_fix] playback remount / UHS-I current / slot1 cache fix ready\n");
    return 0;
fail:
    for (uint32_t i = s_nhk; i-- > 0u; ) (void)api->hook_remove(s_hk[i]);
    s_nhk = 0u;
    return -12;
}
