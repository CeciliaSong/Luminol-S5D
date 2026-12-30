/* safefmt.s5p - camera "Format" keeps Luminol files (DC-S5D, MC801 V2.90)
 *
 * Hooks the BL at 0x063EAE94 inside the async card-format task (BL -> stock
 * format worker 0x063EACFA). With the menu item on, an SD-slot format with
 * mode_flags == 0 does not re-create the FAT. It deletes \DCIM and the
 * playback thumbnail cache, re-creates an empty \DCIM, and then runs the
 * same completion tail as the stock worker (status, unmount, remount,
 * notify, progress 100, callback, ring done). S5_DK.BIN, MODS\, LUT files
 * and S5_DEVKIT.CFG are left in place.
 *
 * Falls through to the stock worker (full format) when:
 *   item off, slot is not SD (2 = internal), mode_flags != 0,
 *   write-protect switch on (stock then reports 0xA601),
 *   check_drive fails (unformatted or damaged card: the user needs a real
 *   format there).
 * Returns an error and deletes nothing when:
 *   FS_PARSE_PATH fails or names another drive, a second format of the same
 *   slot is already running (0xA409), or \DCIM holds a folder 4 levels deep
 *   (0xA407). The stock tree walker 0x063E9BE8 keeps its per-level paths in a
 *   5-entry static table (0x08C95AF0 + slot*2880 + depth*576) with no bound
 *   check, so FS_RMTREE is only called after a folder-only pre-scan has shown
 *   the tree is at most 3 levels below \DCIM. Camera-made cards are 1 level.
 *
 * All firmware entry points are fingerprint-checked at init; on mismatch no
 * hook is installed and the menu item shows "未启用(固件不匹配)".
 * No FPU, no heap, stack well under 256 B (scan state lives in BSS).
 *
 * Credit: the idea and the analysis of the stock format worker, FS helpers
 * and the 0x063E9BE8 depth limit come from iamydp's safe-format plugin in
 * LumiMod/Luminol PR #13 (later withdrawn from that PR). Rewritten here in
 * the lean style.
 */
#include <stddef.h>
#include <stdint.h>
#include "s5_plugin_abi.h"
#include "generated/s5_redlines.h"
#include "common/s5_common.h"

#define FOURCC_SFMT      0x544D4653u /* "SFMT" */
#define COUNT_OF(a)      (sizeof(a) / sizeof((a)[0]))

#define CS_FMT_WORKER    0x063EAE94u /* BL 0x063EACFA */

#define FN_CHECK_DRIVE   0x0668794Bu /* (drive_ctx, 1) -> 0 if mounted and healthy */
#define FN_WP            0x064272F1u /* (slot) -> 1 if write-protected */
#define FN_PARSE_PATH    0x06426DA7u /* ("A:\\DCIM", &drv, &rel, &flag) */
#define FN_RMTREE        0x065D3DCBu
#define FN_MKDIR         0x065D3B3Fu
#define FN_UNLINK        0x065D3985u
#define FN_FIND_FIRST    0x065D3C73u
#define FN_FIND_CLOSE    0x065D3D63u
#define FN_UNMOUNT       0x06426F81u
#define FN_REMOUNT       0x063E374Bu
#define FN_NOTIFY        0x063EA1EBu
#define FN_RING_DONE     0x063EA801u

#define E_DIR_NOT_FOUND  0xA404u
#define E_NOT_FOUND      0xA405u
#define E_EXIST          0xA406u
#define E_TOO_DEEP       0xA407u /* synthetic */
#define E_BUSY           0xA409u /* synthetic */
#define E_BAD_PATH       0xA401u
#define E_EJECTED        0xA411u
#define E_NO_MORE        0xA508u
#define E_CANCELED       0xC102u

#define MAX_DEPTH        3u      /* deepest folder level allowed below \DCIM */
#define PATH_CAP         64u
#define MAX_FINDS        1024u

typedef struct {
    uint32_t field0;
    uint32_t ring_arg;
    uint32_t slot;        /* 0 = card 1 (A:), 1 = card 2 (B:), 2 = internal */
    void   (*cb)(void *);
    uint8_t  mode_flags;
    uint8_t  has_prog_cb;
} FmtJob;

typedef struct {
    uint16_t status;
    uint16_t progress;
} FmtRes;

typedef struct {
    const char *pattern;
    uint16_t    flags;      /* 3 = skip "." and ".." */
    uint16_t    max_count;
    uint32_t    reserved;
    void       *cb;
    void       *cb_ctx;
} FindSpec;

typedef void     (*fmt_fn)(void *job, void *res);
typedef uint32_t (*check_fn)(uint32_t drv_ctx, uint32_t mode);
typedef uint32_t (*wp_fn)(uint32_t slot);
typedef uint32_t (*parse_fn)(const char *path, uint32_t *drv, const char **rel, uint16_t *flag);
typedef uint32_t (*rmtree_fn)(uint32_t drv, const char *rel, uint32_t cont_err, uint64_t *bytes,
                              void *filter, void *cancel, uint32_t flags);
typedef uint32_t (*mkdir_fn)(uint32_t drv, const char *rel, uint32_t flags);
typedef uint32_t (*unlink_fn)(uint32_t drv, const char *rel, uint32_t force_ro, uint32_t mode, uint32_t flags);
typedef uint32_t (*find_first_fn)(uint32_t drv, const FindSpec *spec, uint32_t *hnd, void *buf,
                                  uint32_t *cnt, uint32_t rsv, uint32_t *extra);
typedef uint32_t (*find_close_fn)(uint32_t hnd, uint32_t extra);
typedef void     (*unmount_fn)(uint32_t slot);
typedef uint32_t (*remount_fn)(uint32_t drv_ctx, uint32_t slot);
typedef void     (*notify_fn)(uint32_t slot);
typedef void     (*ring_done_fn)(uint32_t ring_arg);

typedef struct { uint32_t va; uint8_t n; uint16_t hw[4]; } SfPrint;

/* First halfwords of every firmware entry point used (03_program.bin, V2.90). */
static const SfPrint s_prints[] = {
    { 0x063EAE94u, 2u, { 0xF7FFu, 0xFF31u } },                   /* BL fmt worker */
    { 0x063EACFAu, 4u, { 0xE92Du, 0x4FF8u, 0xF8D0u, 0x800Cu } }, /* fmt worker */
    { 0x065D3DCAu, 4u, { 0xE92Du, 0x4FF0u, 0xB0FFu, 0x4682u } }, /* RMTREE */
    { 0x065D3B3Eu, 4u, { 0xB5F0u, 0x4606u, 0x4836u, 0xB0FBu } }, /* MKDIR */
    { 0x065D3984u, 4u, { 0xE92Du, 0x43F0u, 0x4680u, 0x48A4u } }, /* UNLINK */
    { 0x065D3C72u, 4u, { 0xE92Du, 0x4FFFu, 0x48EEu, 0xB0FFu } }, /* FIND_FIRST */
    { 0x065D3D62u, 4u, { 0x4AB3u, 0xB500u, 0xB0FBu, 0x7812u } }, /* FIND_CLOSE */
    { 0x06426DA6u, 4u, { 0xE92Du, 0x41F0u, 0x2400u, 0x461Du } }, /* PARSE_PATH */
    { 0x0668794Au, 4u, { 0xB570u, 0xF24Au, 0x4601u, 0xB380u } }, /* CHECK_DRIVE */
    { 0x064272F0u, 4u, { 0xB508u, 0x2100u, 0x4A22u, 0x9100u } }, /* WP */
    { 0x06426F80u, 4u, { 0xE92Du, 0x41F0u, 0x4606u, 0x48B5u } }, /* UNMOUNT */
    { 0x063E374Au, 4u, { 0xE92Du, 0x4FF3u, 0x460Du, 0x480Du } }, /* REMOUNT */
    { 0x063EA1EAu, 4u, { 0xB508u, 0x4669u, 0xF7FFu, 0xFFEBu } }, /* NOTIFY */
    { 0x063EA800u, 4u, { 0x4AFEu, 0xF852u, 0x1020u, 0x1C49u } }, /* RING_DONE */
};

/* Folder-only depth scan state (one per SD slot). */
typedef struct {
    char     path[PATH_CAP];
    uint16_t visited;       /* subfolders of this folder already descended into */
} ScanFrame;

typedef struct {
    ScanFrame stk[MAX_DEPTH + 1u];
    uint32_t  skip;         /* callback: subfolders to skip before the next one */
    uint32_t  seen;
    uint32_t  dirs;         /* folders found in total (logged) */
    uint8_t   found;
    uint8_t   overflow;
    char      child[PATH_CAP];
} Scan;

static const S5CoreApi *s_api;
static fmt_fn           s_next_fmt;
static S5HookId         s_hk = S5_HOOK_INVALID_ID;
static int32_t          s_on = 1;
static uint8_t          s_fw_ok;
static uint32_t         s_busy[2];
static Scan             s_scan[2];

/* ========================= helpers ========================= */

/* Card-removal codes from the low-level driver, mapped like the stock worker. */
static uint32_t norm_err(uint32_t rc) {
    if (rc != 0u && (rc >> 12) != 0xAu) {
        uint32_t low = rc & 0x3Fu;
        if (low == 0x0Cu || low == 0x0Du) return E_EJECTED;
    }
    return rc;
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* dst = a + "\" + b; 0 if it would not fit. */
static int join(char *dst, const char *a, const char *b) {
    uint32_t n = 0u;
    for (; *a; ++a) { if (n + 1u >= PATH_CAP) return 0; dst[n++] = *a; }
    if (n + 1u >= PATH_CAP) return 0;
    dst[n++] = '\\';
    for (; *b; ++b) { if (n + 1u >= PATH_CAP) return 0; dst[n++] = *b; }
    dst[n] = '\0';
    return 1;
}

/* FS_FIND_FIRST record: name at +0x0D (may carry a path; take the part after
 * the last '\'), 8.3 name at +0, attributes at +0x58 (0x10 = folder). */
static int find_cb(const uint8_t *rec, const uint32_t *info) {
    Scan *sc = (Scan *)(uintptr_t)info[1];
    if ((rd32(rec + 0x58u) & 0x10u) == 0u) return 1;
    const char *s = (const char *)(rec + 0x0Du), *leaf = s;
    for (uint32_t i = 0u; i < 63u && s[i]; ++i)
        if (s[i] == '\\') leaf = s + i + 1u;
    if (!leaf[0]) leaf = (const char *)rec;
    if (leaf[0] == '.' && (leaf[1] == '\0' || (leaf[1] == '.' && leaf[2] == '\0'))) return 1;
    if (sc->seen++ < sc->skip) return 1;
    uint32_t n = 0u;
    while (leaf[n] && n + 1u < PATH_CAP) { sc->child[n] = leaf[n]; ++n; }
    sc->child[n] = '\0';
    sc->overflow = leaf[n] ? 1u : 0u;
    sc->found = 1u;
    return 0; /* stop: the caller descends into it */
}

/* Iterative walk over folders only. 0 if every folder under \DCIM is at most
 * MAX_DEPTH levels down (or \DCIM is missing), else an error. Deletes nothing. */
static uint32_t scan_depth(uint32_t slot, uint32_t drv) {
    find_first_fn ff = (find_first_fn)(uintptr_t)FN_FIND_FIRST;
    find_close_fn fc = (find_close_fn)(uintptr_t)FN_FIND_CLOSE;
    Scan *sc = &s_scan[slot];
    static const char k_dcim[] = "\\DCIM";
    for (uint32_t i = 0u; i < sizeof(k_dcim); ++i) sc->stk[0].path[i] = k_dcim[i];
    sc->stk[0].visited = 0u;
    sc->dirs = 0u;
    uint32_t sp = 1u;

    for (uint32_t finds = 0u; sp > 0u; ++finds) {
        if (finds >= MAX_FINDS) return E_TOO_DEEP;
        ScanFrame *cur = &sc->stk[sp - 1u];
        char pat[PATH_CAP];
        if (!join(pat, cur->path, "*")) return E_TOO_DEEP;

        sc->skip = cur->visited; sc->seen = 0u; sc->found = 0u; sc->overflow = 0u;
        sc->child[0] = '\0';
        FindSpec spec = { pat, 3u, 0u, 0u, (void *)(uintptr_t)find_cb, sc };
        uint32_t hnd = 0u, cnt = 0u, extra = 0u;
        uint32_t rc = norm_err(ff(drv, &spec, &hnd, 0, &cnt, 0u, &extra));
        if (hnd) (void)fc(hnd, extra);

        if (rc == E_EJECTED) return rc;
        if (!sc->found) {
            if (rc != 0u && rc != E_NO_MORE && rc != E_DIR_NOT_FOUND && rc != E_NOT_FOUND)
                return rc;
            sp--;                       /* no more subfolders here */
            continue;
        }
        /* The callback stopped at subfolder #visited; it is one level below cur. */
        if (sp - 1u >= MAX_DEPTH) return E_TOO_DEEP;
        sc->dirs++;
        ScanFrame *nx = &sc->stk[sp];
        if (sc->overflow || !sc->child[0]) return E_TOO_DEEP;
        if (!join(nx->path, cur->path, sc->child)) return E_TOO_DEEP;
        cur->visited++;
        nx->visited = 0u;
        sp++;
    }
    return 0u;
}

static void log_run(uint32_t slot, const char *what, uint32_t rc, uint32_t dirs) {
    char m[80];
    uint32_t p = 0u;
    s5_str_append(m, &p, sizeof(m), "[safefmt] card ");
    s5_str_append_ch(m, &p, sizeof(m), (char)('1' + slot));
    s5_str_append(m, &p, sizeof(m), ": ");
    s5_str_append(m, &p, sizeof(m), what);
    s5_str_append(m, &p, sizeof(m), ", folders ");
    s5_str_append_u32(m, &p, sizeof(m), dirs);
    s5_str_append(m, &p, sizeof(m), ", rc=0x");
    s5_str_append_hex16(m, &p, sizeof(m), (uint16_t)rc);
    s5_str_append_ch(m, &p, sizeof(m), '\n');
    s_api->log_str(m);
}

/* ========================= hook ========================= */

static void finish(const FmtJob *job, FmtRes *res) {
    res->progress = 100u;
    if (res->status != E_CANCELED && job->cb) job->cb(res);
    ((ring_done_fn)(uintptr_t)FN_RING_DONE)(job->ring_arg);
}

static void hk_fmt(void *job_raw, void *res_raw) {
    const FmtJob *job = (const FmtJob *)job_raw;
    FmtRes *res = (FmtRes *)res_raw;
    uint32_t slot = job ? job->slot : 2u;

    if (!res || !__atomic_load_n(&s_on, __ATOMIC_ACQUIRE) || slot > 1u || job->mode_flags != 0u) {
        s_next_fmt(job_raw, res_raw);
        return;
    }
    if (__atomic_exchange_n(&s_busy[slot], 1u, __ATOMIC_ACQ_REL) != 0u) {
        res->status = (uint16_t)E_BUSY;
        log_run(slot, "busy", E_BUSY, 0u);
        finish(job, res);
        return;
    }

    uint32_t drive_ctx = 0x8C2C41C0u + slot * 0x00120F10u + 0x00098ED8u;
    if (((wp_fn)(uintptr_t)FN_WP)(slot) == 1u ||
        norm_err(((check_fn)(uintptr_t)FN_CHECK_DRIVE)(drive_ctx, 1u)) != 0u) {
        log_run(slot, "stock format (protected or unreadable card)", 0u, 0u);
        s_next_fmt(job_raw, res_raw);
        __atomic_store_n(&s_busy[slot], 0u, __ATOMIC_RELEASE);
        return;
    }

    static const char *const k_path[2] = { "A:\\DCIM", "B:\\DCIM" };
    uint32_t drv = 0u, status;
    const char *rel = 0;
    uint16_t flag = 0u;
    uint32_t prc = norm_err(((parse_fn)(uintptr_t)FN_PARSE_PATH)(k_path[slot], &drv, &rel, &flag));
    if (prc != 0u || drv != drive_ctx) {
        status = prc ? prc : E_BAD_PATH;    /* never fall back to a full wipe here */
    } else {
        status = scan_depth(slot, drv);
        if (status == 0u) {
            uint64_t bytes = 0u;
            uint32_t rc = norm_err(((rmtree_fn)(uintptr_t)FN_RMTREE)(drv, "\\DCIM", 1u, &bytes, 0, 0, 0u));
            if (rc != 0u && rc != E_DIR_NOT_FOUND && rc != E_NOT_FOUND) status = rc;
        }
        if (status == 0u) {
            uint32_t rc = norm_err(((mkdir_fn)(uintptr_t)FN_MKDIR)(drv, "\\DCIM", 0u));
            if (rc != 0u && rc != E_EXIST) status = rc;
        }
        if (status == 0u)
            (void)((unlink_fn)(uintptr_t)FN_UNLINK)(drv, "\\PRIVATE\\PANA_GRP\\PAVC\\LUMIX\\CACHE.DAT", 1u, 1u, 0u);
    }

    /* Stock worker completion tail. */
    res->status = (uint16_t)status;
    ((unmount_fn)(uintptr_t)FN_UNMOUNT)(slot);
    uint32_t mrc = norm_err(((remount_fn)(uintptr_t)FN_REMOUNT)(drive_ctx, slot));
    if (mrc != 0u) res->status = (uint16_t)mrc;
    else ((notify_fn)(uintptr_t)FN_NOTIFY)(slot);

    log_run(slot, status == 0u ? "DCIM cleared" : "kept card as is", res->status, s_scan[slot].dirs);
    __atomic_store_n(&s_busy[slot], 0u, __ATOMIC_RELEASE);
    finish(job, res);
}

/* ========================= init ========================= */

static int fw_verify(void) {
    if (s5_addr_is_protected(CS_FMT_WORKER, 4u)) return 0;
    for (uint32_t i = 0u; i < COUNT_OF(s_prints); ++i) {
        const SfPrint *p = &s_prints[i];
        const volatile uint16_t *m = (const volatile uint16_t *)(uintptr_t)p->va;
        for (uint32_t k = 0u; k < p->n; ++k)
            if (m[k] != p->hw[k]) return 0;
    }
    return 1;
}

static void sf_on_deinit(void) {
    __atomic_store_n(&s_on, 0, __ATOMIC_RELEASE);
    if (s_hk != S5_HOOK_INVALID_ID) {
        (void)s_api->hook_remove(s_hk);
        s_hk = S5_HOOK_INVALID_ID;
    }
}

static const char *const NA_LABELS[] = { S5_L("Off: firmware mismatch", "固件版本不符，未启用") };

static int32_t get_on(void *ctx) { (void)ctx; return s_fw_ok ? s_on : 0; }
static void set_on(void *ctx, int32_t v) {
    (void)ctx;
    if (s_fw_ok) __atomic_store_n(&s_on, v ? 1 : 0, __ATOMIC_RELEASE);
}

__attribute__((section(".text.s5_plugin_init")))
int s5_plugin_init(const S5CoreApi *api) {
    if (!api || api->abi_major != S5_PLUGIN_ABI_MAJOR ||
        api->struct_size < (uint32_t)(offsetof(S5CoreApi, register_deinit) + sizeof(api->register_deinit)) ||
        !api->register_deinit || !api->hook_bl || !api->hook_remove || !api->log_str)
        return -1;
    s_api = api;
    s_on = 1;
    s_busy[0] = s_busy[1] = 0u;
    s_fw_ok = fw_verify() ? 1u : 0u;

    if (api->register_deinit(sf_on_deinit) != 0)
        return -2;
    if (s_fw_ok &&
        api->hook_bl(CS_FMT_WORKER, (void *)hk_fmt, &s_hk, (void **)&s_next_fmt) != S5_HOOK_OK) {
        s_hk = S5_HOOK_INVALID_ID;
        s_fw_ok = 0u;
    }

    S5UiHandle l1 = api->ui_add_l1_tab(S5_L("Format", "格式化"), FOURCC_SFMT);
    if (l1 < 0) return -10;
    static S5UiItemSpec item = {
            .plugin_fourcc = FOURCC_SFMT, .item_id = 1u, .kind = S5_UI_TOGGLE,
            .flags = S5_UI_FLAG_PERSIST | S5_UI_FLAG_HIGHLIGHT_ON,
            .label = S5_L("Keep Luminol on Format", "格式化时保留 Luminol"),
            .ctx = 0, .get_val = get_on, .set_val = set_on,
            .help = S5_L("Format deletes only photos and videos and keeps Luminol. OFF: full format.",
                         "格式化时仅删除照片和视频，保留 Luminol、插件和设置。OFF：完整格式化。"),
    };
    if (!s_fw_ok) {
        item.kind = S5_UI_ENUM;
        item.enum_labels = NA_LABELS;
        item.enum_count = 1u;
    }
    if (api->ui_register_item(l1, &item) < 0)
        return -11;

    api->log_str(s_fw_ok ? "[safefmt] format keeps Luminol files\n"
                         : "[safefmt] fingerprint mismatch: inactive, format is stock\n");
    return 0;
}
