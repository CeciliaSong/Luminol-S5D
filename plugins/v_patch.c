/* Unified Video Unlock + 5.9K/OpenGate Bitrate Control Plugin: v_patch.s5p (strict FAT32 8.3)
 *
 * Architecture: 6 处 Hook + 零 Hook 0x067E6DD8 格式表直写 + 零 Hook VBV2/实时菜单同步
 *
 * Fuses Luminol's anchor-guarded MC801 V2.90 safety, zero-hook 0x067E6DD8 MOV format
 * jump-table direct RAM writes, instant live UI menu sync, A:\VPAT.LOG readback telemetry,
 * and unified "视频解锁" Luminol tab (backwards-compatible with "v_patch" KV namespace)
 * with Round-4 real-HW verified 250M/265M HEVC rate-control + VBV2 boost (opt-in; defaults
 * conservatively to 200M 原厂), non-destructive NTSC + PAL menu append preserving 100% of
 * stock modes, and 99h59m59s unlimited recording timer:
 *
 *   1. Multi-Anchor Firmware Guard (100% verified BEFORE any prefill, hook, or RAM write):
 *        - 11 core MC801 V2.90 03_program.bin signature anchors (including stock 0x068261B6=0x4628).
 *        - 13 aligned uint32_t 0x067E6DD8 MOV format jump-table entries (0x03FA / 0x03FC).
 *        - 6 aligned uint32_t struct_74C[+0x654] VBV2 anchors (182,400..300,000).
 *        - Distinct error reporting for anchor mismatch vs prefill failure vs partial hook rollback.
 *
 *   2. Minimal-Invasion Hybrid Patching (6 处 Hook + 零 Hook 0x067E6DD8 格式表直写):
 *        - Data Patch A (0 hooks): 13 aligned uint32_t words in 0x067E6DD8 (0x03FA -> 0x03FC),
 *          enabling 6x 4K/C4K/4K-A 400M ALL-I + 3x FHD 200M ALL-I + 4x Extra MOV modes without
 *          hooking 0x067E6DA4.
 *        - Data Patch B (0 hooks): aligned uint32_t struct_74C[+0x654] VBV2 refill rate
 *          (0x069C0FC4..0x069C25A8 for 0x1054..0x1057 only; 0x1058/0x1059 stay 100% stock 182,400),
 *          strictly locked while recording (0x0B3939D8 != 0) and atomically restored on 200M / OFF /
 *          hot-unload / dram_sleep.
 *        - Data Patch C (anchor-guarded instant live menu sync): updates live UI table 0x08A6836C
 *          on init & UI toggles when verified to hold stock NTSC MOV (34 entries) or PAL MOV (22
 *          entries), skipping MP4/non-MOV tables and strictly capped at 92 entries (0x08A6836C..
 *          0x08A68653, strictly before next stock table @ 0x08A68654).
 *        - 6 Clean 4B Chained Hooks (all restored byte-for-byte on hot-unload / dram_sleep):
 *            * 0x06826102 (inline 4B): Unlimited recording time + 0x08CC2048 0x707 -> 0x57E3F
 *            * 0x0646287E (inline 4B): Dynamic QID validator faithfully preserving ALL 6 stock
 *                                      pre-whitelist hardware/mode guards (0x06462892..0x06462960)
 *                                      plus HDMI RAW (0x06462962), NTSC/PAL isolation, and crop check
 *            * 0x06693104 (BL     4B): Non-destructive MOV menu merge (NTSC/PAL) in stock order
 *                                      (resolution > fps > bitrate, descending) + dcache_clean_inv
 *            * 0x065AF25C (inline 4B): Prefilled write-once immutable HEVC profile table (12 x 128B)
 *            * 0x065A6742 (inline 4B): Prefilled write-once immutable HEVC rc12 table (12 x 64B)
 *            * 0x0656DDAA (inline 4B): Recording bitrate reporting (0x02AB/0x02AC when > 200M)
 *
 *   3. DDR-Safe Per-Mode Bitrate Ceilings (91.00 MiB fixed HEVC pool @ 07:0x0773E3C0):
 *        - Default tier: 200M (原厂) — 100% stock HEVC rate-control & VBV2 (182,400) passthrough.
 *        - 0x1056 (5.9K 29.97p, w[0]=83M): up to 265M (88.9M). 0x1054/0x1055 (5.4K OG) are never
 *          reached: 0x00F0/0x00EF stay hidden (REC hangs, LumiMod/Luminol#55).
 *        - 0x1055 (5.4K OG 25.00p, w[0]=89M) & 0x1057 (5.9K 25.00p, w[0]=89M): up to 210M (88.6M).
 *        - 0x1058 (5.9K 24.00p, w[0]=91M) & 0x1059 (5.9K 23.98p, w[0]=91M): 100% untouched stock
 *          passthrough (w[17]=1, w[18]=192M, rc12=stock, VBV2=182,400) even under 250M/265M!
 *        - 0x00ED (6K OG 23.98p, w[0]=91M): never above stock 200M (strict OOM redline); the optional
 *          experimental "6K OG 超采输出/码率" items may only shrink its output size and LOWER its bitrate.
 *        - 4K/C4K/4K-A ALL-I (0x0090..B8): 100% untouched native stock 400M 4:2:2 10-bit H.264.
 *
 * ZERO FPU/VFP, ZERO libc/heap, ZERO SD I/O inside hooks or dram_sleep teardown, stack <= 256 B.
 */
#include <stddef.h>
#include "s5_plugin_abi.h"
#include "common/s5_common.h"

#define FOURCC_VPAT                  0x54415056u /* "VPAT" */

/* Verified MC801 V2.90 03_program.bin hook sites (all clear of S5_PROTECTED_RANGES) */
#define VA_VP_REC_LIMIT              0x06826102u
#define VA_VP_QID_ALLOW              0x0646287Eu
#define VA_VP_MENU_COPY_BL           0x06693104u
#define VA_VP_RCP_PROF               0x065AF25Cu
#define VA_VP_RCP_RC12               0x065A6742u
#define VA_VP_REC_BPS                0x0656DDAAu

/* Verified MC801 V2.90 stock Thumb helper addresses (odd |1 for Thumb interworking)
 * Disassembled directly from stock 03_program.bin @ 0x0646287E..0x064629B0:
 *   Guard 1 (0x06462892..0x064628AC): desc[+0x24]==1 && 0x066B6BAA(rec_dial) && *(u8*)0x08CC1C08==7
 *   Guard 2 (0x064628AE..0x064628D0): 0x066B3B78(q16) && !0x0666CBFC() && 0x066B6BAA(rec_dial) && *(u8*)0x08CC1C08==7
 *   Guard 3 (0x064628D2..0x064628DF): 0x0668642E() (APS-C/Ex-Tele crop lock) && 0x066B709C(q16) (res_cls 10/11: 5.4K/5.9K/6K)
 *   Guard 4 (0x064628E0..0x06462908): 0x066B6A10() (*(u8*)0x08CC0DCC==1) -> blocks {0x0D,0x0F,0x2B,0x6B,0x6C,0x800D,0x800F}
 *   Guard 5 (0x0646290A..0x06462942): 0x066B6CFC(rec_dial) (Live Cropping) -> allows only {7,8,0x8007} or {0x8008,0x802C,0x8086}&0x066B7108
 *   Guard 6 (0x06462944..0x06462960): 0x066B26E6() (VFR/S&Q) -> blocks 0x066BD98C(q16) (0xF9..0xFD) & (0x0668642E() && desc[+0x08]==4)
 *   HDMI RAW (0x06462962..0x06462968): *(u8*)0x08CC59E6==1 -> strictly HDMI RAW whitelist only */
#define VP_FN_QID_SUPPORTS_CROP      0x0645DCE1u /* 0x0645DCE0|1 */
#define VP_FN_QID_DESC               0x066B2849u /* 0x066B2848|1: returns 40B QID row in 0x08AA45E0 */
#define VP_FN_GUARD_MODE_A           0x066B6BABu /* 0x066B6BAA|1: mode-7 / 10-bit / hi-res exclusion check */
#define VP_FN_IS_HIRES_QID           0x066B3B79u /* 0x066B3B78|1: desc[+8] in {5, 6, 8} (4K/C4K/4K-A) */
#define VP_FN_HAS_HIGH_CAP           0x0666CBFDu /* 0x0666CBFC|1: *(u8*)0x08AB18AB != 0 */
#define VP_FN_IS_CROP_LOCKED         0x0668642Fu /* 0x0668642E|1: APS-C lens / Ex-Tele crop active */
#define VP_FN_IS_5K_6K_QID           0x066B709Du /* 0x066B709C|1: desc[+8] in {10, 11} (5.4K/5.9K/6K) */
#define VP_FN_IS_SPECIAL_MODE        0x066B6A11u /* 0x066B6A10|1: *(u8*)0x08CC0DCC == 1 */
#define VP_FN_IS_LIVE_CROP           0x066B6CFDu /* 0x066B6CFC|1: Live Cropping / strict QID mode */
#define VP_FN_LIVE_CROP_SUB          0x066B7109u /* 0x066B7108|1: Live Cropping sub-mode check on 0x08CC4B48 */
#define VP_FN_IS_VFR_SQ              0x066B26E7u /* 0x066B26E6|1: VFR / S&Q mode active */
#define VP_FN_IS_VFR_BANNED_QID      0x066BD98Du /* 0x066BD98C|1: q16 in 0x00F9..0x00FD */

/* Verified MC801 V2.90 DRAM state addresses */
#define VP_ADDR_REC_DIAL_MODE        0x08CC1820u /* 0x08CC0DA0 + 0xA80 */
#define VP_ADDR_GUARD_MODE7          0x08CC1C08u /* 0x08CC0DA0 + 0xE68 */
#define VP_ADDR_LIVE_CROP_TYPE       0x08CC4B48u /* u8: Live Cropping mode byte */
#define VP_ADDR_CROP_MODE_0646       0x08CC5485u /* u8: 1=APS-C/PIXEL-PIXEL crop menu view */
#define VP_ADDR_HDMI_RAW_EN          0x08CC59E6u /* u8: 1=HDMI RAW output active */
#define VP_ADDR_SYS_FREQ_PAL         0x08CC59ECu /* u8: 1=PAL 50Hz, 0=NTSC 59.94Hz */
#define VP_ADDR_REC_MAX_SEC_STATE    0x08CC2048u /* u32: 0x707 (29m59s) -> 0x57E3F (99h59m59s) */
#define VP_ADDR_OSD_MOVIE_REC        0x0B3939D8u /* u8: [反汇编][实机] 1=actively recording movie (0x0B392E90+0xB48) */
#define VP_ADDR_LIVE_UI_MENU         0x08A6836Cu
#define VP_ADDR_DRAM_NTSC_MOV_TPL    0x08A68B6Cu
#define VP_ADDR_DRAM_PAL_MOV_TPL     0x08A68C84u

/* Exact disassembly-verified capacity of 0x08A6836C..0x08A68653 (next stock table starts @ 0x08A68654!) */
#define VP_MENU_BUF_MAX_ENTRIES      92u
#define VP_NTSC_STOCK_CNT            34u
#define VP_PAL_STOCK_CNT             22u

#define VP_ENC_MODE_FIRST            0x1054u
#define VP_ENC_MODE_COUNT            6u   /* 0x1054..0x1059 */
#define VP_BOOST_LEVELS              2u   /* idx 1=250M, idx 2=265M */
#define VP_IMMUTABLE_SLOTS           (VP_ENC_MODE_COUNT * VP_BOOST_LEVELS) /* 12 permanent slots */

/* Core-owned persistent RAM @ 0x07201000..0x07201FFF (upper 4 KiB of S5_APP_STATE_ADDR 0x07200000..
 * 0x07201FFF; S5HeapPersistRec uses only +0x0000..+0x0013). Zeroed at DevKit build, outside plugin
 * arenas and managed heap, NEVER zeroed by s5_plugin_unload() or s5_heap_free_owner(). Guarantees
 * any pointer returned by rcp_prof()/rcp_rc12() (e.g. consumer 0x06547C56 -> [r5,#0x48] @ 0x06547C8C)
 * remains forever valid & non-zero even if v_patch.s5p is hot-unloaded or hot-reloaded mid-use! */
#define VP_PERSIST_TBL_VA            0x07201000u
#define VP_PERSIST_TBL_MAGIC         0x54505653u /* "SVPT" */
#define VP_PERSIST_TBL_VERSION       1u
#define VP_PERSIST_CFG_SIG           ((250u << 16u) | 265u)

/* Binary-verified HEVCRateCtrl secondary VBV2 refill rate (struct_74C[+0x654]) */
#define VP_S74C_VBV2_STOCK           182400u
#define VP_S74C_VBV2_MAX_SAFE        300000u
#define VP_S74C_VBV2_KIB_PER_MBPS    977u

#define VP_BR_200M                   0
#define VP_BR_250M                   1
#define VP_BR_265M                   2
#define VP_BR_COUNT                  3u

#define VP_LIVE_SKIP                 0u
#define VP_LIVE_NTSC                 1u
#define VP_LIVE_PAL                  2u

#define VP_INIT_OK                   0u
#define VP_INIT_ERR_ANCHOR           1u
#define VP_INIT_ERR_PREFILL          2u
#define VP_INIT_ERR_HOOK             3u

typedef struct {
    uint32_t addr;
    uint16_t expected;
} VpAnchor16;

typedef struct {
    uint32_t addr;
    uint32_t unlock_val;
    uint32_t stock_val;
    uint8_t  is_alli; /* 1 = gated by s_alli_en, 0 = extra MOV mode (always on when s_enabled) */
} VpFmtPatch32;

/* 11 core MC801 V2.90 03_program.bin signature anchors (0x068261B6 stays stock 0x4628) */
static const VpAnchor16 k_core_anchors[] = {
    { 0x066B493Au, 0x2801u },
    { 0x066B493Eu, 0xB2E0u },
    { 0x066B4952u, 0x486Bu },
    { 0x066B4956u, 0xBD10u },
    { 0x06F15E8Cu, 0x00CEu },
    { 0x06F15E98u, 0xFFFFu },
    { 0x07089604u, 0x00CEu },
    { 0x07089634u, 0xFFFFu },
    { 0x068261B4u, 0x460Du },
    { 0x068261B6u, 0x4628u },
    { 0x068261B8u, 0xE8BDu },
};

/* 13 aligned uint32_t MOV format jump-table entries @ 0x067E6DD8 + (qid-2)*4 (0x03FA -> 0x03FC)
 * Zero-hook atomic data patch (0x067E6DA4 remains untouched stock!).
 * (6K/5.4K/5.9K 0x00ED/EF/F0/F1/F3/F4 and 0x008B/8C are already 0x03FC in stock firmware.) */
static const VpFmtPatch32 k_fmt_tbl[] = {
    { 0x067E7010u, 0x000003FCu, 0x000003FAu, 1u }, /* 0x0090 C4K  29.97p 400M ALL-I */
    { 0x067E7030u, 0x000003FCu, 0x000003FAu, 1u }, /* 0x0098 C4K  23.98p 400M ALL-I */
    { 0x067E705Cu, 0x000003FCu, 0x000003FAu, 1u }, /* 0x00A3 4K   29.97p 400M ALL-I */
    { 0x067E7074u, 0x000003FCu, 0x000003FAu, 1u }, /* 0x00A9 4K   23.98p 400M ALL-I */
    { 0x067E70A4u, 0x000003FCu, 0x000003FAu, 1u }, /* 0x00B5 4K-A 29.97p 400M ALL-I */
    { 0x067E70B0u, 0x000003FCu, 0x000003FAu, 1u }, /* 0x00B8 4K-A 23.98p 400M ALL-I */
    { 0x067E70C0u, 0x000003FCu, 0x000003FAu, 1u }, /* 0x00BC FHD  59.94p 200M ALL-I */
    { 0x067E70F8u, 0x000003FCu, 0x000003FAu, 1u }, /* 0x00CA FHD  29.97p 200M ALL-I */
    { 0x067E7110u, 0x000003FCu, 0x000003FAu, 1u }, /* 0x00D0 FHD  23.98p 200M ALL-I */
    { 0x067E7088u, 0x000003FCu, 0x000003FAu, 0u }, /* 0x00AE 4K-A 59.94p 200M */
    { 0x067E708Cu, 0x000003FCu, 0x000003FAu, 0u }, /* 0x00AF 4K-A 50.00p 200M PAL */
    { 0x067E70A0u, 0x000003FCu, 0x000003FAu, 0u }, /* 0x00B4 4K-A 29.97p 150M 10-bit */
    { 0x067E70ACu, 0x000003FCu, 0x000003FAu, 0u }, /* 0x00B7 4K-A 23.98p 150M 10-bit */
};

static const uint32_t VP_S74C_VBV2_ADDR[VP_ENC_MODE_COUNT] = {
    0x069C0FC4u, /* 0x1054: 5.4K OpenGate 29.97p (w[0]=83 MiB) */
    0x069C1710u, /* 0x1055: 5.4K OpenGate 25.00p (w[0]=89 MiB) */
    0x069C1E5Cu, /* 0x1056: 5.9K 29.97p          (w[0]=83 MiB) */
    0x069C25A8u, /* 0x1057: 5.9K 25.00p          (w[0]=89 MiB) */
    0x069C2CF4u, /* 0x1058: 5.9K 24.00p          (w[0]=91 MiB redline -> always stock 182400) */
    0x069C3440u, /* 0x1059: 5.9K 23.98p          (w[0]=91 MiB redline -> always stock 182400) */
};

static const uint32_t VP_BITRATE_MBPS[VP_BR_COUNT] = { 200u, 250u, 265u };
static const char *const VP_BR_LABELS[VP_BR_COUNT] = {
    "200M (原厂)", "250M (稳态)", "265M (满血安全)",
};
static const char *const VP_ON_TOASTS[VP_BR_COUNT] = {
    "已开启视频解锁 (200M原厂)",
    "已开启视频解锁 (250M稳态)",
    "已开启视频解锁 (265M满血)",
};

/* 6K OG 23.98p only (stock 200M). 5.4K OG 0x00F0/0x00EF stay hidden: their res class 0x0B maps to
 * sensor mode key 0x2E, which has no record in the CMOS driver table 0x06FB0770, so pressing REC
 * blocks uiTSK forever (LumiMod/Luminol#55, fixed upstream in #64). */
static const uint16_t VP_QIDS_OG_NTSC[]    = { 0x00EDu };
static const uint16_t VP_QIDS_59K_NTSC[]   = { 0x00F4u, 0x00F1u }; /* 5.9K 29.97p + 5.9K 23.98p (stock 200M) */
static const uint16_t VP_QIDS_59K_PAL[]    = { 0x00F3u };          /* 5.9K 25.00p (up to 210M) */
static const uint16_t VP_QIDS_ALLI_NTSC[]  = {
    0x0090u, 0x0098u, /* C4K  29.97p / 23.98p 400M ALL-I */
    0x00A3u, 0x00A9u, /* 4K   29.97p / 23.98p 400M ALL-I */
    0x00B5u, 0x00B8u, /* 4K-A 29.97p / 23.98p 400M ALL-I */
    0x00BCu, 0x00CAu, 0x00D0u, /* FHD 59.94p / 29.97p / 23.98p 200M ALL-I */
};
static const uint16_t VP_QIDS_EXTRA_NTSC[] = { 0x008Bu, 0x00AEu, 0x00B4u, 0x00B7u };
static const uint16_t VP_QIDS_EXTRA_PAL[]  = { 0x008Cu, 0x00AFu };

#define VP_ARR_LEN(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))

typedef const uint32_t *(*vp_qid_desc_fn)(uint32_t base_qid);
typedef int             (*vp_qid_supports_crop_fn)(uint32_t qid);
typedef int             (*vp_u8_pred_fn)(uint8_t arg);
typedef int             (*vp_u16_pred_fn)(uint16_t arg);
typedef int             (*vp_void_pred_fn)(void);
typedef uint32_t        (*orig_rec_limit_fn)(void);
typedef int             (*orig_qid_allow_fn)(uint32_t qid);
typedef void            (*orig_menu_copy_fn)(uint16_t *dst, const uint16_t *src);
typedef const uint32_t *(*orig_rcp_prof_fn)(uint32_t enc_mode);
typedef const uint32_t *(*orig_rcp_rc12_fn)(uint32_t enc_mode);
typedef uint32_t        (*orig_rec_bps_fn)(uint32_t rec_mode);

/* Dedicated 64B-isolated spinlock and callback-quiescence counter (zero false sharing) */
static volatile uint32_t s_vp_lock     __attribute__((aligned(64))) = 0u;
static volatile uint32_t s_active_cbs  __attribute__((aligned(64))) = 0u;

/* Permanent write-once immutable tables residing in Core-owned persistent RAM @ VP_PERSIST_TBL_VA
 * (0x07201000..0x0720193F, 2,368 B). Prefilled ONCE on first cold boot and NEVER mutated or zeroed
 * on hot-unload / hot-reload / dram_sleep — eliminates post-return dangling pointers in 0x06547C56..C8C. */
typedef struct __attribute__((aligned(64))) {
    uint32_t magic;                            /* +0x000: VP_PERSIST_TBL_MAGIC ("SVPT") */
    uint32_t version;                          /* +0x004: VP_PERSIST_TBL_VERSION */
    uint32_t cfg_sig;                          /* +0x008: VP_PERSIST_CFG_SIG */
    uint32_t crc32;                            /* +0x00C: IEEE CRC32 over prof_ready..rc12_tbl */
    uint8_t  prof_ready[VP_IMMUTABLE_SLOTS];   /* +0x010..+0x01B (12 B) */
    uint8_t  rc12_ready[VP_IMMUTABLE_SLOTS];   /* +0x01C..+0x027 (12 B) */
    uint32_t reserved[6];                      /* +0x028..+0x03F (24 B -> exact 64 B header) */
    uint32_t prof_tbl[VP_IMMUTABLE_SLOTS][32]; /* +0x040..+0x63F (1,536 B, 64B-aligned) */
    uint32_t rc12_tbl[VP_IMMUTABLE_SLOTS][16]; /* +0x640..+0x93F (  768 B, 64B-aligned) */
} VpPersistTables;

_Static_assert(offsetof(VpPersistTables, prof_tbl) == 64u, "VpPersistTables prof_tbl must be 64B-aligned");
_Static_assert(sizeof(VpPersistTables) <= 0x1000u, "VpPersistTables must fit inside 0x07201000..0x07201FFF");

static char             s_log_buf[240];

static const S5CoreApi *s_api              = 0;
static int32_t          s_enabled          = 1;
static int32_t          s_br_idx           = VP_BR_200M; /* Conservative stock 200M default */
static int32_t          s_og_en            = 1;
static int32_t          s_alli_en          = 1;

/* Active bitrate tier latched strictly outside recording (invariant during recording!) */
static volatile uint32_t s_latched_br_idx  = VP_BR_200M;

static volatile uint8_t s_deinited         = 0u;
static volatile uint8_t s_committed        = 0u; /* Set ONLY after ALL anchors + prefill + 6/6 hooks succeed */
static uint8_t          s_anchors_ok       = 0u;
static uint8_t          s_core_valid       = 0u;
static uint8_t          s_init_err         = VP_INIT_OK;
static uint8_t          s_fmt_applied      = 0u;
static uint8_t          s_hooks_ok         = 0u;
static uint8_t          s_live_kind        = VP_LIVE_SKIP;
static uint8_t          s_live_entries     = 0u;
static volatile uint8_t s_rec_max_upgraded = 0u;

static S5HookId         s_hk_limit         = S5_HOOK_INVALID_ID;
static S5HookId         s_hk_allow         = S5_HOOK_INVALID_ID;
static S5HookId         s_hk_menu          = S5_HOOK_INVALID_ID;
static S5HookId         s_hk_prof          = S5_HOOK_INVALID_ID;
static S5HookId         s_hk_rc12          = S5_HOOK_INVALID_ID;
static S5HookId         s_hk_bps           = S5_HOOK_INVALID_ID;

static orig_rec_limit_fn s_next_limit      = 0;
static orig_qid_allow_fn s_next_allow      = 0;
static orig_menu_copy_fn s_next_menu       = 0;
static orig_rcp_prof_fn  s_next_prof       = 0;
static orig_rcp_rc12_fn  s_next_rc12       = 0;
static orig_rec_bps_fn   s_next_bps        = 0;

static inline uint8_t vp_rd8(uint32_t va) {
    return *(const volatile uint8_t *)(uintptr_t)va;
}

/* Bounded ARMv7 LDREX/STREX spinlock (guaranteed Rd != Rt && Rd != Rn via earlyclobber) */
static __attribute__((noinline)) int vp_spin_lock(volatile uint32_t *lock, uint32_t max_tries) {
    for (uint32_t tries = 0u; tries < max_tries; ++tries) {
        uint32_t cur, st;
        uint32_t one = 1u;
        __asm__ volatile(
            "ldrex %0, [%3]\n\t"
            "cmp   %0, #0\n\t"
            "bne   1f\n\t"
            "strex %1, %2, [%3]\n\t"
            "b     2f\n\t"
            "1:\n\t"
            "clrex\n\t"
            "mov   %1, #1\n\t"
            "2:\n\t"
            : "=&r"(cur), "=&r"(st)
            : "r"(one), "r"(lock)
            : "cc", "memory"
        );
        if (cur == 0u && st == 0u) {
            __asm__ volatile("dmb ish" ::: "memory");
            return 1;
        }
    }
    return 0;
}

static inline void vp_spin_unlock(volatile uint32_t *lock) {
    __asm__ volatile("dmb ish" ::: "memory");
    *lock = 0u;
    __asm__ volatile("dsb ish" ::: "memory");
}

static inline void vp_cb_enter(void) {
    (void)s5_atomic_fetch_add_u32(&s_active_cbs, 1u);
    s5_dmb_sy();
}

static inline void vp_cb_leave(void) {
    s5_dmb_sy();
    (void)s5_atomic_fetch_add_u32(&s_active_cbs, 0xFFFFFFFFu);
}

static int vp_is_recording(void) {
    return (vp_rd8(VP_ADDR_OSD_MOVIE_REC) != 0u) ? 1 : 0;
}

static int vp_is_active(void) {
    return (!s_deinited && s_committed && s_core_valid && s_enabled) ? 1 : 0;
}

static void vp_update_latched_br(void) {
    if (vp_is_recording())
        return;
    uint32_t eff = (vp_is_active() && s_br_idx >= 0 && s_br_idx < (int32_t)VP_BR_COUNT)
                   ? (uint32_t)s_br_idx : (uint32_t)VP_BR_200M;
    s_latched_br_idx = eff;
    s5_dmb_sy();
}

static uint32_t vp_eff_br_idx(void) {
    if (s_deinited || !s_committed || !s_core_valid)
        return (uint32_t)VP_BR_200M;
    if (vp_is_recording()) {
        uint32_t l = s_latched_br_idx;
        return (l < VP_BR_COUNT) ? l : (uint32_t)VP_BR_200M;
    }
    if (!s_enabled)
        return (uint32_t)VP_BR_200M;
    int32_t idx = s_br_idx;
    if (idx < 0 || idx >= (int32_t)VP_BR_COUNT)
        return (uint32_t)VP_BR_200M;
    return (uint32_t)idx;
}

static uint32_t vp_scale_from_200m(uint32_t val, uint32_t eff_mbps) {
    uint32_t q = val / 200u;
    uint32_t r = val % 200u;
    return q * eff_mbps + (r * eff_mbps) / 200u;
}

static uint32_t vp_enc_mode_max_mbps(uint32_t enc_mode) {
    switch (enc_mode) {
    case 0x1054u:
    case 0x1056u:
        return 265u; /* stock w[0] = 83 MiB -> 88.90 MiB @ 265M (< 91 MiB redline) */
    case 0x1055u:
    case 0x1057u:
        return 210u; /* stock w[0] = 89 MiB -> 88.60 MiB @ 210M (< 91 MiB redline) */
    case 0x1058u:
    case 0x1059u:
        return 200u; /* stock w[0] = 91 MiB ALREADY AT REDLINE -> 100% stock passthrough */
    default:
        return 200u;
    }
}

static uint32_t vp_clamp_enc_mbps(uint32_t enc_mode, uint32_t target_mbps) {
    uint32_t cap = vp_enc_mode_max_mbps(enc_mode);
    return (target_mbps > cap) ? cap : target_mbps;
}

static uint32_t vp_rec_mode_max_mbps(uint32_t rec_mode) {
    if (rec_mode == 0x02ABu || rec_mode == 0x02ACu) {
        uint32_t is_pal = (vp_rd8(VP_ADDR_SYS_FREQ_PAL) == 1u) ? 1u : 0u;
        return is_pal ? 210u : 265u;
    }
    return 200u;
}

static int vp_list_has_u16(const uint16_t *arr, uint32_t n, uint16_t v) {
    for (uint32_t i = 0u; i < n; ++i)
        if (arr[i] == v) return 1;
    return 0;
}

static int vp_is_qid_unlocked(uint16_t base_qid, int is_pal) {
    if (!vp_is_active())
        return 0;
    if (is_pal) {
        if (vp_list_has_u16(VP_QIDS_59K_PAL, VP_ARR_LEN(VP_QIDS_59K_PAL), base_qid))
            return 1;
        if (vp_list_has_u16(VP_QIDS_EXTRA_PAL, VP_ARR_LEN(VP_QIDS_EXTRA_PAL), base_qid))
            return 1;
    } else {
        if (s_og_en && vp_list_has_u16(VP_QIDS_OG_NTSC, VP_ARR_LEN(VP_QIDS_OG_NTSC), base_qid))
            return 1;
        if (vp_list_has_u16(VP_QIDS_59K_NTSC, VP_ARR_LEN(VP_QIDS_59K_NTSC), base_qid))
            return 1;
        if (s_alli_en && vp_list_has_u16(VP_QIDS_ALLI_NTSC, VP_ARR_LEN(VP_QIDS_ALLI_NTSC), base_qid))
            return 1;
        if (vp_list_has_u16(VP_QIDS_EXTRA_NTSC, VP_ARR_LEN(VP_QIDS_EXTRA_NTSC), base_qid))
            return 1;
    }
    return 0;
}

static int vp_is_boosted_enc_mode(uint32_t enc_mode) {
    return (enc_mode >= VP_ENC_MODE_FIRST &&
            enc_mode < VP_ENC_MODE_FIRST + VP_ENC_MODE_COUNT) ? 1 : 0;
}

static int vp_is_boosted_rec_mode(uint32_t rec_mode) {
    return (rec_mode >= 0x02ABu && rec_mode <= 0x02AEu) ? 1 : 0;
}

/* ========================= Stock Hardware/Mode Safety Guards (0x0646287E..0x06462968) ========================= */

/* Faithfully enforces ALL 6 pre-whitelist stock hardware/mode guards in 03_program @ 0x06462892..0x06462960
 * plus the HDMI RAW whitelist gate @ 0x06462962 by invoking the exact stock helper routines.
 * Returns 1 ONLY when stock control flow would reach the normal NTSC/PAL whitelist lookup. */
static int vp_passes_stock_hw_guards(uint32_t qid) {
    uint16_t q16 = (uint16_t)qid;
    const uint32_t *desc = ((vp_qid_desc_fn)(uintptr_t)VP_FN_QID_DESC)(qid & 0x7FFFu);
    if (!desc)
        return 0;

    uint8_t rec_dial = vp_rd8(VP_ADDR_REC_DIAL_MODE);

    /* Guard 1 (0x06462892..0x064628AC): 10-bit mode (desc[+0x24]==1) excluded in mode-7 */
    if (desc[9] == 1u) {
        if (((vp_u8_pred_fn)(uintptr_t)VP_FN_GUARD_MODE_A)(rec_dial) != 0 &&
            vp_rd8(VP_ADDR_GUARD_MODE7) == 7u)
            return 0;
    }

    /* Guard 2 (0x064628AE..0x064628D0): 4K/C4K/4K-A (res_cls 5/6/8) without cap excluded in mode-7 */
    if (((vp_u16_pred_fn)(uintptr_t)VP_FN_IS_HIRES_QID)(q16) != 0 &&
        ((vp_void_pred_fn)(uintptr_t)VP_FN_HAS_HIGH_CAP)() == 0 &&
        ((vp_u8_pred_fn)(uintptr_t)VP_FN_GUARD_MODE_A)(rec_dial) != 0 &&
        vp_rd8(VP_ADDR_GUARD_MODE7) == 7u)
        return 0;

    /* Guard 3 (0x064628D2..0x064628DF): APS-C / Ex-Tele crop lock blocks full-frame 5.4K/5.9K/6K */
    if (((vp_void_pred_fn)(uintptr_t)VP_FN_IS_CROP_LOCKED)() != 0 &&
        ((vp_u16_pred_fn)(uintptr_t)VP_FN_IS_5K_6K_QID)(q16) != 0)
        return 0;

    /* Guard 4 (0x064628E0..0x06462908): Special mode (0x08CC0DCC==1) blocks restricted QIDs */
    if (((vp_void_pred_fn)(uintptr_t)VP_FN_IS_SPECIAL_MODE)() != 0) {
        if (qid == 0x0Du || qid == 0x0Fu || qid == 0x2Bu || qid == 0x6Bu ||
            qid == 0x6Cu || qid == 0x800Du || qid == 0x800Fu)
            return 0;
    }

    /* Guard 5 (0x0646290A..0x06462942): Live Cropping strictly restricts QIDs to {7,8,0x8007} / {0x8008,0x802C,0x8086} */
    if (((vp_u8_pred_fn)(uintptr_t)VP_FN_IS_LIVE_CROP)(rec_dial) != 0) {
        if (qid == 0x0007u || qid == 0x0008u || qid == 0x8007u) {
            /* allowed */
        } else if (qid == 0x8008u || qid == 0x802Cu || qid == 0x8086u) {
            if (((vp_u8_pred_fn)(uintptr_t)VP_FN_LIVE_CROP_SUB)(vp_rd8(VP_ADDR_LIVE_CROP_TYPE)) == 0)
                return 0;
        } else {
            return 0;
        }
    }

    /* Guard 6 (0x06462944..0x06462960): VFR / S&Q blocks 0x00F9..0x00FD and (crop_locked && FHD res_cls==4) */
    if (((vp_void_pred_fn)(uintptr_t)VP_FN_IS_VFR_SQ)() != 0) {
        if (((vp_u16_pred_fn)(uintptr_t)VP_FN_IS_VFR_BANNED_QID)(q16) != 0)
            return 0;
        if (((vp_void_pred_fn)(uintptr_t)VP_FN_IS_CROP_LOCKED)() != 0 && desc[2] == 4u)
            return 0;
    }

    /* Post-guard HDMI RAW gate (0x06462962..0x06462968): HDMI RAW allows ONLY stock RAW whitelists */
    if (vp_rd8(VP_ADDR_HDMI_RAW_EN) == 1u)
        return 0;

    return 1;
}

/* ========================= Anchor Verification, Prefill & Data-Table Patches ========================= */

static int vp_write_u32_verified(uint32_t va, uint32_t val, int sync_icache) {
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)va;
    *p = val;
    s5_dmb_sy();
    if (s_api && s_api->dcache_clean_inv)
        s_api->dcache_clean_inv(va, 4u);
    if (sync_icache && s_api && s_api->icache_sync_smp)
        s_api->icache_sync_smp(va & ~3u, 8u);
    return (*p == val) ? 1 : 0;
}

static int vp_verify_core_anchors(void) {
    uint32_t n = VP_ARR_LEN(k_core_anchors);
    uint8_t ok = 0u;

    for (uint32_t i = 0u; i < n; ++i) {
        if (s5_mmio_rd16(k_core_anchors[i].addr) == k_core_anchors[i].expected)
            ok++;
    }
    s_anchors_ok = ok;

    /* Aggregate validation: ALL 11 core anchors + ALL 13 0x067E6DD8 format entries + ALL 6 VBV2 slots
     * MUST validate before ANY prefill, hook install, or RAM write occurs. */
    int fmt_valid = 1;
    uint32_t fmt_n = VP_ARR_LEN(k_fmt_tbl);
    for (uint32_t i = 0u; i < fmt_n; ++i) {
        uint32_t cur = s5_mmio_rd32(k_fmt_tbl[i].addr);
        if (cur != k_fmt_tbl[i].stock_val && cur != k_fmt_tbl[i].unlock_val) {
            fmt_valid = 0;
            break;
        }
    }

    int vbv_valid = 1;
    for (uint32_t i = 0u; i < VP_ENC_MODE_COUNT; ++i) {
        uint32_t cur = s5_mmio_rd32(VP_S74C_VBV2_ADDR[i]);
        if (cur < VP_S74C_VBV2_STOCK || cur > VP_S74C_VBV2_MAX_SAFE) {
            vbv_valid = 0;
            break;
        }
    }

    s_core_valid = (ok == (uint8_t)n && fmt_valid && vbv_valid) ? 1u : 0u;
    if (!s_core_valid)
        s_init_err = VP_INIT_ERR_ANCHOR;
    return (int)s_core_valid;
}

static uint32_t vp_persist_crc(const VpPersistTables *tbl) {
    const uint8_t *p = (const uint8_t *)&tbl->prof_ready[0];
    uint32_t len = (uint32_t)(sizeof(VpPersistTables) - offsetof(VpPersistTables, prof_ready));
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < len; ++i) {
        crc ^= (uint32_t)p[i];
        for (uint32_t b = 0u; b < 8u; ++b)
            crc = (crc >> 1u) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static int vp_persist_is_valid(const VpPersistTables *tbl) {
    if (tbl->magic != VP_PERSIST_TBL_MAGIC ||
        tbl->version != VP_PERSIST_TBL_VERSION ||
        tbl->cfg_sig != VP_PERSIST_CFG_SIG)
        return 0;
    for (uint32_t i = 0u; i < VP_IMMUTABLE_SLOTS; ++i) {
        if (tbl->prof_ready[i] != 1u || tbl->rc12_ready[i] != 1u)
            return 0;
    }
    return (vp_persist_crc(tbl) == tbl->crc32) ? 1 : 0;
}

/* Prefill ALL 12 immutable profile & rc12 slots ONCE into Core-owned persistent RAM (0x07201000)
 * during s5_plugin_init() (before hooks install).
 *   - Eliminates lazy runtime population & lock-timeout tear across consecutive rcp_prof() calls
 *     in stock 0x06547C48 / 0x06547F5C (which uses call #2 w[18] as divisor).
 *   - Survives s5_plugin_unload() arena zeroing (s5_plugin_mgr.c:562) & hot-reload with ZERO bytes
 *     rewritten once valid, protecting post-return pointers held in stock 0x06547C56..0x06547C8C. */
static int vp_prefill_immutable_tables(void) {
    VpPersistTables *tbl = (VpPersistTables *)(uintptr_t)VP_PERSIST_TBL_VA;
    if (vp_persist_is_valid(tbl))
        return 1;

    /* Mark invalid while populating on cold boot so no partial table can ever be observed */
    tbl->magic = 0u;
    s5_dmb_sy();
    for (uint32_t i = 0u; i < VP_IMMUTABLE_SLOTS; ++i) {
        tbl->prof_ready[i] = 0u;
        tbl->rc12_ready[i] = 0u;
    }
    for (uint32_t i = 0u; i < 6u; ++i)
        tbl->reserved[i] = 0u;

    orig_rcp_prof_fn stock_prof_fn = (orig_rcp_prof_fn)(uintptr_t)(VA_VP_RCP_PROF | 1u);
    orig_rcp_rc12_fn stock_rc12_fn = (orig_rcp_rc12_fn)(uintptr_t)(VA_VP_RCP_RC12 | 1u);

    for (uint32_t m = 0u; m < VP_ENC_MODE_COUNT; ++m) {
        uint32_t enc_mode = VP_ENC_MODE_FIRST + m;
        const uint32_t *stock_p = stock_prof_fn(enc_mode);
        const uint32_t *stock_r = stock_rc12_fn(enc_mode);
        if (!stock_p || !stock_r)
            return 0;

        for (uint32_t lvl = 0u; lvl < VP_BOOST_LEVELS; ++lvl) {
            uint32_t slot = m * VP_BOOST_LEVELS + lvl;
            uint32_t eff_mbps = vp_clamp_enc_mbps(enc_mode, VP_BITRATE_MBPS[lvl + 1u]);
            uint32_t *out_p = tbl->prof_tbl[slot];
            uint32_t *out_r = tbl->rc12_tbl[slot];

            for (uint32_t i = 0u; i < 29u; ++i)
                out_p[i] = stock_p[i];
            for (uint32_t i = 29u; i < 32u; ++i)
                out_p[i] = 0u;

            if (eff_mbps > 200u) {
                /* Only boost modes strictly below 91 MiB DDR redline (0x1054..0x1057). */
                uint32_t eff_bps = eff_mbps * 1000000u;
                out_p[6]  = eff_bps;
                out_p[7]  = eff_bps;
                out_p[18] = eff_bps;
                out_p[17] = 0u;
                out_r[0]  = vp_scale_from_200m(stock_r[0], eff_mbps);
                out_r[1]  = vp_scale_from_200m(stock_r[1], eff_mbps);
                out_r[2]  = stock_r[2];
                out_r[3]  = 0u;
            } else {
                /* 0x1058/0x1059 (5.9K 24p/23.98p, stock w[0] == 91 MiB): keep 100% stock untouched! */
                out_r[0]  = stock_r[0];
                out_r[1]  = stock_r[1];
                out_r[2]  = stock_r[2];
                out_r[3]  = 0u;
            }
            for (uint32_t i = 4u; i < 16u; ++i)
                out_r[i] = 0u;

            tbl->prof_ready[slot] = 1u;
            tbl->rc12_ready[slot] = 1u;
        }
    }

    tbl->version = VP_PERSIST_TBL_VERSION;
    tbl->cfg_sig = VP_PERSIST_CFG_SIG;
    tbl->crc32   = vp_persist_crc(tbl);
    s5_dmb_sy();
    tbl->magic   = VP_PERSIST_TBL_MAGIC;
    s5_dmb_sy();
    if (s_api && s_api->dcache_clean)
        s_api->dcache_clean(VP_PERSIST_TBL_VA, (uint32_t)sizeof(VpPersistTables));
    s5_dmb_sy();
    return 1;
}

static void vp_sync_fmt_table(int force_stock) {
    if (!s_core_valid)
        return;
    if (force_stock < 2 && vp_is_recording())
        return;

    uint32_t n = VP_ARR_LEN(k_fmt_tbl);
    for (uint32_t i = 0u; i < n; ++i) {
        uint32_t cur = s5_mmio_rd32(k_fmt_tbl[i].addr);
        if (cur != k_fmt_tbl[i].stock_val && cur != k_fmt_tbl[i].unlock_val)
            return;
    }

    int active = (!force_stock && vp_is_active()) ? 1 : 0;
    uint8_t unlocked = 0u;
    for (uint32_t i = 0u; i < n; ++i) {
        int want_unlock = active && (!k_fmt_tbl[i].is_alli || s_alli_en);
        uint32_t target = want_unlock ? k_fmt_tbl[i].unlock_val : k_fmt_tbl[i].stock_val;
        uint32_t cur = s5_mmio_rd32(k_fmt_tbl[i].addr);
        if (cur == target || vp_write_u32_verified(k_fmt_tbl[i].addr, target, 1)) {
            if (want_unlock)
                unlocked++;
        }
    }
    s_fmt_applied = unlocked;
}

/* force_teardown=1 allows unconditional stock restore on dram_sleep/hot-unload. */
static uint32_t vp_sync_s74c_vbv2_one(uint32_t enc_mode, uint32_t eff_mbps, int boosted, int force_teardown) {
    if (!s_core_valid || !vp_is_boosted_enc_mode(enc_mode))
        return 0u;
    uint32_t va = VP_S74C_VBV2_ADDR[enc_mode - VP_ENC_MODE_FIRST];
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)va;
    uint32_t cur = *p;
    if (!force_teardown && vp_is_recording())
        return cur;
    if (cur < VP_S74C_VBV2_STOCK || cur > VP_S74C_VBV2_MAX_SAFE)
        return cur;

    /* 91 MiB redline: whenever eff_mbps <= 200u (including 0x1058/0x1059 even under 250M/265M),
     * VBV2 MUST remain 100% stock 182400 (NEVER raised to 195400)! */
    uint32_t want = (boosted && eff_mbps > 200u)
                    ? (eff_mbps * VP_S74C_VBV2_KIB_PER_MBPS)
                    : VP_S74C_VBV2_STOCK;
    if (want < VP_S74C_VBV2_STOCK || want > VP_S74C_VBV2_MAX_SAFE)
        want = VP_S74C_VBV2_STOCK;
    if (cur == want)
        return cur;

    if (vp_spin_lock(&s_vp_lock, 4096u)) {
        cur = *p;
        if ((force_teardown || !vp_is_recording()) &&
            cur >= VP_S74C_VBV2_STOCK && cur <= VP_S74C_VBV2_MAX_SAFE && cur != want) {
            *p = want;
            __asm__ volatile("dmb ish" ::: "memory");
            if (s_api && s_api->dcache_clean_inv)
                s_api->dcache_clean_inv(va, 4u);
            cur = want;
        }
        vp_spin_unlock(&s_vp_lock);
    }
    return cur;
}

/* force_stock: 0 = sync to active tier, 1 = restore stock (standby), 2 = unconditional teardown restore */
static void vp_sync_s74c_vbv2_all(int force_stock) {
    if (!s_core_valid)
        return;
    int force_teardown = (force_stock >= 2) ? 1 : 0;
    if (!force_teardown && vp_is_recording())
        return;
    uint32_t b_idx = force_stock ? (uint32_t)VP_BR_200M : vp_eff_br_idx();
    int boosted = (b_idx != (uint32_t)VP_BR_200M) ? 1 : 0;
    uint32_t mbps = VP_BITRATE_MBPS[b_idx];
    for (uint32_t i = 0u; i < VP_ENC_MODE_COUNT; ++i) {
        uint32_t mode = VP_ENC_MODE_FIRST + i;
        uint32_t eff = boosted ? vp_clamp_enc_mbps(mode, mbps) : 200u;
        (void)vp_sync_s74c_vbv2_one(mode, eff, boosted, force_teardown);
    }
}

/* ========================= Menu Append & Instant Live UI Table Sync ========================= */

static uint16_t vp_entry_vis(uint16_t qid, int vis_evaluated, int crop_en, int can_crop) {
    if (!vis_evaluated)
        return 0x0101u;
    if (!vp_passes_stock_hw_guards(qid))
        return 0x0102u;
    int is_hi = ((qid & 0x8000u) != 0u) ? 1 : 0;
    if (crop_en && can_crop)
        return is_hi ? 0x0104u : 0x0102u;
    return is_hi ? 0x0102u : 0x0104u;
}

static void vp_menu_append_qid_pair(uint16_t *buf, uint32_t *io_count, uint16_t qid,
                                    int vis_evaluated, int crop_en) {
    uint32_t cnt = *io_count;
    int exists_lo = 0, exists_hi = 0;

    for (uint32_t i = 0u; i < cnt; ++i) {
        uint16_t cur = buf[i * 4u];
        if (cur == qid) exists_lo = 1;
        if (cur == (uint16_t)(qid | 0x8000u)) exists_hi = 1;
    }

    int can_crop = ((vp_qid_supports_crop_fn)(uintptr_t)VP_FN_QID_SUPPORTS_CROP)(qid);

    /* Reserve both entries of a crop-capable pair atomically so a pair is never truncated */
    uint32_t need = (exists_lo ? 0u : 1u) + ((can_crop && !exists_hi) ? 1u : 0u);
    if (need == 0u || cnt + need > VP_MENU_BUF_MAX_ENTRIES)
        return;

    if (!exists_lo) {
        uint16_t *e = &buf[cnt * 4u];
        e[0] = qid;
        e[1] = vp_entry_vis(qid, vis_evaluated, crop_en, can_crop);
        e[2] = 0u;
        e[3] = 0u;
        cnt++;
    }

    if (can_crop && !exists_hi) {
        uint16_t q_hi = (uint16_t)(qid | 0x8000u);
        uint16_t *e = &buf[cnt * 4u];
        e[0] = q_hi;
        e[1] = vp_entry_vis(q_hi, vis_evaluated, crop_en, can_crop);
        e[2] = 0u;
        e[3] = 0u;
        cnt++;
    }
    *io_count = cnt;
}

static void vp_menu_append_group(uint16_t *buf, uint32_t *io_count,
                                 const uint16_t *qids, uint32_t n,
                                 int vis_evaluated, int crop_en) {
    for (uint32_t i = 0u; i < n; ++i)
        vp_menu_append_qid_pair(buf, io_count, qids[i], vis_evaluated, crop_en);
}

/* ---- Stock-style ordering: resolution, then frame rate, then bitrate, all descending ----
 * The stock NTSC/PAL MOV lists are ordered C4K -> 4K -> FHD, each by fps (59.94 > 50 > 29.97 > 25 >
 * 23.98) then bitrate. Unlocked modes are merged into that order instead of being appended at the
 * bottom: 6K OG > 5.9K > 5.4K OG > C4K > 4K > 4K-A (anamorphic) > FHD. Stable, so stock entries keep
 * their exact relative order and every (qid, qid|0x8000) crop pair stays adjacent. */
static uint16_t s_menu_keys[VP_MENU_BUF_MAX_ENTRIES];

static int vp_is_unlocked_qid(uint16_t q) {
    q = (uint16_t)(q & 0x7FFFu);
    return (vp_list_has_u16(VP_QIDS_OG_NTSC,    VP_ARR_LEN(VP_QIDS_OG_NTSC),    q) ||
            vp_list_has_u16(VP_QIDS_59K_NTSC,   VP_ARR_LEN(VP_QIDS_59K_NTSC),   q) ||
            vp_list_has_u16(VP_QIDS_59K_PAL,    VP_ARR_LEN(VP_QIDS_59K_PAL),    q) ||
            vp_list_has_u16(VP_QIDS_ALLI_NTSC,  VP_ARR_LEN(VP_QIDS_ALLI_NTSC),  q) ||
            vp_list_has_u16(VP_QIDS_EXTRA_NTSC, VP_ARR_LEN(VP_QIDS_EXTRA_NTSC), q) ||
            vp_list_has_u16(VP_QIDS_EXTRA_PAL,  VP_ARR_LEN(VP_QIDS_EXTRA_PAL),  q)) ? 1 : 0;
}

static uint16_t vp_menu_sort_key(uint16_t qid) {
    uint16_t q = (uint16_t)(qid & 0x7FFFu);
    const uint32_t *d = ((vp_qid_desc_fn)(uintptr_t)VP_FN_QID_DESC)(q);
    if (!d || d[0] != q)
        return 0xFFFFu;
    uint32_t res, fps, br = d[5];
    switch (d[2]) {               /* row[+0x08] resolution class */
    case 0x0Au: res = (q == 0x00EDu || q == 0x00EEu) ? 0u : 1u; break; /* 6K OG 5952 / 5.9K 5888 */
    case 0x0Bu: res = 2u; break;  /* 5.4K OG */
    case 6u:    res = 3u; break;  /* C4K */
    case 5u:    res = 4u; break;  /* 4K UHD */
    case 8u:    res = 5u; break;  /* 4K-A anamorphic */
    case 4u:    res = 6u; break;  /* FHD */
    default:    res = 7u; break;
    }
    switch (d[3]) {               /* row[+0x0C] frame-rate code */
    case 7u: fps = 0u; break;     /* 59.94p */
    case 6u: fps = 1u; break;     /* 50.00p */
    case 3u: fps = 2u; break;     /* 29.97p */
    case 2u: fps = 3u; break;     /* 25.00p */
    case 1u: fps = 4u; break;     /* 24.00p */
    case 0u: fps = 5u; break;     /* 23.98p */
    default: fps = 6u; break;
    }
    if (br > 0x1FFu) br = 0x1FFu;
    return (uint16_t)((res << 12) | (fps << 9) | (0x1FFu - br));
}

/* Drop every unlocked entry in place; what remains is the pure stock list in stock order. */
static void vp_menu_strip_unlocked(uint16_t *buf, uint32_t *io_count) {
    uint32_t w = 0u;
    for (uint32_t r = 0u; r < *io_count; ++r) {
        if (vp_is_unlocked_qid(buf[r * 4u]))
            continue;
        if (w != r) {
            buf[w * 4u + 0u] = buf[r * 4u + 0u];
            buf[w * 4u + 1u] = buf[r * 4u + 1u];
            buf[w * 4u + 2u] = buf[r * 4u + 2u];
            buf[w * 4u + 3u] = buf[r * 4u + 3u];
        }
        w++;
    }
    *io_count = w;
}

/* Stable insertion sort of the 8-byte entries by vp_menu_sort_key() (n <= 92, keys cached). */
static void vp_menu_sort(uint16_t *buf, uint32_t cnt) {
    if (cnt > VP_MENU_BUF_MAX_ENTRIES)
        return;
    for (uint32_t i = 0u; i < cnt; ++i)
        s_menu_keys[i] = vp_menu_sort_key(buf[i * 4u]);
    for (uint32_t i = 1u; i < cnt; ++i) {
        uint16_t k = s_menu_keys[i];
        uint16_t e0 = buf[i * 4u], e1 = buf[i * 4u + 1u], e2 = buf[i * 4u + 2u], e3 = buf[i * 4u + 3u];
        uint32_t j = i;
        while (j > 0u && s_menu_keys[j - 1u] > k) {
            s_menu_keys[j] = s_menu_keys[j - 1u];
            buf[j * 4u + 0u] = buf[(j - 1u) * 4u + 0u];
            buf[j * 4u + 1u] = buf[(j - 1u) * 4u + 1u];
            buf[j * 4u + 2u] = buf[(j - 1u) * 4u + 2u];
            buf[j * 4u + 3u] = buf[(j - 1u) * 4u + 3u];
            j--;
        }
        s_menu_keys[j] = k;
        buf[j * 4u] = e0; buf[j * 4u + 1u] = e1; buf[j * 4u + 2u] = e2; buf[j * 4u + 3u] = e3;
    }
}

static void vp_menu_append_all(uint16_t *buf, uint32_t *io_count, int is_pal,
                               int vis_evaluated, int crop_en) {
    if (!is_pal) {
        if (s_og_en)
            vp_menu_append_group(buf, io_count, VP_QIDS_OG_NTSC, VP_ARR_LEN(VP_QIDS_OG_NTSC),
                                 vis_evaluated, crop_en);
        vp_menu_append_group(buf, io_count, VP_QIDS_59K_NTSC, VP_ARR_LEN(VP_QIDS_59K_NTSC),
                             vis_evaluated, crop_en);
        if (s_alli_en)
            vp_menu_append_group(buf, io_count, VP_QIDS_ALLI_NTSC, VP_ARR_LEN(VP_QIDS_ALLI_NTSC),
                                 vis_evaluated, crop_en);
        vp_menu_append_group(buf, io_count, VP_QIDS_EXTRA_NTSC, VP_ARR_LEN(VP_QIDS_EXTRA_NTSC),
                             vis_evaluated, crop_en);
    } else {
        vp_menu_append_group(buf, io_count, VP_QIDS_59K_PAL, VP_ARR_LEN(VP_QIDS_59K_PAL),
                             vis_evaluated, crop_en);
        vp_menu_append_group(buf, io_count, VP_QIDS_EXTRA_PAL, VP_ARR_LEN(VP_QIDS_EXTRA_PAL),
                             vis_evaluated, crop_en);
    }
    vp_menu_sort(buf, *io_count);
}

/* Verifies whether live 0x08A6836C currently holds exact stock NTSC MOV (34) or PAL MOV (22) prefix.
 * Returns VP_LIVE_SKIP if MP4, AVCHD, uninitialized, or unrecognized — zero risk of MP4 corruption! */
static int vp_live_matches_tpl(const volatile uint16_t *live, const volatile uint16_t *tpl, uint32_t n) {
    uint32_t k = 0u;
    for (uint32_t i = 0u; i < VP_MENU_BUF_MAX_ENTRIES; ++i) {
        uint16_t q = live[i * 4u];
        if (q == 0xFFFFu)
            return (k == n) ? 1 : 0;
        if (vp_is_unlocked_qid(q))
            continue;              /* our own entry (merged anywhere into the list) */
        if (k >= n || q != tpl[k * 4u])
            return 0;
        k++;
    }
    return 0;
}

/* Live 0x08A6836C must hold exactly the stock NTSC MOV (34) or PAL MOV (22) entries in stock order,
 * optionally interleaved with our unlocked entries. Returns VP_LIVE_SKIP for MP4, AVCHD,
 * uninitialized, or unrecognized tables — zero risk of MP4 corruption! */
static uint8_t vp_detect_live_menu_kind(void) {
    const volatile uint16_t *live = (const volatile uint16_t *)(uintptr_t)VP_ADDR_LIVE_UI_MENU;
    const volatile uint16_t *ntsc = (const volatile uint16_t *)(uintptr_t)VP_ADDR_DRAM_NTSC_MOV_TPL;
    const volatile uint16_t *pal  = (const volatile uint16_t *)(uintptr_t)VP_ADDR_DRAM_PAL_MOV_TPL;

    if (ntsc[0] == 0x0092u && ntsc[28u * 4u] == 0x00CEu && ntsc[33u * 4u] == 0x80D2u &&
        ntsc[34u * 4u] == 0xFFFFu && vp_live_matches_tpl(live, ntsc, VP_NTSC_STOCK_CNT))
        return VP_LIVE_NTSC;
    if (pal[0] == 0x0093u && pal[21u * 4u] == 0x80CFu &&
        pal[22u * 4u] == 0xFFFFu && vp_live_matches_tpl(live, pal, VP_PAL_STOCK_CNT))
        return VP_LIVE_PAL;
    return VP_LIVE_SKIP;
}

static void vp_sync_live_menu(int force_stock) {
    if (!s_core_valid)
        return;
    if (force_stock < 2 && vp_is_recording())
        return;

    uint8_t kind = vp_detect_live_menu_kind();
    s_live_kind = kind;
    if (kind == VP_LIVE_SKIP) {
        s_live_entries = 0u;
        return;
    }

    if (!vp_spin_lock(&s_vp_lock, 4096u))
        return;

    /* Re-verify prefix under lock */
    kind = vp_detect_live_menu_kind();
    if (kind == VP_LIVE_SKIP) {
        vp_spin_unlock(&s_vp_lock);
        s_live_kind = VP_LIVE_SKIP;
        s_live_entries = 0u;
        return;
    }

    uint16_t *live = (uint16_t *)(uintptr_t)VP_ADDR_LIVE_UI_MENU;
    uint32_t stock_cnt = (kind == VP_LIVE_NTSC) ? VP_NTSC_STOCK_CNT : VP_PAL_STOCK_CNT;
    int is_pal = (kind == VP_LIVE_PAL) ? 1 : 0;

    /* Find existing length before our update so removed tail slots are cleanly zeroed */
    uint32_t old_cnt = stock_cnt;
    while (old_cnt < VP_MENU_BUF_MAX_ENTRIES && live[old_cnt * 4u] != 0xFFFFu)
        old_cnt++;

    uint32_t cnt = old_cnt;
    vp_menu_strip_unlocked(live, &cnt);   /* -> exact stock list in stock order */
    if (cnt != stock_cnt) {
        vp_spin_unlock(&s_vp_lock);
        return;
    }
    int active = (!force_stock && vp_is_active()) ? 1 : 0;
    if (active) {
        /* Guard against writing NTSC entries into a PAL table or vice versa */
        int sys_pal = (vp_rd8(VP_ADDR_SYS_FREQ_PAL) == 1u) ? 1 : 0;
        if (sys_pal == is_pal) {
            int vis_eval = ((live[1] & 0xFFu) != 0x01u) ? 1 : 0;
            int crop_en  = (vp_rd8(VP_ADDR_CROP_MODE_0646) == 1u) ? 1 : 0;
            vp_menu_append_all(live, &cnt, is_pal, vis_eval, crop_en);
        }
    }

    /* Write 0xFFFF terminator at [cnt] and zero any shrunk tail slots strictly within 92-entry cap */
    uint16_t *end = &live[cnt * 4u];
    end[0] = 0xFFFFu; end[1] = 0u; end[2] = 0u; end[3] = 0u;
    for (uint32_t i = cnt + 1u; i <= old_cnt && i <= VP_MENU_BUF_MAX_ENTRIES; ++i) {
        uint16_t *z = &live[i * 4u];
        z[0] = 0u; z[1] = 0u; z[2] = 0u; z[3] = 0u;
    }

    s5_dmb_sy();
    if (s_api && s_api->dcache_clean_inv)
        s_api->dcache_clean_inv(VP_ADDR_LIVE_UI_MENU, (VP_MENU_BUF_MAX_ENTRIES + 1u) * 8u);

    vp_spin_unlock(&s_vp_lock);
    s_live_kind = kind;
    s_live_entries = (uint8_t)cnt;
}

static void vp_restore_rec_max_sec(void) {
    if (!s_rec_max_upgraded)
        return;
    volatile uint32_t *max_sec = (volatile uint32_t *)(uintptr_t)VP_ADDR_REC_MAX_SEC_STATE;
    if (*max_sec == 0x00057E3Fu)
        *max_sec = 0x707u;
    s_rec_max_upgraded = 0u;
    s5_dmb_sy();
}

/* ========================= 6K Open Gate Oversampled Output Size (RAM-only, zero hooks) =========================
 *
 * Patch data adapted from rileydeacon/s5-unlocker v2.1 (MIT License, Copyright (c) Riley Deacon),
 * re-verified value-for-value against MC801 V2.90 03/05/07 (docs/VPATCH_OPENGATE_PITFALLS.md §五).
 *
 * The sensor keeps the stock 6K Open Gate readout (QID 0x00ED, 6064x4040 12-bit, same ~31 ms rolling
 * shutter); only the resizer output size changes. Sites (all outside S5_PROTECTED_RANGES and every other
 * v_patch site):
 *   - 2 encoder descriptors 0x06A08A64 (24.00p) / 0x06A08AD8 (23.98p): width/height, height/32,
 *     macroblocks/2, and (lower-only) bitrate w[6]/w[7]/w[18];
 *   - 2 dual-core HEVC tile layouts 0x06A10BD4 / 0x06A10D54 (left/right tile widths, full size);
 *   - 3 MOVW width/height immediates (0x0656E0F0 stage3 r0, 0x066DF88A stage4 r1, 0x077C20BE VCL r0);
 *   - the UTF-16 6K OG menu label 0x074DBE96 ("5952x3968(3:2),23.98p", 21 chars).
 * Every switch first checks that ALL sites still hold the values of the currently applied state (stock on
 * first use); one mismatch aborts with zero writes. Never written while recording. 6K/OFF/unload/power-off
 * writes the stock values back. Bitrate is only ever LOWERED (VPATCH_OPENGATE_PITFALLS red line: never
 * raise 6K w[6]/w[7]/w[18], never touch w[17]/rc12).
 */
#define VP_OG_DESC24                 0x06A08A64u
#define VP_OG_DESC2398               0x06A08AD8u
#define VP_OG_DESC_SPAN              (2u * 0x74u)
#define VP_OG_TILE1                  0x06A10BD4u
#define VP_OG_TILE2                  0x06A10D54u
#define VP_OG_TILE_SPAN              (VP_OG_TILE2 + 0x170u - VP_OG_TILE1)
#define VP_OG_MOVW_S3                0x0656E0F0u /* movw r0,#5952 ; movw r0,#3968 */
#define VP_OG_MOVW_S4                0x066DF88Au /* movw r1,#5952 ; movw r1,#3968 */
#define VP_OG_MOVW_VCL               0x077C20BEu /* movw r0,#5952 ; movw r0,#3968 */
#define VP_OG_LABEL                  0x074DBE96u
#define VP_OG_LABEL_CHARS            21u

#define VP_OG_SIZE_COUNT             5u
#define VP_OG_BR_COUNT               4u

#define VP_OG_OK                     0u
#define VP_OG_MISMATCH               1u
#define VP_OG_DEFERRED               2u

/* { width, height, left tile width, right tile width } */
static const uint16_t VP_OG_RES[VP_OG_SIZE_COUNT][4] = {
    { 5952u, 3968u, 3072u, 2880u }, /* 6K (stock) */
    { 4608u, 3072u, 2304u, 2304u }, /* 4.6K */
    { 4224u, 2816u, 2176u, 2048u }, /* 4.2K */
    { 3840u, 2560u, 1920u, 1920u }, /* 3.84K */
    { 2880u, 1920u, 1536u, 1344u }, /* 2.88K */
};
/* { w[6] target, w[7] peak, w[18] soft cap } — stock first, lower-only */
static const uint32_t VP_OG_BPS[VP_OG_BR_COUNT][3] = {
    { 200000000u, 200000000u, 192000000u },
    { 150000000u, 150000000u, 144000000u },
    { 100000000u, 100000000u,  96000000u },
    {  72000000u,  72000000u,  69120000u },
};
static const uint8_t VP_OG_BR_MBPS[VP_OG_BR_COUNT] = { 200u, 150u, 100u, 72u };
static const char *const VP_OG_SIZE_LABELS[VP_OG_SIZE_COUNT] = {
    "6K (原厂)", "4.6K", "4.2K", "3.84K", "2.88K",
};
static const char *const VP_OG_BR_LABELS[VP_OG_BR_COUNT] = {
    "200M (原厂)", "150M", "100M", "72M",
};

enum {
    OGF_FW = 0, OGF_FH, OGF_H32, OGF_MBS, OGF_F00, OGF_F44, OGF_QH, OGF_W0, OGF_W1,
    OGF_BRT, OGF_BRM, OGF_BRA,
    OGF_MW0_R0, OGF_MW1_R0, OGF_MH0_R0, OGF_MH1_R0,
    OGF_MW0_R1, OGF_MW1_R1, OGF_MH0_R1, OGF_MH1_R1,
};

typedef struct {
    uint32_t va;
    uint8_t  field;
    uint8_t  is16;
    uint8_t  is_code;
    uint8_t  pad;
} VpOgSite;

#define OG_DESC(b) \
    { (b) + 0x18u, OGF_BRT, 0u, 0u, 0u }, { (b) + 0x1Cu, OGF_BRM, 0u, 0u, 0u }, \
    { (b) + 0x20u, OGF_FW,  0u, 0u, 0u }, { (b) + 0x24u, OGF_FH,  0u, 0u, 0u }, \
    { (b) + 0x48u, OGF_BRA, 0u, 0u, 0u }, { (b) + 0x54u, OGF_H32, 0u, 0u, 0u }, \
    { (b) + 0x5Cu, OGF_H32, 0u, 0u, 0u }, { (b) + 0x60u, OGF_MBS, 0u, 0u, 0u }
#define OG_TILE(b) \
    { (b) + 0x000u, OGF_F00, 0u, 0u, 0u }, { (b) + 0x044u, OGF_F44, 0u, 0u, 0u }, \
    { (b) + 0x048u, OGF_QH,  0u, 0u, 0u }, { (b) + 0x0D8u, OGF_W0,  0u, 0u, 0u }, \
    { (b) + 0x0DCu, OGF_FH,  0u, 0u, 0u }, { (b) + 0x0E0u, OGF_FW,  0u, 0u, 0u }, \
    { (b) + 0x0E4u, OGF_FH,  0u, 0u, 0u }, { (b) + 0x0F8u, OGF_W0,  0u, 0u, 0u }, \
    { (b) + 0x100u, OGF_W1,  0u, 0u, 0u }, { (b) + 0x104u, OGF_FH,  0u, 0u, 0u }, \
    { (b) + 0x108u, OGF_FW,  0u, 0u, 0u }, { (b) + 0x10Cu, OGF_FH,  0u, 0u, 0u }, \
    { (b) + 0x160u, OGF_W0,  0u, 0u, 0u }, { (b) + 0x164u, OGF_FH,  0u, 0u, 0u }, \
    { (b) + 0x168u, OGF_W1,  0u, 0u, 0u }, { (b) + 0x16Cu, OGF_FH,  0u, 0u, 0u }
#define OG_MOVW(b, rsuf) \
    { (b) + 0u, OGF_MW0_##rsuf, 1u, 1u, 0u }, { (b) + 2u, OGF_MW1_##rsuf, 1u, 1u, 0u }, \
    { (b) + 6u, OGF_MH0_##rsuf, 1u, 1u, 0u }, { (b) + 8u, OGF_MH1_##rsuf, 1u, 1u, 0u }

static const VpOgSite k_og_sites[] = {
    OG_DESC(VP_OG_DESC24), OG_DESC(VP_OG_DESC2398),
    OG_TILE(VP_OG_TILE1),  OG_TILE(VP_OG_TILE2),
    OG_MOVW(VP_OG_MOVW_S3, R0), OG_MOVW(VP_OG_MOVW_S4, R1), OG_MOVW(VP_OG_MOVW_VCL, R0),
};
_Static_assert(sizeof(k_og_sites) / sizeof(k_og_sites[0]) == 60u, "6K OG oversample: 16 desc + 32 tile + 12 MOVW sites");

static int32_t          s_og_size          = 0;  /* UI: VP_OG_RES index (0 = stock 6K) */
static int32_t          s_og_br            = 0;  /* UI: VP_OG_BPS index (0 = stock 200M) */
static uint8_t          s_og_cur_size      = 0u; /* what firmware RAM currently holds */
static uint8_t          s_og_cur_br        = 0u;
static uint8_t          s_og_state         = VP_OG_OK;
static uint32_t         s_og_bad_va        = 0u;

static uint32_t vp_og_movw_half(uint32_t rd, uint32_t imm16, int second) {
    if (!second)
        return 0xF240u | (((imm16 >> 11) & 1u) << 10) | ((imm16 >> 12) & 0xFu);
    return (((imm16 >> 8) & 7u) << 12) | (rd << 8) | (imm16 & 0xFFu);
}

static uint32_t vp_og_value(uint32_t field, uint32_t sz, uint32_t br) {
    const uint32_t fw = VP_OG_RES[sz][0], fh = VP_OG_RES[sz][1];
    const uint32_t w0 = VP_OG_RES[sz][2], w1 = VP_OG_RES[sz][3];
    const uint32_t qh = (fh >> 5) >> 2;
    switch (field) {
    case OGF_FW:     return fw;
    case OGF_FH:     return fh;
    case OGF_H32:    return fh >> 5;
    case OGF_MBS:    return ((fw >> 4) * (fh >> 4)) >> 1;
    case OGF_F00:    return ((w0 >> 5) << 16) | 2u;
    case OGF_F44:    return (qh << 16) | qh;
    case OGF_QH:     return qh;
    case OGF_W0:     return w0;
    case OGF_W1:     return w1;
    case OGF_BRT:    return VP_OG_BPS[br][0];
    case OGF_BRM:    return VP_OG_BPS[br][1];
    case OGF_BRA:    return VP_OG_BPS[br][2];
    case OGF_MW0_R0: return vp_og_movw_half(0u, fw, 0);
    case OGF_MW1_R0: return vp_og_movw_half(0u, fw, 1);
    case OGF_MH0_R0: return vp_og_movw_half(0u, fh, 0);
    case OGF_MH1_R0: return vp_og_movw_half(0u, fh, 1);
    case OGF_MW0_R1: return vp_og_movw_half(1u, fw, 0);
    case OGF_MW1_R1: return vp_og_movw_half(1u, fw, 1);
    case OGF_MH0_R1: return vp_og_movw_half(1u, fh, 0);
    default:         return vp_og_movw_half(1u, fh, 1); /* OGF_MH1_R1 */
    }
}

/* Stock "5952x3968(3:2),23.98p"; lowered bitrate -> "3840x2560,150M,23.98p" (s5-unlocker format). */
static void vp_og_label(uint32_t sz, uint32_t br, char *out /* >= 24 B */) {
    uint32_t p = 0u;
    out[0] = '\0';
    s5_str_append_u32(out, &p, 24u, VP_OG_RES[sz][0]);
    s5_str_append_ch(out, &p, 24u, 'x');
    s5_str_append_u32(out, &p, 24u, VP_OG_RES[sz][1]);
    if (br == 0u) {
        s5_str_append(out, &p, 24u, "(3:2),23.98p");
    } else {
        s5_str_append_ch(out, &p, 24u, ',');
        s5_str_append_u32(out, &p, 24u, VP_OG_BR_MBPS[br]);
        s5_str_append(out, &p, 24u, "M,23.98p");
    }
}

static uint32_t vp_og_rd(const VpOgSite *s) {
    return s->is16 ? (uint32_t)*(const volatile uint16_t *)(uintptr_t)s->va
                   : *(const volatile uint32_t *)(uintptr_t)s->va;
}

static int vp_og_matches(uint32_t sz, uint32_t br) {
    char lbl[24];
    for (uint32_t i = 0u; i < VP_ARR_LEN(k_og_sites); ++i) {
        if (vp_og_rd(&k_og_sites[i]) != vp_og_value(k_og_sites[i].field, sz, br)) {
            s_og_bad_va = k_og_sites[i].va;
            return 0;
        }
    }
    vp_og_label(sz, br, lbl);
    const volatile uint16_t *u16 = (const volatile uint16_t *)(uintptr_t)VP_OG_LABEL;
    uint32_t end = 0u;
    for (uint32_t i = 0u; i < VP_OG_LABEL_CHARS; ++i) {
        uint16_t want = 0u;
        if (!end) {
            if (lbl[i] == '\0') end = 1u;
            else want = (uint16_t)(uint8_t)lbl[i];
        }
        if (u16[i] != want) {
            s_og_bad_va = VP_OG_LABEL + i * 2u;
            return 0;
        }
    }
    return 1;
}

static void vp_og_write(uint32_t sz, uint32_t br) {
    char lbl[24];
    /* Data first (descriptors, tiles, label), code immediates last */
    for (uint32_t pass = 0u; pass < 2u; ++pass) {
        for (uint32_t i = 0u; i < VP_ARR_LEN(k_og_sites); ++i) {
            const VpOgSite *s = &k_og_sites[i];
            if (s->is_code != pass)
                continue;
            uint32_t v = vp_og_value(s->field, sz, br);
            if (s->is16)
                *(volatile uint16_t *)(uintptr_t)s->va = (uint16_t)v;
            else
                *(volatile uint32_t *)(uintptr_t)s->va = v;
        }
        if (pass == 0u) {
            vp_og_label(sz, br, lbl);
            volatile uint16_t *u16 = (volatile uint16_t *)(uintptr_t)VP_OG_LABEL;
            uint32_t end = 0u;
            for (uint32_t i = 0u; i < VP_OG_LABEL_CHARS; ++i) {
                uint16_t v = 0u;
                if (!end) {
                    if (lbl[i] == '\0') end = 1u;
                    else v = (uint16_t)(uint8_t)lbl[i];
                }
                u16[i] = v;
            }
            s5_dmb_sy();
            if (s_api && s_api->dcache_clean_inv) {
                s_api->dcache_clean_inv(VP_OG_DESC24, VP_OG_DESC_SPAN);
                s_api->dcache_clean_inv(VP_OG_TILE1, VP_OG_TILE_SPAN);
                s_api->dcache_clean_inv(VP_OG_LABEL & ~3u, VP_OG_LABEL_CHARS * 2u + 4u);
            }
        }
    }
    s5_dmb_sy();
    if (s_api && s_api->dcache_clean_inv) {
        s_api->dcache_clean_inv(VP_OG_MOVW_S3, 12u);
        s_api->dcache_clean_inv(VP_OG_MOVW_S4 & ~3u, 12u);
        s_api->dcache_clean_inv(VP_OG_MOVW_VCL & ~3u, 12u);
    }
    if (s_api && s_api->icache_sync_smp) {
        s_api->icache_sync_smp(VP_OG_MOVW_S3, 12u);
        s_api->icache_sync_smp(VP_OG_MOVW_S4 & ~3u, 12u);
        s_api->icache_sync_smp(VP_OG_MOVW_VCL & ~3u, 12u);
    }
}

static uint32_t vp_og_clamp(int32_t v, uint32_t n) {
    return (v > 0 && (uint32_t)v < n) ? (uint32_t)v : 0u;
}

/* force_stock != 0: write stock back (OFF / unload / power-off). Never writes while recording. */
static void vp_og_sync(int force_stock) {
    uint32_t want_sz = 0u, want_br = 0u;
    if (!force_stock && vp_is_active() && s_og_en) {
        want_sz = vp_og_clamp(s_og_size, VP_OG_SIZE_COUNT);
        want_br = vp_og_clamp(s_og_br, VP_OG_BR_COUNT);
    }
    if (want_sz == s_og_cur_size && want_br == s_og_cur_br) {
        s_og_state = VP_OG_OK;
        return;
    }
    if (vp_is_recording()) {
        s_og_state = VP_OG_DEFERRED;
        return;
    }
    if (!vp_og_matches(s_og_cur_size, s_og_cur_br)) {
        s_og_state = VP_OG_MISMATCH;
        return;
    }
    vp_og_write(want_sz, want_br);
    s_og_cur_size = (uint8_t)want_sz;
    s_og_cur_br   = (uint8_t)want_br;
    s_og_state    = VP_OG_OK;
}

/* ========================= 3K Open Gate 59.94p (C4K 59.94p slot 0x008B, opt-in) =========================
 *
 * Patch data and hook logic adapted from rileydeacon/s5-unlocker v2.4 (MIT License, Copyright (c) Riley
 * Deacon), re-verified value-for-value against MC801 V2.90 03/05/07 (docs/VPATCH_OPENGATE_PITFALLS.md §六).
 *
 * The C4K 59.94p slot (QID 0x008B, NTSC only, one of v_patch's extra modes) is rebuilt as full-width 3:2:
 * the sensor LUT lookup 0x0649F870 swaps readout mode 0x12 (APS-C crop) for mode 7 (full width, 2x2
 * binned, ~12.4 ms rolling shutter), the crop/size stages see 6000x4000 and the encoder writes 2880x1920
 * 10-bit HEVC at the stock 200M. While on, C4K 59.94p itself is gone; OFF / unload / power-off restore it.
 *   - 21 u32 in the 0x008B encoder descriptor 0x06A08820 and its HEVC tile layout 0x06A10454;
 *   - 1 u32 "full area" flag in the RAM .data copy 0x08AA5610 (1 -> 2). Its ROM init image 0x070C5FC8
 *     sits inside the data_init_post_vidtbl redline and is never written;
 *   - the UTF-16 detail label 0x074DBFFA "4096x2160(17:9),59.94p" -> "2880x1920(3:2),59.94p";
 *   - 15 code sites, each one 4-byte instruction replaced by a B.W to a stub below. Every stub only acts
 *     when the effective movie QID is 0x008B; otherwise it re-executes the stock instruction.
 * Same rules as the 6K OG block: all sites must hold the values of the currently applied state (stock on
 * first use) or nothing is written; never written while recording; data first / code last on apply,
 * code first / data last on restore.
 */
#define VP_3K_QID                    0x8Bu
#define VP_3K_LABEL                  0x074DBFFAu
#define VP_3K_LABEL_CHARS            23u /* 22 chars + NUL of the stock string */
#define VP_3K_LUT_LIT                0x0649F8CCu /* literal of `ldr r1,[pc,#88]` @ 0x0649F870 */
#define VP_3K_LUT_TBL                0x06FB0820u

#define VP_3K_OK                     0u
#define VP_3K_MISMATCH               1u
#define VP_3K_DEFERRED               2u
#define VP_3K_RANGE                  3u

/* Stubs: Thumb-2, entered by B.W from the patched site. Effective QID helper clobbers r0 + flags only.
 * Sites that sit mid-function keep r0-r3/ip/lr and the flags exactly as they were. */
__asm__(
    ".syntax unified\n"
    ".thumb\n"
    ".section .text.vp3k_stubs,\"ax\",%progbits\n"
    ".balign 4\n"

    ".type vp3k_eff_qid, %function\n"
    ".thumb_func\n"
    "vp3k_eff_qid:\n"
    "    ldr   r0, =0x08CC59E6\n"   /* override flag */
    "    ldrb  r0, [r0]\n"
    "    cmp   r0, #1\n"
    "    bne   1f\n"
    "    ldr   r0, =0x08CC5A06\n"   /* override QID */
    "    b     2f\n"
    "1:  ldr   r0, =0x08CC4B76\n"   /* active rec format, 6 = MOV */
    "    ldrb  r0, [r0]\n"
    "    cmp   r0, #6\n"
    "    beq   3f\n"
    "    movs  r0, #0\n"
    "    bx    lr\n"
    "3:  ldr   r0, =0x08CC553A\n"   /* MOV rec-quality QID */
    "2:  ldrh  r0, [r0]\n"
    "    lsls  r0, r0, #17\n"
    "    lsrs  r0, r0, #17\n"
    "    bx    lr\n"
    ".ltorg\n"

    /* 0x0649F870: `ldr r1,=0x06FB0820; ldr.w r0,[r1,r0,lsl#2]; bx lr` (sensor mode LUT) */
    ".global vp3k_h_lut\n.type vp3k_h_lut, %function\n.thumb_func\n"
    "vp3k_h_lut:\n"
    "    ldr   r1, =0x06FB0820\n"
    "    ldr.w r0, [r1, r0, lsl #2]\n"
    "    cmp   r0, #0x12\n"
    "    it    ne\n"
    "    bxne  lr\n"
    "    push  {r0, lr}\n"
    "    bl    vp3k_eff_qid\n"
    "    cmp   r0, #0x8B\n"
    "    pop   {r0, lr}\n"
    "    it    eq\n"
    "    moveq r0, #7\n"
    "    bx    lr\n"

    /* 0x0649E096: `ldr r0,[r1,r0]; pop {r3,r4,r5,pc}` (record/standby w2 code: 0x20/0x40 -> 0x2C) */
    ".global vp3k_h_w2\n.type vp3k_h_w2, %function\n.thumb_func\n"
    "vp3k_h_w2:\n"
    "    ldr   r0, [r1, r0]\n"
    "    mov   r2, r0\n"
    "    bl    vp3k_eff_qid\n"
    "    cmp   r0, #0x8B\n"
    "    bne   9f\n"
    "    cmp   r2, #0x20\n"
    "    beq   8f\n"
    "    cmp   r2, #0x40\n"
    "    bne   9f\n"
    "8:  movs  r2, #0x2C\n"
    "9:  mov   r0, r2\n"
    "    pop   {r3, r4, r5, pc}\n"

    /* 0x0679FA9A: function entry `push.w {r4-r8,lr}` (live-view aspect: r1 -> 3:2 in video) */
    ".global vp3k_h_lv\n.type vp3k_h_lv, %function\n.thumb_func\n"
    "vp3k_h_lv:\n"
    "    push  {r0, r2, r3, lr}\n"
    "    ldr   r2, =0x08A9288C\n"
    "    ldrh  r2, [r2]\n"
    "    lsrs  r2, r2, #12\n"
    "    cmp   r2, #1\n"
    "    bne   9f\n"
    "    ldr   r2, =0x00090010\n"
    "    cmp   r1, r2\n"
    "    beq   1f\n"
    "    ldr   r2, =0x00870100\n"
    "    cmp   r1, r2\n"
    "    bne   9f\n"
    "1:  bl    vp3k_eff_qid\n"
    "    cmp   r0, #0x8B\n"
    "    bne   9f\n"
    "    ldr   r1, =0x00020003\n"
    "9:  pop   {r0, r2, r3, lr}\n"
    "    push.w {r4, r5, r6, r7, r8, lr}\n"
    "    ldr.w pc, =0x0679FA9F\n"
    ".ltorg\n"

    /* 0x0653D232: `movw r0,#4128; str r0,[r4]; movw r0,#2176; str r0,[r4,#4]` -> resume 0x0653D23E */
    ".global vp3k_h_crop\n.type vp3k_h_crop, %function\n.thumb_func\n"
    "vp3k_h_crop:\n"
    "    push  {r1, lr}\n"
    "    bl    vp3k_eff_qid\n"
    "    pop   {r1, lr}\n"
    "    cmp   r0, #0x8B\n"
    "    bne   1f\n"
    "    movw  r0, #6000\n"
    "    str   r0, [r4]\n"
    "    movw  r0, #4000\n"
    "    str   r0, [r4, #4]\n"
    "    ldr.w pc, =0x0653D23F\n"
    "1:  movw  r0, #4128\n"
    "    str   r0, [r4]\n"
    "    movw  r0, #2176\n"
    "    str   r0, [r4, #4]\n"
    "    ldr.w pc, =0x0653D23F\n"
    ".ltorg\n"

    /* `movw rd,#stock` -> `movw rd,#(qid==0x8B ? new : stock)`, flags/r0/r1/lr preserved (rd not r0/r1) */
    ".macro VP3K_MOVW name, rd, newv, stockv, resume\n"
    ".global \\name\n.type \\name, %function\n.thumb_func\n"
    "\\name:\n"
    "    push  {r0, r1, lr}\n"
    "    mrs   r1, apsr\n"
    "    bl    vp3k_eff_qid\n"
    "    cmp   r0, #0x8B\n"
    "    ite   eq\n"
    "    movweq \\rd, #\\newv\n"
    "    movwne \\rd, #\\stockv\n"
    "    msr   apsr_nzcvq, r1\n"
    "    pop   {r0, r1, lr}\n"
    "    ldr.w pc, =\\resume\n"
    ".ltorg\n"
    ".endm\n"

    /* same, rd == r0 */
    ".macro VP3K_MOVW_R0 name, newv, stockv, resume\n"
    ".global \\name\n.type \\name, %function\n.thumb_func\n"
    "\\name:\n"
    "    push  {r1, lr}\n"
    "    mrs   r1, apsr\n"
    "    bl    vp3k_eff_qid\n"
    "    cmp   r0, #0x8B\n"
    "    ite   eq\n"
    "    movweq r0, #\\newv\n"
    "    movwne r0, #\\stockv\n"
    "    msr   apsr_nzcvq, r1\n"
    "    pop   {r1, lr}\n"
    "    ldr.w pc, =\\resume\n"
    ".ltorg\n"
    ".endm\n"

    "VP3K_MOVW    vp3k_h_s3_h,   r7,  1920, 2160, 0x0656E02B\n"  /* 0x0656E026 stage3 height */
    "VP3K_MOVW    vp3k_h_s4_h,   r10, 1920, 2160, 0x066DF86B\n"  /* 0x066DF866 stage4 height */
    "VP3K_MOVW    vp3k_h_sel_h,  r11, 1920, 2160, 0x06794EB9\n"  /* 0x06794EB4 selector height */
    "VP3K_MOVW    vp3k_h_vcl_h,  r2,  960,  1080, 0x077C1825\n"  /* 0x077C1820 VCL half height */
    "VP3K_MOVW_R0 vp3k_h_s3_w,        2880, 4096, 0x0656E063\n"  /* 0x0656E05E stage3 C4K width */
    "VP3K_MOVW_R0 vp3k_h_s4_w,        2880, 4096, 0x066DF943\n"  /* 0x066DF93E stage4 C4K width */
    "VP3K_MOVW    vp3k_h_sel_w,  r4,  2880, 4096, 0x06794F3B\n"  /* 0x06794F36 selector C4K width */
    "VP3K_MOVW    vp3k_h_croph,  r2,  4000, 3168, 0x0653D5ED\n"  /* 0x0653D5E8 crop height */
    "VP3K_MOVW    vp3k_h_w2ae,   r6,  2880, 4096, 0x0653D2B3\n"  /* 0x0653D2AE AE window width */

    /* 0x077C20E4: `movw r1,#4096` (VCL C4K width), rd == r1 */
    ".global vp3k_h_vcl_w\n.type vp3k_h_vcl_w, %function\n.thumb_func\n"
    "vp3k_h_vcl_w:\n"
    "    push  {r0, r2, lr}\n"
    "    mrs   r2, apsr\n"
    "    bl    vp3k_eff_qid\n"
    "    cmp   r0, #0x8B\n"
    "    ite   eq\n"
    "    movweq r1, #2880\n"
    "    movwne r1, #4096\n"
    "    msr   apsr_nzcvq, r2\n"
    "    pop   {r0, r2, lr}\n"
    "    ldr.w pc, =0x077C20E9\n"

    /* 0x0653D95E: `movw r4,#1088` (live-view crop height) -> r4 = r7 (full height) for 0x008B */
    ".global vp3k_h_lvh\n.type vp3k_h_lvh, %function\n.thumb_func\n"
    "vp3k_h_lvh:\n"
    "    push  {r0, r1, lr}\n"
    "    mrs   r1, apsr\n"
    "    bl    vp3k_eff_qid\n"
    "    cmp   r0, #0x8B\n"
    "    ite   eq\n"
    "    moveq r4, r7\n"
    "    movwne r4, #1088\n"
    "    msr   apsr_nzcvq, r1\n"
    "    pop   {r0, r1, lr}\n"
    "    ldr.w pc, =0x0653D963\n"
    ".ltorg\n"
    ".text\n"
);

extern void vp3k_h_lut(void);
extern void vp3k_h_w2(void);
extern void vp3k_h_lv(void);
extern void vp3k_h_crop(void);
extern void vp3k_h_s3_h(void);
extern void vp3k_h_s4_h(void);
extern void vp3k_h_sel_h(void);
extern void vp3k_h_vcl_h(void);
extern void vp3k_h_s3_w(void);
extern void vp3k_h_s4_w(void);
extern void vp3k_h_sel_w(void);
extern void vp3k_h_vcl_w(void);
extern void vp3k_h_croph(void);
extern void vp3k_h_w2ae(void);
extern void vp3k_h_lvh(void);

typedef struct { uint32_t va; uint32_t stock; uint32_t val; } Vp3kData;
typedef struct { uint32_t va; uint16_t h0; uint16_t h1; void (*stub)(void); } Vp3kHook;

static const Vp3kData k_3k_data[] = {
    { 0x06A08840u, 0x1000u,     0x0B40u     }, /* descriptor: width  4096 -> 2880 */
    { 0x06A08844u, 0x0870u,     0x0780u     }, /*             height 2160 -> 1920 */
    { 0x06A08874u, 0x43u,       0x3Cu       }, /*             height/32 */
    { 0x06A0887Cu, 0x44u,       0x3Cu       },
    { 0x06A08880u, 0x4300u,     0x2A30u     }, /*             macroblocks/2 */
    { 0x06A10454u, 0x00400002u, 0x00300002u }, /* HEVC tiles */
    { 0x06A10498u, 0x00110011u, 0x000F000Fu },
    { 0x06A1049Cu, 0x11u,       0x0Fu       },
    { 0x06A1052Cu, 0x0800u,     0x0600u     },
    { 0x06A10530u, 0x0870u,     0x0780u     },
    { 0x06A10534u, 0x1000u,     0x0B40u     },
    { 0x06A10538u, 0x0870u,     0x0780u     },
    { 0x06A1054Cu, 0x0800u,     0x0600u     },
    { 0x06A10554u, 0x0800u,     0x0540u     },
    { 0x06A10558u, 0x0870u,     0x0780u     },
    { 0x06A1055Cu, 0x1000u,     0x0B40u     },
    { 0x06A10560u, 0x0870u,     0x0780u     },
    { 0x06A105B4u, 0x0800u,     0x0600u     },
    { 0x06A105B8u, 0x0870u,     0x0780u     },
    { 0x06A105BCu, 0x0800u,     0x0540u     },
    { 0x06A105C0u, 0x0870u,     0x0780u     },
    { 0x08AA5610u, 1u,          2u          }, /* full sensor area (RAM .data copy only) */
};

static const Vp3kHook k_3k_hooks[] = {
    { 0x0649F870u, 0x4916u, 0xF851u, vp3k_h_lut   },
    { 0x0649E096u, 0x5808u, 0xBD38u, vp3k_h_w2    },
    { 0x0679FA9Au, 0xE92Du, 0x41F0u, vp3k_h_lv    },
    { 0x0653D232u, 0xF241u, 0x0020u, vp3k_h_crop  },
    { 0x0656E026u, 0xF640u, 0x0770u, vp3k_h_s3_h  },
    { 0x066DF866u, 0xF640u, 0x0A70u, vp3k_h_s4_h  },
    { 0x06794EB4u, 0xF640u, 0x0B70u, vp3k_h_sel_h },
    { 0x077C1820u, 0xF240u, 0x4238u, vp3k_h_vcl_h },
    { 0x0656E05Eu, 0xF241u, 0x0000u, vp3k_h_s3_w  },
    { 0x066DF93Eu, 0xF241u, 0x0000u, vp3k_h_s4_w  },
    { 0x06794F36u, 0xF241u, 0x0400u, vp3k_h_sel_w },
    { 0x077C20E4u, 0xF241u, 0x0100u, vp3k_h_vcl_w },
    { 0x0653D5E8u, 0xF640u, 0x4260u, vp3k_h_croph },
    { 0x0653D2AEu, 0xF241u, 0x0600u, vp3k_h_w2ae  },
    { 0x0653D95Eu, 0xF240u, 0x4440u, vp3k_h_lvh   },
};
_Static_assert(sizeof(k_3k_data) / sizeof(k_3k_data[0]) == 22u, "3K OG: 21 descriptor/tile + 1 area");
_Static_assert(sizeof(k_3k_hooks) / sizeof(k_3k_hooks[0]) == 15u, "3K OG: 15 code sites");

static const char k_3k_lbl_stock[] = "4096x2160(17:9),59.94p";
static const char k_3k_lbl_new[]   = "2880x1920(3:2),59.94p";

static int32_t          s_3k_en            = 0;  /* UI, default OFF */
static uint8_t          s_3k_cur           = 0u; /* what firmware currently holds */
static uint8_t          s_3k_state         = VP_3K_OK;
static uint32_t         s_3k_bad_va        = 0u;

/* Thumb-2 B.W (T4) from `from` to `to`; 0 if out of +-16 MiB */
static int vp3k_enc_bw(uint32_t from, uint32_t to, uint16_t *h0, uint16_t *h1) {
    int32_t off = (int32_t)(to - (from + 4u));
    if (off < -16777216 || off > 16777214 || (off & 1))
        return 0;
    uint32_t u = (uint32_t)off;
    uint32_t s = (u >> 24) & 1u, i1 = (u >> 23) & 1u, i2 = (u >> 22) & 1u;
    uint32_t j1 = (~(i1 ^ s)) & 1u, j2 = (~(i2 ^ s)) & 1u;
    *h0 = (uint16_t)(0xF000u | (s << 10) | ((u >> 12) & 0x3FFu));
    *h1 = (uint16_t)(0x9000u | (j1 << 13) | (j2 << 11) | ((u >> 1) & 0x7FFu));
    return 1;
}

static int vp3k_hook_words(const Vp3kHook *k, int on, uint16_t *h0, uint16_t *h1) {
    if (!on) {
        *h0 = k->h0;
        *h1 = k->h1;
        return 1;
    }
    return vp3k_enc_bw(k->va, (uint32_t)(uintptr_t)k->stub & ~1u, h0, h1);
}

static uint16_t vp3k_label_char(int on, uint32_t i) {
    const char *s = on ? k_3k_lbl_new : k_3k_lbl_stock;
    uint32_t n = on ? (uint32_t)(sizeof(k_3k_lbl_new) - 1u) : (uint32_t)(sizeof(k_3k_lbl_stock) - 1u);
    return (i < n) ? (uint16_t)(uint8_t)s[i] : 0u;
}

/* 1 = every site holds state `on`; 0 = foreign value (s_3k_bad_va); -1 = a stub is out of B.W range */
static int vp3k_matches(int on) {
    if (s5_mmio_rd32(VP_3K_LUT_LIT) != VP_3K_LUT_TBL) {
        s_3k_bad_va = VP_3K_LUT_LIT;
        return 0;
    }
    for (uint32_t i = 0u; i < VP_ARR_LEN(k_3k_data); ++i) {
        if (s5_mmio_rd32(k_3k_data[i].va) != (on ? k_3k_data[i].val : k_3k_data[i].stock)) {
            s_3k_bad_va = k_3k_data[i].va;
            return 0;
        }
    }
    const volatile uint16_t *lbl = (const volatile uint16_t *)(uintptr_t)VP_3K_LABEL;
    for (uint32_t i = 0u; i < VP_3K_LABEL_CHARS; ++i) {
        if (lbl[i] != vp3k_label_char(on, i)) {
            s_3k_bad_va = VP_3K_LABEL + i * 2u;
            return 0;
        }
    }
    for (uint32_t i = 0u; i < VP_ARR_LEN(k_3k_hooks); ++i) {
        uint16_t h0, h1;
        if (!vp3k_hook_words(&k_3k_hooks[i], on, &h0, &h1)) {
            s_3k_bad_va = k_3k_hooks[i].va;
            return -1;
        }
        const volatile uint16_t *p = (const volatile uint16_t *)(uintptr_t)k_3k_hooks[i].va;
        if (p[0] != h0 || p[1] != h1) {
            s_3k_bad_va = k_3k_hooks[i].va;
            return 0;
        }
    }
    return 1;
}

static void vp3k_write_data(int on) {
    for (uint32_t i = 0u; i < VP_ARR_LEN(k_3k_data); ++i) {
        uint32_t va = k_3k_data[i].va;
        *(volatile uint32_t *)(uintptr_t)va = on ? k_3k_data[i].val : k_3k_data[i].stock;
        if (s_api && s_api->dcache_clean_inv)
            s_api->dcache_clean_inv(va, 4u);
    }
    volatile uint16_t *lbl = (volatile uint16_t *)(uintptr_t)VP_3K_LABEL;
    for (uint32_t i = 0u; i < VP_3K_LABEL_CHARS; ++i)
        lbl[i] = vp3k_label_char(on, i);
    s5_dmb_sy();
    if (s_api && s_api->dcache_clean_inv)
        s_api->dcache_clean_inv(VP_3K_LABEL & ~3u, VP_3K_LABEL_CHARS * 2u + 4u);
}

static void vp3k_write_code(int on) {
    for (uint32_t i = 0u; i < VP_ARR_LEN(k_3k_hooks); ++i) {
        const Vp3kHook *k = &k_3k_hooks[i];
        uint16_t h0, h1;
        (void)vp3k_hook_words(k, on, &h0, &h1); /* range already checked by vp3k_matches(1 - on) */
        if ((k->va & 3u) == 0u) {
            *(volatile uint32_t *)(uintptr_t)k->va = (uint32_t)h0 | ((uint32_t)h1 << 16);
        } else {
            volatile uint16_t *p = (volatile uint16_t *)(uintptr_t)k->va;
            p[0] = h0;
            p[1] = h1;
        }
        s5_dmb_sy();
        if (s_api && s_api->dcache_clean_inv)
            s_api->dcache_clean_inv(k->va & ~3u, 8u);
        if (s_api && s_api->icache_sync_smp)
            s_api->icache_sync_smp(k->va & ~3u, 8u);
    }
}

/* Teardown fallback when the full fingerprint no longer matches: put back every site that still holds
 * exactly what we wrote, so no firmware path can branch into freed plugin memory. */
static void vp3k_restore_ours(void) {
    for (uint32_t i = 0u; i < VP_ARR_LEN(k_3k_hooks); ++i) {
        const Vp3kHook *k = &k_3k_hooks[i];
        uint16_t h0, h1;
        const volatile uint16_t *p = (const volatile uint16_t *)(uintptr_t)k->va;
        if (vp3k_enc_bw(k->va, (uint32_t)(uintptr_t)k->stub & ~1u, &h0, &h1) && p[0] == h0 && p[1] == h1) {
            volatile uint16_t *w = (volatile uint16_t *)(uintptr_t)k->va;
            w[0] = k->h0;
            w[1] = k->h1;
            s5_dmb_sy();
            if (s_api && s_api->dcache_clean_inv)
                s_api->dcache_clean_inv(k->va & ~3u, 8u);
            if (s_api && s_api->icache_sync_smp)
                s_api->icache_sync_smp(k->va & ~3u, 8u);
        }
    }
    for (uint32_t i = 0u; i < VP_ARR_LEN(k_3k_data); ++i) {
        if (s5_mmio_rd32(k_3k_data[i].va) == k_3k_data[i].val) {
            *(volatile uint32_t *)(uintptr_t)k_3k_data[i].va = k_3k_data[i].stock;
            if (s_api && s_api->dcache_clean_inv)
                s_api->dcache_clean_inv(k_3k_data[i].va, 4u);
        }
    }
}

/* force_stock != 0: write stock back (OFF / unload / power-off). force_stock < 2 never writes while
 * recording; 2 (teardown: plugin memory is about to go away) always restores the code sites. */
static void vp_3k_sync(int force_stock) {
    uint8_t want = (!force_stock && vp_is_active() && s_3k_en) ? 1u : 0u;
    if (want == s_3k_cur) {
        s_3k_state = VP_3K_OK;
        return;
    }
    if (force_stock < 2 && vp_is_recording()) {
        s_3k_state = VP_3K_DEFERRED;
        return;
    }
    int m = vp3k_matches(s_3k_cur);
    if (m > 0 && want) {
        /* also make sure every stub is reachable before the first write */
        for (uint32_t i = 0u; i < VP_ARR_LEN(k_3k_hooks); ++i) {
            uint16_t h0, h1;
            if (!vp3k_hook_words(&k_3k_hooks[i], 1, &h0, &h1)) {
                s_3k_bad_va = k_3k_hooks[i].va;
                m = -1;
                break;
            }
        }
    }
    if (m <= 0) {
        s_3k_state = (m < 0) ? VP_3K_RANGE : VP_3K_MISMATCH;
        if (force_stock >= 2 && s_3k_cur) {
            vp3k_restore_ours();
            s_3k_cur = 0u;
        }
        return;
    }
    if (want) {
        vp3k_write_data(1);
        vp3k_write_code(1);
    } else {
        vp3k_write_code(0);
        vp3k_write_data(0);
    }
    s_3k_cur   = want;
    s_3k_state = VP_3K_OK;
}

static void vp_sync_all_ram_state(int force_stock) {
    vp_sync_fmt_table(force_stock);
    vp_sync_s74c_vbv2_all(force_stock);
    vp_sync_live_menu(force_stock);
    vp_og_sync(force_stock);
    vp_3k_sync(force_stock);
    if (force_stock || !vp_is_active())
        vp_restore_rec_max_sec();
}

/* ========================= Diagnostic Readback Log (A:\VPAT.LOG) ========================= */

static void vp_write_log(void) {
    if (!s_api || !s_api->file_write_all)
        return;
    uint32_t pos = 0u;
    s_log_buf[0] = '\0';

    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), "VPAT anc=");
    s5_str_append_u32(s_log_buf, &pos, sizeof(s_log_buf), s_anchors_ok);
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), "/11 hk=");
    s5_str_append_u32(s_log_buf, &pos, sizeof(s_log_buf), s_hooks_ok);
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), "/6 fmt=");
    s5_str_append_u32(s_log_buf, &pos, sizeof(s_log_buf), s_fmt_applied);
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), "/13");
    if (s_init_err == VP_INIT_ERR_ANCHOR)
        s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), " err=ANCHOR");
    else if (s_init_err == VP_INIT_ERR_PREFILL)
        s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), " err=PREFILL");
    else if (s_init_err == VP_INIT_ERR_HOOK)
        s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), " err=HOOK");

    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), "\nlive=");
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf),
                  (s_live_kind == VP_LIVE_NTSC) ? "NTSC" :
                  (s_live_kind == VP_LIVE_PAL)  ? "PAL"  : "SKIP");
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), "(");
    s5_str_append_u32(s_log_buf, &pos, sizeof(s_log_buf), s_live_entries);
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), ") br=");
    s5_str_append_u32(s_log_buf, &pos, sizeof(s_log_buf), VP_BITRATE_MBPS[vp_eff_br_idx()]);
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), "M vbv2=");
    s5_str_append_u32(s_log_buf, &pos, sizeof(s_log_buf), s5_mmio_rd32(VP_S74C_VBV2_ADDR[0]));
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), " fmtA9=");
    s5_str_append_hex16(s_log_buf, &pos, sizeof(s_log_buf), (uint16_t)s5_mmio_rd32(0x067E7074u));
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), " og=");
    s5_str_append_u32(s_log_buf, &pos, sizeof(s_log_buf), s_og_en ? 1u : 0u);
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), " ai=");
    s5_str_append_u32(s_log_buf, &pos, sizeof(s_log_buf), s_alli_en ? 1u : 0u);
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), " 3k=");
    s5_str_append_u32(s_log_buf, &pos, sizeof(s_log_buf), s_3k_cur);
    if (s_3k_state != VP_3K_OK) {
        s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), s_3k_state == VP_3K_RANGE ? "!R@" :
                      s_3k_state == VP_3K_MISMATCH ? "!M@" : "!D@");
        s5_str_append_hex32(s_log_buf, &pos, sizeof(s_log_buf), s_3k_bad_va);
    }
    s5_str_append(s_log_buf, &pos, sizeof(s_log_buf), "\n");

    if (s_api->file_write_all("A:\\VPAT.LOG", s_log_buf, pos) != 0)
        (void)s_api->file_write_all("B:\\VPAT.LOG", s_log_buf, pos);
}

/* ========================= 6 Chained Dynamic Hook Callbacks ========================= */

static uint32_t vp_hook_rec_limit(void) {
    vp_cb_enter();
    orig_rec_limit_fn next_fn = s_next_limit;
    uint32_t stock_lim = next_fn ? next_fn() : 0u;
    uint32_t out = stock_lim;
    if (vp_is_active()) {
        volatile uint32_t *max_sec = (volatile uint32_t *)(uintptr_t)VP_ADDR_REC_MAX_SEC_STATE;
        if (*max_sec == 0x707u) {
            *max_sec = 0x00057E3Fu;
            s_rec_max_upgraded = 1u;
            s5_dmb_sy();
        }
        out = 0u;
    }
    vp_cb_leave();
    return out;
}

static int vp_hook_qid_allow(uint32_t qid) {
    vp_cb_enter();
    orig_qid_allow_fn next_fn = s_next_allow;
    int ok = next_fn ? next_fn(qid) : 0;
    if (ok == 0 && vp_is_active()) {
        uint16_t base_qid = (uint16_t)(qid & 0x7FFFu);
        int is_pal = (vp_rd8(VP_ADDR_SYS_FREQ_PAL) == 1u) ? 1 : 0;
        if (vp_is_qid_unlocked(base_qid, is_pal) &&
            vp_passes_stock_hw_guards(qid)) {
            if ((qid & 0x8000u) == 0u ||
                ((vp_qid_supports_crop_fn)(uintptr_t)VP_FN_QID_SUPPORTS_CROP)(base_qid)) {
                ok = 1;
            }
        }
    }
    vp_cb_leave();
    return ok;
}

static void vp_hook_menu_copy(uint16_t *dst, const uint16_t *src) {
    vp_cb_enter();
    orig_menu_copy_fn next_fn = s_next_menu;
    if (next_fn)
        next_fn(dst, src);
    if (dst && vp_is_active()) {
        uint32_t src_va = (uint32_t)(uintptr_t)src;
        int is_pal = -1;
        if (src_va == VP_ADDR_DRAM_NTSC_MOV_TPL)     is_pal = 0;
        else if (src_va == VP_ADDR_DRAM_PAL_MOV_TPL) is_pal = 1;

        if (is_pal >= 0) {
            if (vp_spin_lock(&s_vp_lock, 4096u)) {
                uint32_t cnt = 0u;
                while (cnt < VP_MENU_BUF_MAX_ENTRIES && dst[cnt * 4u] != 0xFFFFu)
                    cnt++;

                vp_menu_append_all(dst, &cnt, is_pal, 0, 0);

                uint16_t *end = &dst[cnt * 4u];
                end[0] = 0xFFFFu; end[1] = 0x0000u; end[2] = 0x0000u; end[3] = 0x0000u;
                s5_dmb_sy();
                if (s_api && s_api->dcache_clean_inv)
                    s_api->dcache_clean_inv((uint32_t)(uintptr_t)dst, (cnt + 1u) * 8u);

                if ((uint32_t)(uintptr_t)dst == VP_ADDR_LIVE_UI_MENU) {
                    s_live_kind = is_pal ? VP_LIVE_PAL : VP_LIVE_NTSC;
                    s_live_entries = (uint8_t)cnt;
                }
                vp_spin_unlock(&s_vp_lock);
            }

            /* Strictly outside s_vp_lock (zero nested locking; no-op while recording) */
            vp_sync_s74c_vbv2_all(0);
        }
    }
    vp_cb_leave();
}

static const uint32_t *vp_hook_rcp_prof(uint32_t enc_mode) {
    vp_cb_enter();
    orig_rcp_prof_fn next_fn = s_next_prof;
    const uint32_t *stock = next_fn ? next_fn(enc_mode) : 0;
    const uint32_t *res = stock;
    if (stock && vp_is_boosted_enc_mode(enc_mode)) {
        uint32_t b_idx = vp_eff_br_idx();
        uint32_t eff_mbps = (b_idx != (uint32_t)VP_BR_200M)
                            ? vp_clamp_enc_mbps(enc_mode, VP_BITRATE_MBPS[b_idx])
                            : 200u;
        int boosted = 0;

        /* Lock-free O(1) lookup into Core-owned persistent write-once tables @ VP_PERSIST_TBL_VA;
         * 100% stock passthrough for <= 200M (default 200M tier AND 0x1058/0x1059 91 MiB redline!). */
        if (b_idx != (uint32_t)VP_BR_200M && eff_mbps > 200u) {
            uint32_t slot = (enc_mode - VP_ENC_MODE_FIRST) * VP_BOOST_LEVELS + (b_idx - 1u);
            const VpPersistTables *pt = (const VpPersistTables *)(uintptr_t)VP_PERSIST_TBL_VA;
            if (pt->magic == VP_PERSIST_TBL_MAGIC && pt->prof_ready[slot]) {
                __asm__ volatile("dmb ish" ::: "memory");
                res = pt->prof_tbl[slot];
                boosted = 1;
            }
        }

        /* Never modify VBV2 while recording; keeps 0x1058/0x1059 at stock 182400 */
        (void)vp_sync_s74c_vbv2_one(enc_mode, eff_mbps, boosted, 0);
    }
    vp_cb_leave();
    return res;
}

static const uint32_t *vp_hook_rcp_rc12(uint32_t enc_mode) {
    vp_cb_enter();
    orig_rcp_rc12_fn next_fn = s_next_rc12;
    const uint32_t *stock = next_fn ? next_fn(enc_mode) : 0;
    const uint32_t *res = stock;
    if (stock && vp_is_boosted_enc_mode(enc_mode)) {
        uint32_t b_idx = vp_eff_br_idx();
        uint32_t eff_mbps = (b_idx != (uint32_t)VP_BR_200M)
                            ? vp_clamp_enc_mbps(enc_mode, VP_BITRATE_MBPS[b_idx])
                            : 200u;
        int boosted = 0;

        if (b_idx != (uint32_t)VP_BR_200M && eff_mbps > 200u) {
            uint32_t slot = (enc_mode - VP_ENC_MODE_FIRST) * VP_BOOST_LEVELS + (b_idx - 1u);
            const VpPersistTables *pt = (const VpPersistTables *)(uintptr_t)VP_PERSIST_TBL_VA;
            if (pt->magic == VP_PERSIST_TBL_MAGIC && pt->rc12_ready[slot]) {
                __asm__ volatile("dmb ish" ::: "memory");
                res = pt->rc12_tbl[slot];
                boosted = 1;
            }
        }

        (void)vp_sync_s74c_vbv2_one(enc_mode, eff_mbps, boosted, 0);
    }
    vp_cb_leave();
    return res;
}

static uint32_t vp_hook_rec_bps(uint32_t rec_mode) {
    vp_cb_enter();
    orig_rec_bps_fn next_fn = s_next_bps;
    uint32_t stock_bps = next_fn ? next_fn(rec_mode) : 0u;
    uint32_t out = stock_bps;
    uint32_t b_idx = vp_eff_br_idx();
    if (b_idx != (uint32_t)VP_BR_200M && vp_is_boosted_rec_mode(rec_mode)) {
        uint32_t cap = vp_rec_mode_max_mbps(rec_mode);
        uint32_t mbps = VP_BITRATE_MBPS[b_idx];
        uint32_t eff = (mbps > cap) ? cap : mbps;
        if (eff > 200u)
            out = eff * 1000000u;
    }
    vp_cb_leave();
    return out;
}

/* ========================= Pure-RAM Lifecycle Teardown (Zero SD I/O!) ========================= */

static void vp_unhook_id(S5HookId *id) {
    if (s_api && *id != S5_HOOK_INVALID_ID) {
        (void)s_api->hook_remove(*id);
        *id = S5_HOOK_INVALID_ID;
    }
}

static void vp_on_deinit(void) {
    /* 1. Stop new work immediately */
    s_committed      = 0u;
    s_deinited       = 1u;
    s_latched_br_idx = (uint32_t)VP_BR_200M;
    s5_dmb_sy();

    /* 2. Remove all 6 hooks FIRST (keep s_next_* valid while draining any in-flight callbacks) */
    vp_unhook_id(&s_hk_limit);
    vp_unhook_id(&s_hk_allow);
    vp_unhook_id(&s_hk_menu);
    vp_unhook_id(&s_hk_prof);
    vp_unhook_id(&s_hk_rc12);
    vp_unhook_id(&s_hk_bps);
    s_hooks_ok = 0u;

    /* 3. Bounded RTOS-yielding quiescence drain of in-flight hook callbacks: yield CPU to μITRON
     *    via api->yield_ms(2) (dly_tsk) so any preempted lower-priority stock video task gets
     *    scheduled and exits vp_cb_leave() cleanly before Core zeroes plugin code (s5_plugin_mgr.c:563). */
    for (uint32_t wait_ms = 0u; s_active_cbs != 0u && wait_ms < 2000u; wait_ms += 2u) {
        if (s_api && s_api->yield_ms)
            s_api->yield_ms(2u);
        else
            s5_cpu_yield();
        s5_dmb_sy();
    }

    /* 4. Restore touched firmware RAM state back to 100% stock ONLY when anchors & commit were valid
     *    AND in-flight callbacks drained cleanly (on partial hook install rollback, caller clears
     *    s_core_valid = 0 BEFORE vp_on_deinit!). */
    /* 3K OG code sites branch straight into this plugin's stubs (no callback counter covers them):
     * restore them unconditionally before the plugin image can be freed. */
    vp_3k_sync(2);
    if (s_core_valid && s_active_cbs == 0u) {
        vp_sync_s74c_vbv2_all(2);
        vp_sync_fmt_table(2);
        vp_sync_live_menu(2);
        vp_og_sync(2);
        vp_restore_rec_max_sec();
    }

    /* 5. Clear trampoline pointers only once drained */
    if (s_active_cbs == 0u) {
        s_next_limit = 0;
        s_next_allow = 0;
        s_next_menu  = 0;
        s_next_prof  = 0;
        s_next_rc12  = 0;
        s_next_bps   = 0;
    }
}

/* ========================= Luminol Declarative UI Callbacks ========================= */

static const char *vp_init_err_toast(void) {
    if (s_init_err == VP_INIT_ERR_HOOK)
        return "Hook挂接失败，已安全回滚";
    if (s_init_err == VP_INIT_ERR_PREFILL)
        return "码控表预填失败，已中止";
    return "锚点不匹配，已中止写入";
}

static int32_t vp_get_i32(void *ctx) {
    return *(int32_t *)ctx;
}

static void vp_set_enabled(void *ctx, int32_t v) {
    if (vp_is_recording()) {
        if (s_api && s_api->ui_is_open && s_api->ui_is_open()) {
            if (s_api->ui_toast)
                s_api->ui_toast("录制中禁止切换视频解锁，请先停止录制", 1800u);
            s_api->ui_invalidate();
        }
        return;
    }
    *(int32_t *)ctx = v ? 1 : 0;
    vp_update_latched_br();
    vp_sync_all_ram_state(v ? 0 : 1);
    if (s_api && s_api->ui_is_open && s_api->ui_is_open()) {
        if (!s_core_valid) {
            s_api->ui_toast(vp_init_err_toast(), 1500u);
        } else if (v) {
            uint32_t idx = (s_br_idx >= 0 && s_br_idx < (int32_t)VP_BR_COUNT)
                           ? (uint32_t)s_br_idx : (uint32_t)VP_BR_200M;
            s_api->ui_toast(VP_ON_TOASTS[idx], 1500u);
        } else {
            s_api->ui_toast("已恢复原厂视频规格与码率", 1500u);
        }
        s_api->ui_invalidate();
    }
}

static void vp_set_bitrate(void *ctx, int32_t v) {
    if (vp_is_recording()) {
        if (s_api && s_api->ui_is_open && s_api->ui_is_open()) {
            if (s_api->ui_toast)
                s_api->ui_toast("录制中禁止切换码率，请先停止录制", 1800u);
            s_api->ui_invalidate();
        }
        return;
    }
    if (v < 0) v = 0;
    if (v >= (int32_t)VP_BR_COUNT) v = (int32_t)(VP_BR_COUNT - 1u);
    *(int32_t *)ctx = v;
    vp_update_latched_br();
    vp_sync_s74c_vbv2_all(0);
    if (s_api && s_api->ui_is_open && s_api->ui_is_open())
        s_api->ui_invalidate();
}

static void vp_set_og_en(void *ctx, int32_t v) {
    if (vp_is_recording()) {
        if (s_api && s_api->ui_is_open && s_api->ui_is_open()) {
            if (s_api->ui_toast)
                s_api->ui_toast("录制中禁止修改视频设置，请先停止录制", 1800u);
            s_api->ui_invalidate();
        }
        return;
    }
    *(int32_t *)ctx = v ? 1 : 0;
    vp_sync_live_menu(0);
    vp_og_sync(0);
    if (s_api && s_api->ui_is_open && s_api->ui_is_open())
        s_api->ui_invalidate();
}

static void vp_og_toast(void) {
    if (!s_api || !s_api->ui_toast || !(s_api->ui_is_open && s_api->ui_is_open()))
        return;
    if (!s_core_valid)
        s_api->ui_toast(vp_init_err_toast(), 1500u);
    else if (s_og_state == VP_OG_MISMATCH)
        s_api->ui_toast("6K OG 数据与原厂不符，已中止写入", 1800u);
    else if (!s_enabled || !s_og_en)
        s_api->ui_toast("需先开启视频解锁与 OpenGate 解锁", 1500u);
    else if (s_og_cur_size == 0u && s_og_cur_br == 0u)
        s_api->ui_toast("6K OG 已恢复原厂", 1500u);
    else
        s_api->ui_toast("已设置，重选一次录制质量后生效", 1800u);
}

static void vp_set_og_out(void *ctx, int32_t v, uint32_t n) {
    if (vp_is_recording()) {
        if (s_api && s_api->ui_is_open && s_api->ui_is_open()) {
            if (s_api->ui_toast)
                s_api->ui_toast("录制中禁止修改视频设置，请先停止录制", 1800u);
            s_api->ui_invalidate();
        }
        return;
    }
    *(int32_t *)ctx = (int32_t)vp_og_clamp(v, n);
    vp_og_sync(0);
    vp_og_toast();
    if (s_api && s_api->ui_is_open && s_api->ui_is_open())
        s_api->ui_invalidate();
}

static void vp_set_og_size(void *ctx, int32_t v) { vp_set_og_out(ctx, v, VP_OG_SIZE_COUNT); }
static void vp_set_og_br(void *ctx, int32_t v)   { vp_set_og_out(ctx, v, VP_OG_BR_COUNT); }

static void vp_set_3k_en(void *ctx, int32_t v) {
    if (vp_is_recording()) {
        if (s_api && s_api->ui_is_open && s_api->ui_is_open()) {
            if (s_api->ui_toast)
                s_api->ui_toast("录制中禁止修改视频设置，请先停止录制", 1800u);
            s_api->ui_invalidate();
        }
        return;
    }
    *(int32_t *)ctx = v ? 1 : 0;
    vp_3k_sync(0);
    if (s_api && s_api->ui_toast && s_api->ui_is_open && s_api->ui_is_open()) {
        if (!s_core_valid)
            s_api->ui_toast(vp_init_err_toast(), 1500u);
        else if (s_3k_state == VP_3K_MISMATCH)
            s_api->ui_toast("3K OG 数据与原厂不符，已中止写入", 1800u);
        else if (s_3k_state == VP_3K_RANGE)
            s_api->ui_toast("3K OG 跳转超出范围，已中止写入", 1800u);
        else if (s_3k_en && !s_enabled)
            s_api->ui_toast("需先开启视频解锁", 1500u);
        else if (s_3k_cur)
            s_api->ui_toast("已开启：C4K 59.94p 档即 3K OG", 1800u);
        else
            s_api->ui_toast("已关闭，C4K 59.94p 已恢复", 1500u);
    }
    if (s_api && s_api->ui_is_open && s_api->ui_is_open())
        s_api->ui_invalidate();
}

static void vp_set_alli_en(void *ctx, int32_t v) {
    if (vp_is_recording()) {
        if (s_api && s_api->ui_is_open && s_api->ui_is_open()) {
            if (s_api->ui_toast)
                s_api->ui_toast("录制中禁止修改视频设置，请先停止录制", 1800u);
            s_api->ui_invalidate();
        }
        return;
    }
    *(int32_t *)ctx = v ? 1 : 0;
    vp_sync_fmt_table(0);
    vp_sync_live_menu(0);
    if (s_api && s_api->ui_is_open && s_api->ui_is_open())
        s_api->ui_invalidate();
}

static void vp_fmt_caps(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    uint32_t pos = 0u;
    if (!buf || cap < 8u) return;
    buf[0] = '\0';
    if (!vp_is_active()) {
        s5_str_append(buf, &pos, cap, "已关闭(原厂 200M)");
        return;
    }
    uint32_t b_idx = vp_eff_br_idx();
    if (b_idx == (uint32_t)VP_BR_200M) {
        s5_str_append(buf, &pos, cap, "HEVC原厂200M | ALL-I 400M");
        return;
    }
    uint32_t m29 = vp_clamp_enc_mbps(0x1056u, VP_BITRATE_MBPS[b_idx]);
    uint32_t m25 = vp_clamp_enc_mbps(0x1057u, VP_BITRATE_MBPS[b_idx]);
    s5_str_append(buf, &pos, cap, "30p:");
    s5_str_append_u32(buf, &pos, cap, m29);
    s5_str_append(buf, &pos, cap, "M 25p:");
    s5_str_append_u32(buf, &pos, cap, m25);
    s5_str_append(buf, &pos, cap, "M 24p/6K:原厂");
}

static void vp_fmt_status(void *ctx, char *buf, uint32_t cap) {
    (void)ctx;
    uint32_t pos = 0u;
    if (!buf || cap < 8u) return;
    buf[0] = '\0';
    if (s_init_err == VP_INIT_ERR_HOOK) {
        s5_str_append(buf, &pos, cap, "Hook挂接失败(已回滚)");
        return;
    }
    if (s_init_err == VP_INIT_ERR_PREFILL) {
        s5_str_append(buf, &pos, cap, "码控表预填失败");
        return;
    }
    if (!s_core_valid) {
        if (s_anchors_ok == (uint8_t)VP_ARR_LEN(k_core_anchors)) {
            s5_str_append(buf, &pos, cap, "格式/VBV锚点异常");
        } else {
            s5_str_append(buf, &pos, cap, "锚点异常 ");
            s5_str_append_u32(buf, &pos, cap, s_anchors_ok);
            s5_str_append(buf, &pos, cap, "/11");
        }
        return;
    }
    s5_str_append(buf, &pos, cap, "锚");
    s5_str_append_u32(buf, &pos, cap, s_anchors_ok);
    s5_str_append(buf, &pos, cap, "/11 H");
    s5_str_append_u32(buf, &pos, cap, s_hooks_ok);
    s5_str_append(buf, &pos, cap, "/6 F");
    s5_str_append_u32(buf, &pos, cap, s_fmt_applied);
    s5_str_append(buf, &pos, cap, " V");
    s5_str_append_u32(buf, &pos, cap, s5_mmio_rd32(VP_S74C_VBV2_ADDR[0]));
}

static void vp_act_refresh(void *ctx) {
    (void)ctx;
    if (vp_is_recording()) {
        if (s_api && s_api->ui_toast)
            s_api->ui_toast("录制中禁止刷新，请先停止录制", 1800u);
        return;
    }
    if (!s_core_valid) {
        vp_write_log();
        if (s_api && s_api->ui_toast)
            s_api->ui_toast(vp_init_err_toast(), 1500u);
        return;
    }
    if (!s_enabled) {
        if (s_api && s_api->ui_toast)
            s_api->ui_toast("请先开启视频解锁总开关", 1500u);
        return;
    }
    vp_update_latched_br();
    vp_sync_all_ram_state(0);
    vp_write_log();
    if (s_api) {
        if (s_live_kind != VP_LIVE_SKIP)
            s_api->ui_toast("刷新成功: 实时菜单与码率已同步", 1500u);
        else
            s_api->ui_toast("已生效(切至MOV即可见解锁规格)", 1500u);
        s_api->ui_invalidate();
    }
}

static void vp_preload_persisted_cfg(void) {
    if (!s_api || !s_api->kv_open_self || !s_api->kv_get_i32)
        return;
    S5KvHandle h = s_api->kv_open_self();
    if (h == S5_KV_INVALID_HANDLE)
        return;
    int32_t v = 0;
    if (s_api->kv_get_i32(h, "_ui.1", &v) == S5_KV_OK)
        s_enabled = v ? 1 : 0;
    if (s_api->kv_get_i32(h, "_ui.2", &v) == S5_KV_OK) {
        if (v < 0) v = 0;
        if (v >= (int32_t)VP_BR_COUNT) v = (int32_t)(VP_BR_COUNT - 1u);
        s_br_idx = v;
    }
    if (s_api->kv_get_i32(h, "_ui.3", &v) == S5_KV_OK)
        s_og_en = v ? 1 : 0;
    if (s_api->kv_get_i32(h, "_ui.4", &v) == S5_KV_OK)
        s_alli_en = v ? 1 : 0;
    if (s_api->kv_get_i32(h, "_ui.8", &v) == S5_KV_OK)
        s_og_size = (int32_t)vp_og_clamp(v, VP_OG_SIZE_COUNT);
    if (s_api->kv_get_i32(h, "_ui.9", &v) == S5_KV_OK)
        s_og_br = (int32_t)vp_og_clamp(v, VP_OG_BR_COUNT);
    if (s_api->kv_get_i32(h, "_ui.10", &v) == S5_KV_OK)
        s_3k_en = v ? 1 : 0;
}

/* ========================= Plugin Entrypoint ========================= */

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api) {
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR)
        return -1;
    s_api              = api;
    s_enabled          = 1;
    s_br_idx           = VP_BR_200M; /* Conservative stock 200M default */
    s_og_en            = 1;
    s_alli_en          = 1;
    s_og_size          = 0;
    s_og_br            = 0;
    s_og_cur_size      = 0u;
    s_og_cur_br        = 0u;
    s_og_state         = VP_OG_OK;
    s_3k_en            = 0;
    s_3k_cur           = 0u;
    s_3k_state         = VP_3K_OK;
    s_3k_bad_va        = 0u;
    s_og_bad_va        = 0u;
    s_latched_br_idx   = (uint32_t)VP_BR_200M;
    s_deinited         = 0u;
    s_committed        = 0u;
    s_anchors_ok       = 0u;
    s_core_valid       = 0u;
    s_init_err         = VP_INIT_OK;
    s_fmt_applied      = 0u;
    s_hooks_ok         = 0u;
    s_live_kind        = VP_LIVE_SKIP;
    s_live_entries     = 0u;
    s_rec_max_upgraded = 0u;
    s_vp_lock          = 0u;
    s_active_cbs       = 0u;
    s_hk_limit         = S5_HOOK_INVALID_ID;
    s_hk_allow         = S5_HOOK_INVALID_ID;
    s_hk_menu          = S5_HOOK_INVALID_ID;
    s_hk_prof          = S5_HOOK_INVALID_ID;
    s_hk_rc12          = S5_HOOK_INVALID_ID;
    s_hk_bps           = S5_HOOK_INVALID_ID;
    s_next_limit       = 0;
    s_next_allow       = 0;
    s_next_menu        = 0;
    s_next_prof        = 0;
    s_next_rc12        = 0;
    s_next_bps         = 0;

    /* Teardown registration is MANDATORY before mutating any firmware RAM or hooks */
    if (api->struct_size < (uint32_t)(offsetof(S5CoreApi, register_deinit) + sizeof(api->register_deinit)) ||
        !api->register_deinit ||
        api->register_deinit(vp_on_deinit) != 0) {
        return -2;
    }

    /* Pre-load persisted KV settings before activating (compatible with "v_patch" KV namespace) */
    vp_preload_persisted_cfg();

    if (vp_verify_core_anchors()) {
        /* Prefill ALL 12 immutable profile & rc12 slots ONCE before installing hooks */
        if (!vp_prefill_immutable_tables()) {
            s_init_err = VP_INIT_ERR_PREFILL;
            s_core_valid = 0u;
            s5_dmb_sy();
        } else {
            /* Callbacks stay 100% inert (s_committed == 0) until all 6 hooks succeed atomically */
            if (api->hook_inline(VA_VP_REC_LIMIT, (void *)vp_hook_rec_limit, &s_hk_limit, (void **)&s_next_limit) == S5_HOOK_OK)
                s_hooks_ok++;
            if (api->hook_inline(VA_VP_QID_ALLOW, (void *)vp_hook_qid_allow, &s_hk_allow, (void **)&s_next_allow) == S5_HOOK_OK)
                s_hooks_ok++;
            if (api->hook_bl(VA_VP_MENU_COPY_BL,  (void *)vp_hook_menu_copy, &s_hk_menu,  (void **)&s_next_menu)  == S5_HOOK_OK)
                s_hooks_ok++;
            if (api->hook_inline(VA_VP_RCP_PROF,  (void *)vp_hook_rcp_prof,  &s_hk_prof,  (void **)&s_next_prof)  == S5_HOOK_OK)
                s_hooks_ok++;
            if (api->hook_inline(VA_VP_RCP_RC12,  (void *)vp_hook_rcp_rc12,  &s_hk_rc12,  (void **)&s_next_rc12)  == S5_HOOK_OK)
                s_hooks_ok++;
            if (api->hook_inline(VA_VP_REC_BPS,   (void *)vp_hook_rec_bps,   &s_hk_bps,   (void **)&s_next_bps)   == S5_HOOK_OK)
                s_hooks_ok++;

            if (s_hooks_ok == 6u) {
                s_committed = 1u;
                s5_dmb_sy();
                vp_update_latched_br();
                vp_sync_all_ram_state(s_enabled ? 0 : 1);
            } else {
                /* All-or-nothing rollback: clear s_core_valid BEFORE vp_on_deinit() so zero RAM
                 * writes occur and UI accurately reports hook failure instead of anchor mismatch! */
                s_init_err = VP_INIT_ERR_HOOK;
                s_core_valid = 0u;
                s5_dmb_sy();
                vp_on_deinit();
            }
        }
    }

    vp_write_log();

    S5UiHandle l1 = api->ui_add_l1_tab("视频解锁", FOURCC_VPAT);
    if (l1 < 0) {
        vp_on_deinit();
        return -10;
    }

    static const S5UiItemSpec items[10] = {
        {
            .plugin_fourcc = FOURCC_VPAT, .item_id = 1u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "视频规格与时长解锁",
            .ctx = &s_enabled, .get_val = vp_get_i32, .set_val = vp_set_enabled,
        },
        {
            .plugin_fourcc = FOURCC_VPAT, .item_id = 2u, .kind = S5_UI_ENUM,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "5.9K/OG 码率上限",
            .enum_labels = VP_BR_LABELS, .enum_count = VP_BR_COUNT,
            .ctx = &s_br_idx, .get_val = vp_get_i32, .set_val = vp_set_bitrate,
        },
        {
            .plugin_fourcc = FOURCC_VPAT, .item_id = 3u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "解锁 6K/5.4K OpenGate",
            .ctx = &s_og_en, .get_val = vp_get_i32, .set_val = vp_set_og_en,
        },
        {
            .plugin_fourcc = FOURCC_VPAT, .item_id = 4u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "解锁 4K 400M ALL-I",
            .ctx = &s_alli_en, .get_val = vp_get_i32, .set_val = vp_set_alli_en,
        },
        {
            .plugin_fourcc = FOURCC_VPAT, .item_id = 8u, .kind = S5_UI_ENUM,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "6K OG 超采输出",
            .enum_labels = VP_OG_SIZE_LABELS, .enum_count = VP_OG_SIZE_COUNT,
            .ctx = &s_og_size, .get_val = vp_get_i32, .set_val = vp_set_og_size,
            .help = "6K Open Gate 全幅读出后机内缩小输出（超采）\n"
                    "4.6K 4608×3072 / 4.2K 4224×2816 / 3.84K 3840×2560 / 2.88K 2880×1920\n"
                    "仅 59.94Hz 下的 6K OG 23.98p，需开启 OpenGate 解锁；改完重选一次录制质量",
        },
        {
            .plugin_fourcc = FOURCC_VPAT, .item_id = 9u, .kind = S5_UI_ENUM,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "6K OG 码率",
            .enum_labels = VP_OG_BR_LABELS, .enum_count = VP_OG_BR_COUNT,
            .ctx = &s_og_br, .get_val = vp_get_i32, .set_val = vp_set_og_br,
            .help = "只能调低 6K OG 的码率（原厂 200M）\n"
                    "缩小输出尺寸后可配合降低码率节省存储卡空间",
        },
        {
            .plugin_fourcc = FOURCC_VPAT, .item_id = 10u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "3K OG 59.94p",
            .ctx = &s_3k_en, .get_val = vp_get_i32, .set_val = vp_set_3k_en,
            .help = "全幅 3:2 像素合并读出，录 2880×1920 10-bit HEVC 200M\n"
                    "占用 C4K 59.94p 档位：开启后选该档即为 3K OG，C4K 59.94p 暂不可用\n"
                    "仅 59.94Hz；需开启视频解锁；改完重选一次录制质量",
        },
        {
            .plugin_fourcc = FOURCC_VPAT, .item_id = 5u, .kind = S5_UI_INFO,
            .flags = S5_UI_FLAG_HIGHLIGHT_ON,
            .label = "各帧率安全上限",
            .format_val = vp_fmt_caps,
        },
        {
            .plugin_fourcc = FOURCC_VPAT, .item_id = 6u, .kind = S5_UI_INFO,
            .flags = S5_UI_FLAG_HIGHLIGHT_ON | S5_UI_FLAG_LIVE,
            .refresh_ms = 500u,
            .label = "锚点与VBV2状态",
            .format_val = vp_fmt_status,
        },
        {
            .plugin_fourcc = FOURCC_VPAT, .item_id = 7u, .kind = S5_UI_ACTION,
            .label = "重新校验并刷新菜单",
            .on_action = vp_act_refresh,
        },
    };
    for (uint32_t i = 0u; i < 10u; ++i) {
        if (api->ui_register_item(l1, &items[i]) < 0) {
            vp_on_deinit();
            return -11;
        }
    }

    api->trace_push('V');
    api->log_str("[v_patch] unified video unlock + opt-in 5.9K/OG 250M/265M VBV2 plugin ready (default 200M)\n");
    return 0;
}
