/* High Resolution Mode enhancements: hhrs.s5p (strict FAT32 8.3)
 *
 * Two switches on the "高分辨率" page, modelled on the S5II (FW 2.2) High Resolution Mode:
 *
 * 1. 手持高分辨率 (S5II [Handheld High-Res]): keep the body IBIS working during the stock
 *    eight-frame capture and fix Motion Blur Processing to MODE2, like the S5II.
 *    It does NOT use the hidden stock handheld path (setting 0x062AFD48 / mirror 0x08CC57C8):
 *    that path selects shot mode 0x502, and 0x06818DBA plans 16 frames for it (0x501 = 8).
 *    A 16-frame capture hung a real DC-S5 until the battery was pulled (LumiMod/Luminol#43), so
 *    v3 stays on the stock 0x501 eight-frame plan and only:
 *      - lets the IBIS gate 0x066866D0 (called at 0x066866F8) pass for that plan,
 *      - reports MODE2 to the stock menu (getter call 0x065DBF18, setter call 0x068AB4FE ignored),
 *      - sets MODE2 in each frame command (0x067C37EA) and in the fusion request (0x0679E712).
 *    The camera's saved Motion Blur Processing value (0x062AFD47) is never written.
 *
 * 1b. 16 帧手持（实验）: RAM-only, off at every boot. While High Resolution Mode is active it sets
 *    only the RAM mirror 0x08CC57C8 = 1 right before the stock plan selector 0x0681901A runs (call
 *    sites 0x06819230 / 0x0681949A), so the stock S5II-shared handheld path (shot mode 0x502,
 *    16 frames, hheld_* fusion, IBIS kept on) is taken. The persistent store 0x062AFD48 is never
 *    written, so the camera's saved settings never select 0x502 (a boot without the card stays
 *    stock). Leaving HRS, switching it off, unload and power-off put the mirror back to the store.
 *    LumiMod/Luminol#43 hung a DC-S5 with 16 frames (SD write LED already off -> not the card):
 *    this switch exists to find out where, with DevLink attached.
 *
 * 2. 扩展曝光范围: High Resolution shutter 60 s .. 1/8000 s (stock 8 s) and manual ISO up to the
 *    highest native step (stock ISO 3200). The native tables still apply Extended ISO and the
 *    photo style; Auto ISO stops at 51200. Literal/immediate patches, verified word by word.
 *
 * Approach and anchors cross-checked against LumiMod/Luminol#46 (handheld + exposure, tested on a
 * DC-S5 V2.90) and re-verified here against the V2.90 03_program image.
 * Everything is restored on unload / power-off. Fingerprint mismatch -> nothing is touched.
 */
#include <stddef.h>
#include <stdint.h>
#include "s5_plugin_abi.h"
#include "generated/s5_redlines.h"
#include "common/s5_common.h"

#define FOURCC_HHRS           0x53524848u /* "HHRS" */

/* Stock state */
#define VA_HRS_ACTIVE_U8      0x08CC57C2u /* 1 = High Resolution Mode active */
#define VA_HH_MIRROR_U8       0x08CC57C8u /* hidden handheld setting mirror (0x502 path) */
#define VA_HH_STORE_U8        0x062AFD48u /* hidden handheld setting store */
#define VA_IBIS_REQ_U8        0x08CC1831u /* IBIS request: 1 / 2 / 0xFF = enabled modes */
#define VA_CAPTURE_PLAN       0x08CD0940u /* {mode, route, ., ., ., frames} published by 0x0681922A */
#define VA_CAPTURE_SESSION_U8 0x08AA7A74u
#define VA_CAPTURE_WAITER     0x08AA7A8Cu
#define VA_MOVIE_REC_U8       0x0B3939D8u

#define PLAN_SINGLE           0x100u
#define PLAN_EIGHT_FRAME      0x501u      /* MODE1 and MODE2 share it */
#define PLAN_HANDHELD16       0x502u      /* stock handheld path, 16 frames */
#define PLAN_STOCK_ROUTE      0x20000u
#define FUSION_WORKER         0x0679DFEBu

/* Hook sites (BL call sites) */
#define CS_IBIS_GATE          0x066866F8u /* bl 0x066866D0 */
#define CS_MOTION_GET         0x065DBF18u /* bl 0x064666E6 */
#define CS_MOTION_SET         0x068AB4FEu /* bl 0x064666EE */
#define CS_FRAME_CMD          0x067C37EAu /* bl 0x067C4E42 */
#define CS_FUSION_QUEUE       0x0679E712u /* bl 0x06665684 */
#define CS_PLAN_SEL_A         0x06819230u /* bl 0x0681901A (plan builder 0x0681922A) */
#define CS_PLAN_SEL_B         0x0681949Au /* bl 0x0681901A (plan builder 0x06819494) */
#define VA_UI_SHUTTER_MIRROR  0x06782F7Eu /* ldrsh.w r0,[r0,#0xb96]; cmp r0,r4 */

/* Exposure limit sites */
#define VA_SHUTTER_SELECTOR   0x06784148u
#define VA_MODE_SHUTTER_LIMIT 0x067843D0u
#define VA_AE_HRS_CHECK       0x064AE356u
#define VA_AE_STD_CHECK       0x064AE388u
#define VA_AE_SHUTTER_LIMIT   0x064AE3BCu
#define TV_8S                 0xFFFFFD00u
#define TV_60S                0xFFFFFA00u
#define ISO_3200_IDX          20u
#define ISO_51200_IDX         36u
#define ISO_204800_IDX        42u

#define COUNT_OF(a)           (sizeof(a) / sizeof((a)[0]))

typedef struct {
    uint32_t va;
    uint32_t stock;     /* 32-bit view used for verification */
    uint32_t extended;
    uint8_t  size;      /* bytes written: 2 (Thumb imm8) or 4 (literal) */
} HrLimit;

#define HR_ISO(va, insn, next, ceil) \
    { (va), ((uint32_t)(next) << 16) | (insn) | ISO_3200_IDX, ((uint32_t)(next) << 16) | (insn) | (ceil), 2u }

static const HrLimit s_limits[] = {
    { VA_AE_SHUTTER_LIMIT, TV_8S, TV_60S, 4u },
    HR_ISO(0x06453076u, 0x2C00u, 0xD804u, ISO_204800_IDX), /* manual validation */
    HR_ISO(0x06453264u, 0x2C00u, 0xD915u, ISO_204800_IDX), /* manual normalisation */
    HR_ISO(0x06453268u, 0x2400u, 0xE013u, ISO_204800_IDX),
    HR_ISO(0x0645334Eu, 0x2C00u, 0xD900u, ISO_204800_IDX), /* final manual normalisation */
    HR_ISO(0x06453352u, 0x2400u, 0xF261u, ISO_204800_IDX),
    HR_ISO(0x06457AA4u, 0x2C00u, 0xD902u, ISO_51200_IDX),  /* Auto ISO upper limit */
    HR_ISO(0x06457AACu, 0x2400u, 0xF25Du, ISO_51200_IDX),
    HR_ISO(0x0645ED10u, 0x2C00u, 0xD902u, ISO_51200_IDX),  /* Auto ISO limit validation */
    { VA_MODE_SHUTTER_LIMIT, TV_8S, TV_60S, 4u },
};

typedef struct { uint32_t va; uint8_t n; uint16_t hw[10]; } HrPrint;

static const HrPrint s_prints[] = {
    { CS_IBIS_GATE,         4u, { 0xF7FFu, 0xFFEAu, 0xB108u, 0x2000u } },
    { CS_MOTION_GET,        4u, { 0xF68Au, 0xFBE5u, 0xB280u, 0xBD10u } },
    { CS_MOTION_SET,        4u, { 0xF7BBu, 0xF0F6u, 0xE0F2u, 0x982Bu } },
    { CS_FRAME_CMD,         4u, { 0xF001u, 0xFB2Au, 0xE01Bu, 0x9806u } },
    { CS_FUSION_QUEUE,      4u, { 0xF6C6u, 0xFFB7u, 0xE77Eu, 0x98CAu } },
    { CS_PLAN_SEL_A,        4u, { 0xF7FFu, 0xFEF3u, 0x4C4Cu, 0xF5B0u } },
    { CS_PLAN_SEL_B,        4u, { 0xF7FFu, 0xFDBEu, 0x4CAEu, 0xF240u } },
    { VA_UI_SHUTTER_MIRROR, 4u, { 0xF9B0u, 0x0B96u, 0x42A0u, 0xD014u } },
    { VA_SHUTTER_SELECTOR, 10u, { 0xF4CEu, 0xFC59u, 0xB130u, 0x489Fu, 0x7800u,
                                  0xB108u, 0x2000u, 0xE012u, 0x489Du, 0xE010u } },
    { VA_AE_HRS_CHECK,      4u, { 0xF890u, 0x11F0u, 0x2901u, 0xD014u } },
    { VA_AE_STD_CHECK,      6u, { 0xF890u, 0x01EFu, 0xB108u, 0x2700u, 0xE03Au, 0x4F0Au } },
};

typedef struct {
    const uint32_t *descriptor;   /* -> plan mode */
    uint32_t frame;
    void    *geometry;
    uint8_t  motion_processing;   /* 0 = MODE1, 1 = MODE2 */
} HrFusionArgs;
_Static_assert(offsetof(HrFusionArgs, motion_processing) == 0xCu, "stock fusion argument layout");

static const S5CoreApi *s_api = 0;
static uint8_t  s_fw_ok = 0u;
static uint8_t  s_busy_at_load = 0u;  /* fingerprints fine, but a capture was running at load */
static uint8_t  s_hooked = 0u;
static int32_t  s_handheld = 0;       /* menu value, 1 = on */
static int32_t  s_expo = 1;           /* menu value, 1 = extended (default) */
static uint32_t s_applied = 0u;       /* number of s_limits[] currently extended */
static int32_t  s_exp16 = 0;          /* 16-frame experiment, RAM only */
static uint8_t  s_mirror_touched = 0u;
static S5HookId s_hook_ids[8];
static uint32_t s_hook_n = 0u;

/* Diagnostics for the status line */
static uint8_t  s_last_gate = 0xFFu;  /* 0 = IBIS allowed by us, 1 = stock block, 2 = stock pass */
static uint8_t  s_last_fusion = 0xFFu;
static uint8_t  s_last_frames = 0u;   /* MODE2 frame commands seen for the last fusion */
static uint8_t  s_frame_cnt = 0u;

static uint32_t (*s_next_gate)(void);
static uint32_t (*s_next_motion_get)(void);
static void     (*s_next_motion_set)(uint32_t);
static void     (*s_next_frame_cmd)(void *, uint32_t, uint32_t);
static int      (*s_next_fusion)(uint32_t, uintptr_t, HrFusionArgs *);
static uint32_t (*s_next_plan_a)(void);
static uint32_t (*s_next_plan_b)(void);
static void *s_next_mirror __asm__("hhrs_next_mirror") __attribute__((used));

static uint8_t rd8(uint32_t va) { return *(const volatile uint8_t *)(uintptr_t)va; }
static uint32_t rd32(uint32_t va) { return *(const volatile uint32_t *)(uintptr_t)va; }

static int in_hrs(void) { return rd8(VA_HRS_ACTIVE_U8) == 1u; }

/* Capture session + waiter only. The callback slot 0x08AA7EF8 is NOT a busy flag: stock registers it
 * on HRS entry and keeps it while idle (DC-S5D, 2026-12-04: booting straight into HRS left it set and
 * the plugin refused to start). */
static int camera_idle(void) {
    return rd8(VA_CAPTURE_SESSION_U8) == 0u && rd32(VA_CAPTURE_WAITER) == 0u &&
           rd8(VA_MOVIE_REC_U8) == 0u;
}

static int handheld_on(void) {
    return s_hooked && __atomic_load_n(&s_handheld, __ATOMIC_ACQUIRE) != 0 && rd8(VA_HH_MIRROR_U8) == 0u;
}

static int exp16_active(void) {
    return s_hooked && __atomic_load_n(&s_exp16, __ATOMIC_ACQUIRE) != 0 && in_hrs() &&
           rd8(VA_HH_MIRROR_U8) == 1u;
}

/* RAM mirror only: 1 while the experiment is on inside HRS, else back to the stock store value */
static void exp16_sync(void) {
    uint8_t want;
    if (s_hooked && __atomic_load_n(&s_exp16, __ATOMIC_ACQUIRE) != 0 && in_hrs()) want = 1u;
    else if (s_mirror_touched) want = rd8(VA_HH_STORE_U8);
    else return;
    if (rd8(VA_HH_MIRROR_U8) != want) {
        *(volatile uint8_t *)(uintptr_t)VA_HH_MIRROR_U8 = want;
        __asm__ volatile("dmb ish" ::: "memory");
    }
    s_mirror_touched = want == 1u ? 1u : 0u;
}

/* ========================= hooks ========================= */

static uint32_t hk_plan_a(void) { exp16_sync(); return s_next_plan_a(); }
static uint32_t hk_plan_b(void) { exp16_sync(); return s_next_plan_b(); }


static uint32_t hk_ibis_gate(void) {
    uint32_t blocked = s_next_gate ? s_next_gate() : 1u;
    if (blocked != 1u || !handheld_on() || !in_hrs()) {
        s_last_gate = blocked == 1u ? 1u : 2u;
        return blocked;
    }
    uint8_t req = rd8(VA_IBIS_REQ_U8);
    if (req != 1u && req != 2u && req != 0xFFu) { s_last_gate = 1u; return blocked; }

    const volatile uint32_t *plan = (const volatile uint32_t *)(uintptr_t)VA_CAPTURE_PLAN;
    uint32_t mode = plan[0], route = plan[1], frames = plan[5];
    uint32_t allow = 0u;
    if ((mode | route | plan[2] | plan[3] | plan[4] | frames) == 0u)
        allow = 1u;                                   /* cold boot: no plan published yet */
    else if (route == PLAN_STOCK_ROUTE &&
             ((mode == PLAN_EIGHT_FRAME && frames == 8u) || (mode == PLAN_SINGLE && frames == 0u)))
        allow = 1u;                                   /* 8-frame plan, or entry refresh before it */
    s_last_gate = allow ? 0u : 1u;
    return allow ? 0u : blocked;
}

static uint32_t hk_motion_get(void) {
    return handheld_on() ? 1u : s_next_motion_get();
}

/* S5II greys the item out; here the stock value is simply kept while handheld is on */
static void hk_motion_set(uint32_t v) {
    if (handheld_on()) return;
    s_next_motion_set(v);
}

static void hk_frame_cmd(void *args, uint32_t cmd, uint32_t val) {
    s_next_frame_cmd(args, cmd, val);
    if (handheld_on() && in_hrs()) {
        ((uint16_t *)args)[2] = 1u;
        if (s_frame_cnt < 255u) s_frame_cnt++;
    } else if (exp16_active()) {
        if (s_frame_cnt < 255u) s_frame_cnt++;    /* stock 0x502 frames, untouched */
    }
}

static int hk_fusion(uint32_t task, uintptr_t worker, HrFusionArgs *a) {
    if (worker == FUSION_WORKER && a && a->descriptor && *a->descriptor == PLAN_EIGHT_FRAME) {
        if (handheld_on()) a->motion_processing = 1u;
        s_last_fusion = a->motion_processing;
        s_last_frames = s_frame_cnt;
        s_frame_cnt = 0u;
    } else if (worker == FUSION_WORKER && a && a->descriptor && *a->descriptor == PLAN_HANDHELD16) {
        s_last_fusion = 2u;                       /* stock handheld fusion reached */
        s_last_frames = s_frame_cnt;
        s_frame_cnt = 0u;
    }
    return s_next_fusion(task, worker, a);
}

/* The LCD and dials share the shutter mirror: in M mode the preview still reports the stock 8 s
 * limit, so hand the selected slower value through. Entered by branch with the stock registers:
 * r0 = UI settings, r4 = candidate value, r8 -> selected shutter. Resumes via the trampoline. */
__attribute__((naked, noinline))
static void hk_shutter_mirror(void) {
    __asm__ volatile(
        "push {r1, r2}\n"
        "cmn.w r4, #768\n"
        "bne 1f\n"
        "ldrb.w r1, [r0, #0xa80]\n"
        "cmp r1, #0x12\n"
        "bne 1f\n"
        "ldrb.w r1, [r8, #4]\n"
        "cmp r1, #1\n"
        "bne 1f\n"
        "ldrb.w r1, [r8, #10]\n"
        "cbnz r1, 1f\n"
        "ldr r2, 3f\n"
        "ldr r1, [r2]\n"
        "ldr r2, 4f\n"
        "cmp r1, r2\n"
        "bne 1f\n"
        "ldrsh.w r1, [r8]\n"
        "cmp r1, r2\n"
        "blt 1f\n"
        "cmn.w r1, #768\n"
        "bge 1f\n"
        "mov r4, r1\n"
        "1: ldr r1, 2f\n"
        "ldr r1, [r1]\n"
        "ldr r2, [sp, #4]\n"
        "str r1, [sp, #4]\n"
        "pop {r1, pc}\n"
        ".balign 4\n"
        "2: .word hhrs_next_mirror\n"
        "3: .word 0x067843d0\n"
        "4: .word 0xfffffa00\n"
    );
}

/* ========================= exposure limits ========================= */

static uint32_t lim_read(const HrLimit *l) {
    const volatile uint16_t *p = (const volatile uint16_t *)(uintptr_t)l->va;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 16);
}

static void lim_write(const HrLimit *l, uint32_t v) {
    if (l->size == 2u) *(volatile uint16_t *)(uintptr_t)l->va = (uint16_t)v;
    else               *(volatile uint32_t *)(uintptr_t)l->va = v;
    s_api->icache_sync_smp(l->va, l->size);
}

static void limits_restore(void) {
    while (s_applied != 0u) {
        const HrLimit *l = &s_limits[--s_applied];
        if (lim_read(l) == l->extended) lim_write(l, l->stock);
    }
}

static int limits_apply(void) {
    if (s_applied == COUNT_OF(s_limits)) return 0;
    for (uint32_t i = s_applied; i < COUNT_OF(s_limits); ++i) {
        const HrLimit *l = &s_limits[i];
        if (lim_read(l) != l->stock) { limits_restore(); return -1; }
        lim_write(l, l->extended);
        s_applied = i + 1u;
    }
    return 0;
}

/* ========================= fingerprints ========================= */

static int fw_verify(void) {
    for (uint32_t i = 0u; i < COUNT_OF(s_prints); ++i) {
        const HrPrint *p = &s_prints[i];
        if (s5_addr_is_protected(p->va, (uint32_t)p->n * 2u)) return 0;
        const volatile uint16_t *m = (const volatile uint16_t *)(uintptr_t)p->va;
        for (uint32_t k = 0u; k < p->n; ++k)
            if (m[k] != p->hw[k]) return 0;
    }
    for (uint32_t i = 0u; i < COUNT_OF(s_limits); ++i)
        if (s5_addr_is_protected(s_limits[i].va, 4u) || lim_read(&s_limits[i]) != s_limits[i].stock)
            return 0;
    return 1;
}

/* ========================= UI ========================= */

static int32_t get_handheld(void *ctx) { (void)ctx; return s_handheld; }
static void set_handheld(void *ctx, int32_t v) {
    (void)ctx;
    int32_t nv = v ? 1 : 0;
    if (nv == s_handheld) return;
    if (!camera_idle()) {
        if (s_api->ui_toast) s_api->ui_toast("拍摄结束后再切换", 2000u);
        return;
    }
    __atomic_store_n(&s_handheld, nv, __ATOMIC_RELEASE);
    if (in_hrs() && s_api->ui_toast)
        s_api->ui_toast("退出并重新进入高分辨率模式后生效", 2200u);
}

static int32_t get_exp16(void *ctx) { (void)ctx; return s_exp16; }
static void set_exp16(void *ctx, int32_t v) {
    (void)ctx;
    int32_t nv = v ? 1 : 0;
    if (nv == s_exp16 || !s_hooked) return;
    if (!camera_idle()) {
        if (s_api->ui_toast) s_api->ui_toast("拍摄结束后再切换", 2000u);
        return;
    }
    if (nv) s_frame_cnt = 0u;
    __atomic_store_n(&s_exp16, nv, __ATOMIC_RELEASE);
    exp16_sync();
    if (in_hrs() && s_api->ui_toast)
        s_api->ui_toast("退出并重新进入高分辨率模式后生效", 2200u);
}

static int32_t get_expo(void *ctx) { (void)ctx; return s_expo; }
static void set_expo(void *ctx, int32_t v) {
    (void)ctx;
    int32_t nv = v ? 1 : 0;
    if (!s_fw_ok) { s_expo = nv; return; }
    if (nv == s_expo && (nv ? s_applied == COUNT_OF(s_limits) : s_applied == 0u)) return;
    if (!camera_idle()) {
        if (s_api->ui_toast) s_api->ui_toast("拍摄结束后再切换", 2000u);
        return;
    }
    if (nv) {
        if (limits_apply() != 0) { s_expo = 0; return; }
    } else {
        limits_restore();
    }
    s_expo = nv;
}

/* "高分辨率:关" / "高分辨率:开 防抖:开 合成:MODE2 8帧 曝光:60秒/ISO扩展" */
static void fmt_status(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    uint32_t p = 0u;
    if (!buf || cap < 8u) return;
    buf[0] = '\0';
    if (!s_fw_ok) { s5_str_append(buf, &p, cap, s_busy_at_load ? "加载时相机忙,重启后生效" : "固件不匹配,未启用"); return; }
    s5_str_append(buf, &p, cap, in_hrs() ? "高分辨率:开" : "高分辨率:关");
    if (s_exp16) {
        s5_str_append(buf, &p, cap, " 16帧实验");
        if (exp16_active() && s_frame_cnt) {
            s5_str_append(buf, &p, cap, " 已拍");
            s5_str_append_u32(buf, &p, cap, s_frame_cnt);
        }
    }
    if (s_last_gate != 0xFFu)
        s5_str_append(buf, &p, cap, s_last_gate == 1u ? " 防抖:关" : " 防抖:开");
    if (s_last_fusion != 0xFFu) {
        s5_str_append(buf, &p, cap, s_last_fusion == 2u ? " 合成:手持" :
                                    (s_last_fusion ? " 合成:MODE2" : " 合成:MODE1"));
        if (s_last_frames) {
            s5_str_append(buf, &p, cap, " ");
            s5_str_append_u32(buf, &p, cap, s_last_frames);
            s5_str_append(buf, &p, cap, "帧");
        }
    }
    s5_str_append(buf, &p, cap, s_applied == COUNT_OF(s_limits) ? " 曝光:扩展" : " 曝光:原厂");
}

static void hh_on_deinit(void) {
    __atomic_store_n(&s_handheld, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_exp16, 0, __ATOMIC_RELEASE);
    exp16_sync();
    for (uint32_t i = s_hook_n; i-- > 0u; )
        (void)s_api->hook_remove(s_hook_ids[i]);
    s_hook_n = 0u;
    s_hooked = 0u;
    limits_restore();
}

static int hook_all(const S5CoreApi *api) {
    if (api->hook_bl(CS_IBIS_GATE, (void *)hk_ibis_gate, &s_hook_ids[s_hook_n], (void **)&s_next_gate) != S5_HOOK_OK) return -1;
    s_hook_n++;
    if (api->hook_bl(CS_MOTION_GET, (void *)hk_motion_get, &s_hook_ids[s_hook_n], (void **)&s_next_motion_get) != S5_HOOK_OK) return -1;
    s_hook_n++;
    if (api->hook_bl(CS_MOTION_SET, (void *)hk_motion_set, &s_hook_ids[s_hook_n], (void **)&s_next_motion_set) != S5_HOOK_OK) return -1;
    s_hook_n++;
    if (api->hook_bl(CS_FRAME_CMD, (void *)hk_frame_cmd, &s_hook_ids[s_hook_n], (void **)&s_next_frame_cmd) != S5_HOOK_OK) return -1;
    s_hook_n++;
    if (api->hook_bl(CS_FUSION_QUEUE, (void *)hk_fusion, &s_hook_ids[s_hook_n], (void **)&s_next_fusion) != S5_HOOK_OK) return -1;
    s_hook_n++;
    if (api->hook_bl(CS_PLAN_SEL_A, (void *)hk_plan_a, &s_hook_ids[s_hook_n], (void **)&s_next_plan_a) != S5_HOOK_OK) return -1;
    s_hook_n++;
    if (api->hook_bl(CS_PLAN_SEL_B, (void *)hk_plan_b, &s_hook_ids[s_hook_n], (void **)&s_next_plan_b) != S5_HOOK_OK) return -1;
    s_hook_n++;
    if (api->hook_inline(VA_UI_SHUTTER_MIRROR, (void *)hk_shutter_mirror, &s_hook_ids[s_hook_n], &s_next_mirror) != S5_HOOK_OK) return -1;
    s_hook_n++;
    return 0;
}

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api) {
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR ||
        api->struct_size < (uint32_t)(offsetof(S5CoreApi, register_deinit) + sizeof(api->register_deinit)) ||
        !api->register_deinit || !api->hook_bl || !api->hook_inline || !api->hook_remove || !api->icache_sync_smp)
        return -1;
    s_api = api;
    s_handheld = 0;
    s_exp16 = 0;
    s_mirror_touched = 0u;
    s_expo = 1;
    s_applied = 0u;
    s_hook_n = 0u;
    s_hooked = 0u;
    {
        int fw = fw_verify();
        s_busy_at_load = (fw && !camera_idle()) ? 1u : 0u;
        s_fw_ok = (fw && !s_busy_at_load) ? 1u : 0u;
    }

    if (api->register_deinit(hh_on_deinit) != 0)
        return -2;

    if (s_fw_ok) {
        /* v1/v2 test builds could leave the hidden 16-frame handheld setting set: put the stock
         * S5 value back (RAM only; the plan selector reads the mirror at capture time). */
        if (!in_hrs() && (rd8(VA_HH_STORE_U8) != 0u || rd8(VA_HH_MIRROR_U8) != 0u)) {
            *(volatile uint8_t *)(uintptr_t)VA_HH_STORE_U8 = 0u;
            *(volatile uint8_t *)(uintptr_t)VA_HH_MIRROR_U8 = 0u;
            __asm__ volatile("dmb ish" ::: "memory");
        }
        if (hook_all(api) != 0) {
            hh_on_deinit();
            s_fw_ok = 0u;
        } else {
            s_hooked = 1u;
            if (limits_apply() != 0) s_expo = 0;
        }
    }

    S5UiHandle l1 = api->ui_add_l1_tab("高分辨率", FOURCC_HHRS);
    if (l1 < 0) return -10;

    static const S5UiItemSpec items[4] = {
        {
            .plugin_fourcc = FOURCC_HHRS, .item_id = 1u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "手持高分辨率",
            .ctx = 0, .get_val = get_handheld, .set_val = set_handheld,
            .help = "同 S5II：高分辨率模式下机身防抖照常工作，运动模糊处理固定为 MODE2\n"
                    "需开启机身防抖；使用三脚架时请关闭，画质最好",
        },
        {
            .plugin_fourcc = FOURCC_HHRS, .item_id = 3u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "扩展曝光范围",
            .ctx = 0, .get_val = get_expo, .set_val = set_expo,
            .help = "快门 60 秒 - 1/8000 秒（原厂 8 秒）\n"
                    "手动 ISO 上限随扩展 ISO 设置（原厂 3200），自动 ISO 最高 51200",
        },
        {
            .plugin_fourcc = FOURCC_HHRS, .item_id = 4u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "16帧手持(实验)",
            .ctx = 0, .get_val = get_exp16, .set_val = set_exp16,
            .help = "原厂为 S5II 预留、S5 未启用的 16 帧手持合成，不保存，每次开机自动关闭\n"
                    "可能卡死需拔电池；请连着 USB 测试，卡死后先别拔，等远程读取状态",
        },
        {
            .plugin_fourcc = FOURCC_HHRS, .item_id = 2u, .kind = S5_UI_INFO,
            .flags = S5_UI_FLAG_HIGHLIGHT_ON | S5_UI_FLAG_LIVE,
            .refresh_ms = 500u,
            .label = "状态",
            .format_val = fmt_status,
        },
    };
    for (uint32_t i = 0u; i < 4u; ++i)
        if (api->ui_register_item(l1, &items[i]) < 0)
            return -11;

    api->trace_push('R');
    api->log_str(s_fw_ok ? "[hhrs] v3.1 8-frame handheld + 16-frame experiment + exposure range ready\n"
                         : "[hhrs] fingerprint mismatch or busy: inactive\n");
    return 0;
}
