/* Strictly Explicit LIST.TXT Multi-Plugin Relocatable Loader ("S5P1")
 *
 * Rules enforced:
 *   1. Reads ONLY A:\MODS\LIST.TXT (fallback B:\MODS\LIST.TXT).
 *   2. NEVER auto-scans directories: a .s5p file NOT listed in LIST.TXT is NEVER loaded!
 *   3. Loads, relocates (R_ARM_ABS32), CRC32-verifies, I-Cache-syncs, and calls
 *      s5_plugin_init(core_api) in the EXACT line order of LIST.TXT.
 *   4. A corrupted/missing entry is recorded as failed and skipped without blocking valid mods.
 *   5. 3-Segment Best-Fit Coalescing Free-Span Allocator (zero-malloc, zero middle-hole leaks
 *      on DevLink hot-unload / hot-reload). Reuses Core's 16 KiB 64B-aligned DMA buffer.
 */
#include "s5_plugin_abi.h"
#include "s5_sdk.h"
#include "s5_ui_abi.h"
#include "common/s5_bits.h"
#include "s5_prof.h"
#include "s5_resume.h"

#define S5_LEDGER_MAGIC     0x474C5053u /* "SPLG" */
#define S5_ARENA_MAX_SPANS  32u         /* >= S5_PLUGIN_MAX_COUNT + S5_PLUGIN_ARENA_SEG_COUNT */

S5PluginLedger g_plugin_ledger;

typedef struct {
    uint32_t base;
    uint32_t size;
    uint8_t  seg_idx;
    uint8_t  used;
    uint8_t  pad[2];
} S5FreeSpan;

typedef struct {
    uint32_t            load_base;
    uint32_t            alloc_size; /* 128B-aligned reserved capacity for zero-leak hot-reload reuse */
    uint8_t             seg_idx;
    uint8_t             active;
    uint8_t             pad[2];
    s5_plugin_deinit_fn deinit_fn;
} S5PluginSlotMeta;

static const S5CoreApi *s_core_api = 0;
static char             s_list_buf[2048];
static S5FreeSpan       s_free_spans[S5_ARENA_MAX_SPANS];
static S5PluginSlotMeta s_slot_meta[S5_PLUGIN_MAX_COUNT];
static int32_t          s_loading_slot = -1;
static uint32_t         s_file_id[S5_PLUGIN_MAX_COUNT][2]; /* boot: size and directory time from MODS */
static uint8_t          s_keep_held;  /* top of Arena 1 holds the kept files (s5_resume.c) */
static uint16_t         s_load_ms[S5_PLUGIN_MAX_COUNT]; /* boot: read + init time of each plugin */

/* In-camera plugin switch: every plugin line of LIST.TXT, enabled or "#"-commented, in file order */
typedef struct {
    char    name[S5_PLUGIN_NAME_MAX];
    uint8_t boot_on;   /* listed (not commented) at power-on */
    uint8_t want_on;   /* state to write back to LIST.TXT */
    uint8_t unload;    /* hot-unload requested from the menu */
    uint8_t pad;
} S5PlgListEnt;
static S5PlgListEnt     s_lst[S5_PLG_LIST_MAX];
static uint32_t         s_lst_cnt = 0u;
static volatile uint8_t s_lst_dirty = 0u;
static volatile uint8_t s_lst_unload_pending = 0u;
static char             s_list_out[2304];

/* ============================================================================
 * 3-Segment Best-Fit Coalescing RWX Arena Allocator (1,012 KiB Total)
 *   - Arena 0: 0x07205000..0x07266FFF (392 KiB)
 *   - Arena 1: 0x07140000..0x071BFFFF (512 KiB; 0x071C0000..0x071FFFFF reserved for DevLink RX)
 *   - Arena 2: 0x070DD000..0x070F7FFF (108 KiB)
 * ============================================================================ */

static void plg_reset_arenas(void) {
    for (uint32_t i = 0u; i < S5_ARENA_MAX_SPANS; ++i) {
        s_free_spans[i].base    = 0u;
        s_free_spans[i].size    = 0u;
        s_free_spans[i].seg_idx = 0u;
        s_free_spans[i].used    = 0u;
    }

    s_free_spans[0].base    = S5_PLUGIN_ARENA_ADDR;
    s_free_spans[0].size    = S5_PLUGIN_ARENA_SIZE;
    s_free_spans[0].seg_idx = 0u;
    s_free_spans[0].used    = 1u;

    s_free_spans[1].base    = S5_PLUGIN_ARENA1_ADDR;
    s_free_spans[1].size    = S5_PLUGIN_ARENA1_SIZE;
    s_free_spans[1].seg_idx = 1u;
    s_free_spans[1].used    = 1u;

    s_keep_held = s5_keep_active() ? 1u : 0u;
    if (s_keep_held) s_free_spans[1].size -= S5_KEEP_SIZE;

    s_free_spans[2].base    = S5_PLUGIN_ARENA2_ADDR;
    s_free_spans[2].size    = S5_PLUGIN_ARENA2_SIZE;
    s_free_spans[2].seg_idx = 2u;
    s_free_spans[2].used    = 1u;
}

static void plg_arena_free(uint32_t base, uint32_t size, uint8_t seg_idx);

static int plg_arena_alloc(uint32_t req_bytes, uint32_t *out_base,
                           uint8_t *out_seg, uint32_t *out_alloc_sz) {
    uint32_t need = (req_bytes + 127u) & ~127u;
    if (need == 0u) need = 128u;

    int best_idx = -1;
    uint32_t best_size = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < S5_ARENA_MAX_SPANS; ++i) {
        if (!s_free_spans[i].used || s_free_spans[i].size < need)
            continue;
        if (s_free_spans[i].size < best_size) {
            best_size = s_free_spans[i].size;
            best_idx  = (int)i;
        }
    }
    if (best_idx < 0) {
        if (!s_keep_held)
            return -1;
        /* Plugins come first: give up the kept files and try once more. */
        s_keep_held = 0u;
        s5_keep_release();
        plg_arena_free(S5_KEEP_ADDR, S5_KEEP_SIZE, 1u);
        return plg_arena_alloc(req_bytes, out_base, out_seg, out_alloc_sz);
    }

    S5FreeSpan *sp = &s_free_spans[best_idx];
    uint32_t base  = sp->base;
    uint8_t  seg   = sp->seg_idx;
    sp->base += need;
    sp->size -= need;
    if (sp->size == 0u)
        sp->used = 0u;

    if (out_base)     *out_base     = base;
    if (out_seg)      *out_seg      = seg;
    if (out_alloc_sz) *out_alloc_sz = need;
    return (int)seg;
}

static void plg_arena_free(uint32_t base, uint32_t size, uint8_t seg_idx) {
    if (base == 0u || size == 0u || seg_idx >= S5_PLUGIN_ARENA_SEG_COUNT)
        return;

    uint32_t end = base + size;
    int left_idx  = -1;
    int right_idx = -1;

    for (uint32_t i = 0u; i < S5_ARENA_MAX_SPANS; ++i) {
        if (!s_free_spans[i].used || s_free_spans[i].seg_idx != seg_idx)
            continue;
        if (s_free_spans[i].base + s_free_spans[i].size == base)
            left_idx = (int)i;
        else if (end == s_free_spans[i].base)
            right_idx = (int)i;
    }

    if (left_idx >= 0 && right_idx >= 0) {
        s_free_spans[left_idx].size += size + s_free_spans[right_idx].size;
        s_free_spans[right_idx].used = 0u;
        s_free_spans[right_idx].size = 0u;
        return;
    }
    if (left_idx >= 0) {
        s_free_spans[left_idx].size += size;
        return;
    }
    if (right_idx >= 0) {
        s_free_spans[right_idx].base  = base;
        s_free_spans[right_idx].size += size;
        return;
    }

    for (uint32_t i = 0u; i < S5_ARENA_MAX_SPANS; ++i) {
        if (!s_free_spans[i].used) {
            s_free_spans[i].base    = base;
            s_free_spans[i].size    = size;
            s_free_spans[i].seg_idx = seg_idx;
            s_free_spans[i].used    = 1u;
            return;
        }
    }
}

uint32_t s5_plugin_arena_free_bytes(void) {
    uint32_t free_b = s_keep_held ? S5_KEEP_SIZE : 0u; /* available on demand */
    for (uint32_t i = 0u; i < S5_ARENA_MAX_SPANS; ++i) {
        if (s_free_spans[i].used)
            free_b += s_free_spans[i].size;
    }
    return free_b;
}

static void plg_recalc_ledger_counts(void) {
    uint8_t loaded = 0u;
    uint8_t failed = 0u;
    for (uint32_t i = 0u; i < g_plugin_ledger.listed_count; ++i) {
        uint8_t st = g_plugin_ledger.records[i].status;
        if (st == S5_PLG_OK) loaded++;
        else if (st != S5_PLG_UNLOADED) failed++;
    }
    g_plugin_ledger.loaded_count = loaded;
    g_plugin_ledger.failed_count = failed;

    uint32_t free_b = s5_plugin_arena_free_bytes();
    g_plugin_ledger.arena_used_bytes = (free_b <= S5_PLUGIN_ARENA_TOTAL_SIZE)
        ? (S5_PLUGIN_ARENA_TOTAL_SIZE - free_b) : 0u;
}

int s5_plugin_register_deinit(s5_plugin_deinit_fn deinit_fn) {
    if (s_loading_slot < 0 || (uint32_t)s_loading_slot >= S5_PLUGIN_MAX_COUNT)
        return S5_ERR_INVAL;
    s_slot_meta[s_loading_slot].deinit_fn = deinit_fn;
    return S5_OK;
}

static uint32_t plg_crc32_update(uint32_t crc, const uint8_t *buf, uint32_t len) {
    return s5_crc32_update(crc, buf, len);
}

static uint32_t plg_strlen(const char *s) {
    uint32_t n = 0u;
    while (s[n]) n++;
    return n;
}

static int plg_streq_ci(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a;
        char cb = (*b >= 'a' && *b <= 'z') ? (char)(*b - 32) : *b;
        if (ca != cb) return 0;
        a++; b++;
    }
    return (*a == '\0' && *b == '\0');
}

static void plg_strcpy_lim(char *dst, const char *src, uint32_t max_len) {
    uint32_t i = 0u;
    while (i + 1u < max_len && src[i]) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

void s5_plugin_trace_clear(void) {
    g_plugin_ledger.trace_len = 0u;
    for (uint32_t i = 0u; i < S5_PLUGIN_TRACE_MAX; ++i)
        g_plugin_ledger.trace_buf[i] = '\0';
}

void s5_plugin_trace_push(char tag) {
    if (g_plugin_ledger.trace_len + 1u < S5_PLUGIN_TRACE_MAX) {
        g_plugin_ledger.trace_buf[g_plugin_ledger.trace_len++] = tag;
        g_plugin_ledger.trace_buf[g_plugin_ledger.trace_len] = '\0';
    }
}

void s5_plugin_mgr_init(const S5CoreApi *api) {
    s_core_api = api;
    s_loading_slot = -1;
    uint8_t *p = (uint8_t *)&g_plugin_ledger;
    for (uint32_t i = 0u; i < sizeof(g_plugin_ledger); ++i) p[i] = 0u;
    uint8_t *m = (uint8_t *)s_slot_meta;
    for (uint32_t i = 0u; i < sizeof(s_slot_meta); ++i) m[i] = 0u;
    plg_reset_arenas();
    g_plugin_ledger.magic = S5_LEDGER_MAGIC;
}

/* Reads the whole .s5p into the DevLink staging buffer in one sequential pass (nothing else uses
 * the buffer while the list loads), then splits it in RAM. Reading header, payload and relocation
 * table separately ended in unaligned partial-sector reads: 10 plugins took ~210 ms that way
 * against ~86 ms in one pass (DC-S5D, UHS-I card). */
static int plg_load_one(uint8_t drive_idx, uint8_t slot_idx, const char *name,
                        S5PluginRecord *rec) {
    plg_strcpy_lim(rec->name, name, S5_PLUGIN_NAME_MAX);
    rec->status = S5_PLG_ERR_OPEN;

    /* Build path "A:\MODS\<name>" or "B:\MODS\<name>" */
    char path[64];
    path[0] = (drive_idx == 0u) ? 'A' : 'B';
    path[1] = ':'; path[2] = '\\'; path[3] = 'M'; path[4] = 'O'; path[5] = 'D'; path[6] = 'S'; path[7] = '\\';
    plg_strcpy_lim(path + 8, name, sizeof(path) - 8u);

    uint32_t file_len = 0u;
#ifdef S5_HOST_TEST
    static uint8_t s_host_stage[S5_DEVLINK_STAGE_SIZE];
    const uint8_t *file = s_host_stage;
#else
    const uint8_t *file = (const uint8_t *)(uintptr_t)S5_DEVLINK_STAGE_ADDR;
#endif
    const uint32_t *id = s_file_id[slot_idx];
    file_len = s5_keep_get(path, id[0], id[1], (void *)(uintptr_t)file, S5_DEVLINK_STAGE_SIZE);
    int from_card = (file_len == 0u);
    if (from_card &&
        s5_file_read_all(path, (void *)(uintptr_t)file, S5_DEVLINK_STAGE_SIZE, &file_len) != S5_OK)
        return -1;

    S5PluginHeader hdr;
    if (file_len < sizeof(hdr)) {
        rec->status = S5_PLG_ERR_HDR;
        return -1;
    }
    __builtin_memcpy(&hdr, file, sizeof(hdr));

    if (hdr.magic != S5_PLUGIN_HDR_MAGIC ||
        hdr.abi_major != S5_PLUGIN_ABI_MAJOR ||
        hdr.payload_size == 0u ||
        (hdr.payload_size & 3u) != 0u ||
        hdr.entry_off >= hdr.payload_size ||
        !(hdr.entry_off & 1u) ||
        hdr.reloc_count > 2048u) {
        rec->status = S5_PLG_ERR_HDR;
        return -1;
    }

    if (hdr.payload_size > S5_PLUGIN_ARENA_TOTAL_SIZE ||
        hdr.bss_size > S5_PLUGIN_ARENA_TOTAL_SIZE - hdr.payload_size) {
        rec->status = S5_PLG_ERR_OOM;
        return -1;
    }

    uint32_t reloc_bytes = hdr.reloc_count * 4u;
    uint32_t image_bytes = hdr.payload_size + hdr.bss_size;
    if (file_len - sizeof(hdr) < hdr.payload_size ||
        file_len - sizeof(hdr) - hdr.payload_size < reloc_bytes) {
        rec->status = S5_PLG_ERR_HDR;
        return -1;
    }
    /* Need space for max(image_bytes, payload_size + reloc_bytes) inside chosen arena segment */
    uint32_t peak_bytes = (hdr.payload_size + reloc_bytes > image_bytes)
                            ? (hdr.payload_size + reloc_bytes) : image_bytes;
    uint32_t load_base  = 0u;
    uint32_t alloc_size = 0u;
    uint8_t  seg_idx    = 0u;
    if (plg_arena_alloc(peak_bytes, &load_base, &seg_idx, &alloc_size) < 0) {
        rec->status = S5_PLG_ERR_OOM;
        return -1;
    }

    uint8_t *dst = (uint8_t *)(uintptr_t)load_base;
    /* Payload and relocation table are contiguous in the file and in RAM (table wiped with .bss) */
    __builtin_memcpy(dst, file + sizeof(hdr), hdr.payload_size + reloc_bytes);
    uint32_t *relocs = (uint32_t *)(uintptr_t)(load_base + hdr.payload_size);

    /* Verify IEEE CRC32 over [payload || relocs] BEFORE mutating words! */
    uint32_t crc = 0xFFFFFFFFu;
    crc = plg_crc32_update(crc, dst, hdr.payload_size);
    if (reloc_bytes > 0u)
        crc = plg_crc32_update(crc, (const uint8_t *)relocs, reloc_bytes);
    crc = ~crc;
    if (crc != hdr.crc32) {
        plg_arena_free(load_base, alloc_size, seg_idx);
        rec->status = S5_PLG_ERR_CRC;
        return -1;
    }
    if (from_card && file_len == id[0])
        s5_keep_put(path, id[0], id[1], file);

    /* Validate & apply R_ARM_ABS32 relocations (all offsets must be 4B-aligned within payload) */
    for (uint32_t i = 0u; i < hdr.reloc_count; ++i) {
        uint32_t r_off = relocs[i];
        if ((r_off & 3u) != 0u || r_off + 4u > hdr.payload_size) {
            plg_arena_free(load_base, alloc_size, seg_idx);
            rec->status = S5_PLG_ERR_RELOC;
            return -1;
        }
        uint32_t *word = (uint32_t *)(uintptr_t)(load_base + r_off);
        *word += load_base;
    }

    /* Zero .bss (also wipes the temporary reloc table!) */
    uint32_t clear_tail = (hdr.bss_size > reloc_bytes) ? hdr.bss_size : reloc_bytes;
    __builtin_memset(dst + hdr.payload_size, 0, clear_tail);

    s5_icache_sync_smp(load_base, image_bytes);

    rec->load_base    = load_base;
    rec->payload_size = hdr.payload_size;
    rec->bss_size     = hdr.bss_size;
    rec->crc32        = crc;

    s_slot_meta[slot_idx].load_base  = load_base;
    s_slot_meta[slot_idx].alloc_size = alloc_size;
    s_slot_meta[slot_idx].seg_idx    = seg_idx;
    s_slot_meta[slot_idx].active     = 1u;
    s_slot_meta[slot_idx].deinit_fn  = 0;

    s_loading_slot = (int32_t)slot_idx;
    s5_hook_set_loading_owner((int32_t)slot_idx);
    s5_ui_set_loading_owner((int32_t)slot_idx);
    s5_kv_set_loading_owner(name);
    s5_heap_set_loading_owner((int32_t)slot_idx);
    s5_photo_set_loading_owner((int32_t)slot_idx);
    s5_key_set_loading_owner((int32_t)slot_idx);
    s5_plugin_init_fn init_fn = (s5_plugin_init_fn)(uintptr_t)(load_base + hdr.entry_off);
    int rc = init_fn(s_core_api);
    s5_key_set_loading_owner(-1);
    s5_photo_set_loading_owner(-1);
    s5_heap_set_loading_owner(-1);
    s5_kv_set_loading_owner(0);
    s5_ui_set_loading_owner(-1);
    s5_hook_set_loading_owner(-1);
    s_loading_slot = -1;
    rec->init_rc = rc;
    if (rc != 0) {
        /* P0-05: invoke registered deinit() rollback before tearing down hooks/UI/heap */
        if (s_slot_meta[slot_idx].deinit_fn) {
            s5_plugin_deinit_fn fn = s_slot_meta[slot_idx].deinit_fn;
            s_slot_meta[slot_idx].deinit_fn = 0;
            fn();
        }
        s5_key_release_owner((int32_t)slot_idx);
        s5_photo_release_owner((int32_t)slot_idx);
        (void)s5_hook_remove_owner((int32_t)slot_idx);
        s5_ui_rollback_owner((int32_t)slot_idx);
        (void)s5_heap_free_owner((int32_t)slot_idx);
        __builtin_memset((void *)(uintptr_t)load_base, 0, alloc_size);
        s5_icache_sync_smp(load_base, alloc_size);
        plg_arena_free(load_base, alloc_size, seg_idx);
        s_slot_meta[slot_idx].load_base  = 0u;
        s_slot_meta[slot_idx].alloc_size = 0u;
        s_slot_meta[slot_idx].active     = 0u;
        s_slot_meta[slot_idx].deinit_fn  = 0;
        rec->status = S5_PLG_ERR_INIT;
        return -1;
    }
    rec->status = S5_PLG_OK;
    return 0;
}

/* First token of one LIST.TXT line. Returns 1 for a plugin entry: a plain name, or a "#" line
 * whose first token ends in ".s5p" (*commented = 1). Rejects paths and "..". */
static int plg_list_line_token(const char *buf, uint32_t a, uint32_t b, char *out, int *commented) {
    while (a < b && (buf[a] == ' ' || buf[a] == '\t')) a++;
    if (a >= b) return 0;
    *commented = 0;
    if (buf[a] == '#') {
        *commented = 1;
        while (a < b && (buf[a] == '#' || buf[a] == ' ' || buf[a] == '\t')) a++;
    }
    uint32_t e = a;
    while (e < b && buf[e] != ' ' && buf[e] != '\t' && buf[e] != '#') e++;
    uint32_t n = e - a;
    if (n == 0u || n >= S5_PLUGIN_NAME_MAX) return 0;
    for (uint32_t i = 0u; i < n; ++i) {
        char c = buf[a + i];
        if (c == '/' || c == '\\' || c == ':') return 0;
        if (c == '.' && i + 1u < n && buf[a + i + 1u] == '.') return 0;
        out[i] = c;
    }
    out[n] = '\0';
    if (*commented) {
        if (n < 5u) return 0;
        const char *x = out + n - 4u;
        if (!(x[0] == '.' && (x[1] | 0x20) == 's' && x[2] == '5' && (x[3] | 0x20) == 'p')) return 0;
    }
    return 1;
}

static int plg_dir_cb(const S5DirEntry *e, void *ctx) {
    (void)ctx;
    if ((e->attr & S5_DIR_ATTR_DIR) == 0u && e->size <= S5_DEVLINK_STAGE_SIZE) {
        for (uint32_t i = 0u; i < g_plugin_ledger.listed_count; ++i) {
            if (!plg_streq_ci(g_plugin_ledger.records[i].name, e->name)) continue;
            s_file_id[i][0] = (uint32_t)e->size;
            s_file_id[i][1] = s5_keep_mtime(e);
        }
    }
    return 1;
}

int s5_plugin_mgr_load_list(void) {
    if (!s_core_api) return -1;

    static const char *const LIST_PATHS[2] = { "A:\\MODS\\LIST.TXT", "B:\\MODS\\LIST.TXT" };
    uint32_t list_len = 0u;
    int found_drv = -1;

    for (int d = 0; d < 2; ++d) {
        if (s5_file_read_all(LIST_PATHS[d], s_list_buf, (uint32_t)(sizeof(s_list_buf) - 1u), &list_len) == S5_OK) {
            found_drv = d;
            break;
        }
    }

    /* P0-02: Missing/unreadable LIST.TXT must NEVER erase saved A/B KV slots!
     * Preserve existing KV on transient SD mount/read failures. */
    if (found_drv < 0) {
        g_plugin_ledger.list_found = 0u;
        return 0;
    }

    s_list_buf[list_len] = '\0';
    g_plugin_ledger.list_found = 1u;
    g_plugin_ledger.list_drive = (uint8_t)found_drv;

    /* Skip optional UTF-8 BOM (EF BB BF) */
    uint32_t pos = 0u;
    if (list_len >= 3u &&
        (uint8_t)s_list_buf[0] == 0xEFu &&
        (uint8_t)s_list_buf[1] == 0xBBu &&
        (uint8_t)s_list_buf[2] == 0xBFu) {
        pos = 3u;
    }

    /* Pass 1: Parse & deduplicate ALL enabled mod names from LIST.TXT first.
     * A plugin line is its first token ("lut17.s5p  # note" -> "lut17.s5p"); a "#"-commented
     * line whose first token ends in ".s5p" is a plugin that is switched off: it is not loaded,
     * but it is listed in the in-camera plugin switch and its saved settings are kept. */
    const char *enabled_ptrs[S5_PLUGIN_MAX_COUNT + S5_PLG_LIST_MAX];
    uint32_t keep_cnt = 0u;
    s_lst_cnt = 0u;
    s_lst_dirty = 0u;
    s_lst_unload_pending = 0u;
    while (pos < list_len) {
        uint32_t line_start = pos;
        while (pos < list_len && s_list_buf[pos] != '\n' && s_list_buf[pos] != '\r') pos++;
        uint32_t line_end = pos;
        while (pos < list_len && (s_list_buf[pos] == '\n' || s_list_buf[pos] == '\r')) pos++;

        char fname[S5_PLUGIN_NAME_MAX];
        int commented = 0;
        if (!plg_list_line_token(s_list_buf, line_start, line_end, fname, &commented))
            continue;

        /* Deduplicate identical plugin entries (first occurrence wins) */
        int dup = 0;
        for (uint32_t k = 0u; k < s_lst_cnt; ++k) {
            if (plg_streq_ci(s_lst[k].name, fname)) { dup = 1; break; }
        }
        if (dup) continue;

        if (!commented) {
            if (g_plugin_ledger.listed_count >= S5_PLUGIN_MAX_COUNT) continue;
            uint8_t idx = g_plugin_ledger.listed_count++;
            plg_strcpy_lim(g_plugin_ledger.records[idx].name, fname, S5_PLUGIN_NAME_MAX);
            enabled_ptrs[keep_cnt++] = g_plugin_ledger.records[idx].name;
        }
        if (s_lst_cnt < S5_PLG_LIST_MAX) {
            S5PlgListEnt *e = &s_lst[s_lst_cnt++];
            plg_strcpy_lim(e->name, fname, S5_PLUGIN_NAME_MAX);
            e->boot_on = commented ? 0u : 1u;
            e->want_on = e->boot_on;
            e->unload  = 0u;
            if (commented)
                enabled_ptrs[keep_cnt++] = e->name;
        }
    }

    /* Strategy A: Immediately delete all saved user data for mods NOT listed in LIST.TXT
     * (and atomically scrub both A/B slots on SD) BEFORE plugins run s5_plugin_init()! */
    (void)s5_kv_prune_disabled(enabled_ptrs, keep_cnt);

    /* Pass 2: Load, relocate, verify, and initialize each listed plugin in exact LIST.TXT order */
    plg_reset_arenas();
    __builtin_memset(s_file_id, 0, sizeof(s_file_id));
    if (g_plugin_ledger.listed_count != 0u && s5_keep_active())
        (void)s5_dir_list(found_drv ? "B:\\MODS" : "A:\\MODS", plg_dir_cb, 0);
    for (uint8_t idx = 0u; idx < g_plugin_ledger.listed_count; ++idx) {
        uint32_t t0 = s5_prof_tick_ms();
        (void)plg_load_one((uint8_t)found_drv, idx, g_plugin_ledger.records[idx].name,
                           &g_plugin_ledger.records[idx]);
        s_load_ms[idx] = (uint16_t)(s5_prof_tick_ms() - t0);
    }

    plg_recalc_ledger_counts();
    return (int)g_plugin_ledger.loaded_count;
}

/* ============================================================================
 * Hot-Unload, Power-Off Deinit & RAM Hot-Reload (Luminol DevLink)
 * ============================================================================ */

static int plg_find_slot_by_name(const char *name) {
    if (!name || !name[0]) return -1;
    for (uint32_t i = 0u; i < g_plugin_ledger.listed_count; ++i) {
        if (plg_streq_ci(g_plugin_ledger.records[i].name, name))
            return (int)i;
    }
    return -1;
}

int32_t s5_plugin_find_owner_by_pc(uintptr_t pc) {
    uint32_t addr = (uint32_t)pc;
    for (uint32_t i = 0u; i < S5_PLUGIN_MAX_COUNT; ++i) {
        if (!s_slot_meta[i].active) continue;
        uint32_t lo = g_plugin_ledger.records[i].load_base;
        uint32_t sz = g_plugin_ledger.records[i].payload_size;
        if (lo != 0u && sz != 0u && addr >= lo && addr < lo + sz)
            return (int32_t)i;
    }
    return -1;
}

void s5_plugin_deinit_all(void) {
    /* Reverse-order deinit during power-off/core_shutdown (pure RAM, idempotent) */
    for (int32_t i = (int32_t)S5_PLUGIN_MAX_COUNT - 1; i >= 0; --i) {
        S5PluginSlotMeta *m = &s_slot_meta[i];
        if (m->active && m->deinit_fn) {
            s5_plugin_deinit_fn fn = m->deinit_fn;
            m->deinit_fn = 0;
            fn();
        }
    }
}

static int plg_unload_slot_internal(uint32_t slot, int keep_mem_reservation) {
    if (slot >= S5_PLUGIN_MAX_COUNT) return S5_ERR_INVAL;
    S5PluginSlotMeta *m = &s_slot_meta[slot];
    S5PluginRecord *rec = &g_plugin_ledger.records[slot];

    if (m->active) {
        /* 1. Detach Key/Photo hooks, UI items/pages/HUDs, and hooks FIRST so no new callers enter old code */
        s5_key_release_owner((int32_t)slot);
        s5_photo_release_owner((int32_t)slot);
        s5_ui_rollback_owner((int32_t)slot);
        (void)s5_hook_remove_owner((int32_t)slot);

        /* 2. Wait for any in-flight UI render pass or UI callback (e.g. LUT rebake) to finish */
        for (uint32_t wait_ms = 0u;
             (s5_ui_is_rendering() || s5_ui_is_cb_active()) && wait_ms < 2000u;
             wait_ms += 2u) {
            s5_yield_ms(2u);
        }
        s5_yield_ms(40u);

        /* 3. Invoke optional plugin deinit() to abort/drain workers & restore firmware tables */
        if (m->deinit_fn) {
            s5_plugin_deinit_fn fn = m->deinit_fn;
            m->deinit_fn = 0;
            fn();
        }

        /* 3A. Final quiescence barrier: never reclaim/zero code if a UI callback is still live! */
        for (uint32_t wait_ms = 0u;
             (s5_ui_is_rendering() || s5_ui_is_cb_active()) && wait_ms < 500u;
             wait_ms += 2u) {
            s5_yield_ms(2u);
        }
        if (s5_ui_is_rendering() || s5_ui_is_cb_active()) {
            /* P0-01: Retain arena & heap reservation if callback is still in flight;
             * never zero or reuse executable memory while a caller may still be inside it. */
            m->active = 0u;
            rec->status = S5_PLG_ERR_INIT;
            plg_recalc_ledger_counts();
            s5_ui_invalidate();
            return S5_ERR_INVAL;
        }

        /* 3B. Auto-reclaim any remaining managed DRAM heap blocks owned by this plugin */
        (void)s5_heap_free_owner((int32_t)slot);

        /* 4. Zero old code + .bss and flush 4-core I-cache */
        if (m->load_base != 0u && m->alloc_size > 0u) {
            __builtin_memset((void *)(uintptr_t)m->load_base, 0, m->alloc_size);
            s5_icache_sync_smp(m->load_base, m->alloc_size);
        }
        m->active = 0u;
    }

    /* Return & coalesce arena span unconditionally when caller does not reuse it in-place */
    if (!keep_mem_reservation && m->load_base != 0u && m->alloc_size > 0u) {
        plg_arena_free(m->load_base, m->alloc_size, m->seg_idx);
        m->load_base  = 0u;
        m->alloc_size = 0u;
    }

    rec->status = S5_PLG_UNLOADED;
    plg_recalc_ledger_counts();
    s5_ui_invalidate();
    return S5_OK;
}

int s5_plugin_unload(const char *name) {
    int slot = plg_find_slot_by_name(name);
    if (slot < 0) return S5_ERR_INVAL;
    return plg_unload_slot_internal((uint32_t)slot, 0);
}

/* ============================================================================
 * In-camera plugin switch (Luminol -> Plugin List)
 *   Off: hot-unload now (unless recording) and comment the line out in LIST.TXT.
 *   On : uncomment the line; loads at the next power-on (no in-camera hot-load:
 *        boot order decides the hook chain, and some plugins only set up at boot).
 *   LIST.TXT is written once, when the Luminol menu closes.
 * ============================================================================ */
#define S5_VA_OSD_MOVIE_REC 0x0B3939D8u /* u8: 1 while a movie is recording (same flag v_patch reads) */

uint32_t s5_plugin_load_ms(uint32_t slot) { return (slot < S5_PLUGIN_MAX_COUNT) ? s_load_ms[slot] : 0u; }

uint32_t s5_plugin_list_count(void) { return s_lst_cnt; }

const char *s5_plugin_list_name(uint32_t i) {
    return (i < s_lst_cnt) ? s_lst[i].name : "";
}

int s5_plugin_list_get(uint32_t i) {
    return (i < s_lst_cnt && s_lst[i].want_on) ? 1 : 0;
}

/* S5_PLG_LIST_* state for the menu row */
uint32_t s5_plugin_list_state(uint32_t i, uint8_t *out_status) {
    if (out_status) *out_status = S5_PLG_UNLOADED;
    if (i >= s_lst_cnt) return S5_PLG_LIST_OFF;
    const S5PlgListEnt *e = &s_lst[i];
    int slot = plg_find_slot_by_name(e->name);
    uint8_t st = (slot >= 0) ? g_plugin_ledger.records[slot].status : S5_PLG_UNLOADED;
    if (out_status) *out_status = st;
    int running = (st == S5_PLG_OK);
    if (e->want_on) {
        if (running) return S5_PLG_LIST_ON;
        if (e->boot_on && slot >= 0 && st != S5_PLG_UNLOADED) return S5_PLG_LIST_ERROR;
        return S5_PLG_LIST_ON_NEXT;
    }
    return running ? S5_PLG_LIST_OFF_NEXT : S5_PLG_LIST_OFF;
}

void s5_plugin_list_set(uint32_t i, int on) {
    if (i >= s_lst_cnt) return;
    S5PlgListEnt *e = &s_lst[i];
    uint8_t v = on ? 1u : 0u;
    if (e->want_on == v) return;
    e->want_on = v;
    s_lst_dirty = 1u;
    if (!v) {
        int slot = plg_find_slot_by_name(e->name);
        if (slot >= 0 && g_plugin_ledger.records[slot].status == S5_PLG_OK &&
            *(const volatile uint8_t *)(uintptr_t)S5_VA_OSD_MOVIE_REC == 0u) {
            e->unload = 1u;
            s5_dmb_sy();
            s_lst_unload_pending = 1u;
        }
    } else {
        e->unload = 0u;
    }
}

/* Runs requested hot-unloads. Call only outside UI callbacks, from a Core hook that is head of
 * its chain (the key-poll gate), so no unloaded plugin code is on the stack. */
void s5_plugin_list_service(void) {
    if (!s_lst_unload_pending) return;
    if (s5_ui_is_cb_active()) return;
    s_lst_unload_pending = 0u;
    s5_dmb_sy();
    for (uint32_t i = 0u; i < s_lst_cnt; ++i) {
        S5PlgListEnt *e = &s_lst[i];
        if (!e->unload) continue;
        e->unload = 0u;
        if (e->want_on) continue;
        if (*(const volatile uint8_t *)(uintptr_t)S5_VA_OSD_MOVIE_REC != 0u) continue;
        (void)s5_plugin_unload(e->name);
    }
}

static void plg_out_put(uint32_t *n, const char *src, uint32_t len) {
    for (uint32_t i = 0u; i < len && *n + 1u < sizeof(s_list_out); ++i)
        s_list_out[(*n)++] = src[i];
}

/* Writes LIST.TXT back with switched lines toggled; every other line is kept byte for byte. */
int s5_plugin_list_save(void) {
    if (!s_lst_dirty) return 0;
    if (!g_plugin_ledger.list_found) return S5_ERR_INVAL;
    static const char *const LIST_PATHS[2] = { "A:\\MODS\\LIST.TXT", "B:\\MODS\\LIST.TXT" };
    const char *path = LIST_PATHS[g_plugin_ledger.list_drive ? 1 : 0];
    uint32_t len = 0u;
    if (s5_file_read_all(path, s_list_buf, (uint32_t)(sizeof(s_list_buf) - 1u), &len) != S5_OK)
        return S5_ERR_IO;
    s_list_buf[len] = '\0';

    uint32_t n = 0u, pos = 0u;
    uint8_t seen[S5_PLG_LIST_MAX];
    for (uint32_t k = 0u; k < S5_PLG_LIST_MAX; ++k) seen[k] = 0u;
    while (pos < len) {
        uint32_t a = pos;
        while (pos < len && s_list_buf[pos] != '\n' && s_list_buf[pos] != '\r') pos++;
        uint32_t b = pos;
        while (pos < len && (s_list_buf[pos] == '\n' || s_list_buf[pos] == '\r')) pos++;

        char tok[S5_PLUGIN_NAME_MAX];
        int commented = 0;
        int hit = -1;
        if (plg_list_line_token(s_list_buf, a, b, tok, &commented)) {
            for (uint32_t k = 0u; k < s_lst_cnt; ++k) {
                if (!seen[k] && plg_streq_ci(s_lst[k].name, tok)) { hit = (int)k; break; }
            }
        }
        if (hit >= 0) {
            seen[hit] = 1u;
            int want = s_lst[hit].want_on ? 1 : 0;
            if (want && commented) {
                uint32_t c = a;                                      /* "# x.s5p  # note" -> "x.s5p  # note" */
                while (c < b && (s_list_buf[c] == ' ' || s_list_buf[c] == '\t')) c++;
                while (c < b && s_list_buf[c] == '#') c++;
                while (c < b && (s_list_buf[c] == ' ' || s_list_buf[c] == '\t')) c++;
                plg_out_put(&n, s_list_buf + c, b - c);
            } else if (!want && !commented) {
                plg_out_put(&n, "# ", 2u);                           /* "x.s5p" -> "# x.s5p" */
                plg_out_put(&n, s_list_buf + a, b - a);
            } else {
                plg_out_put(&n, s_list_buf + a, b - a);
            }
        } else {
            plg_out_put(&n, s_list_buf + a, b - a);
        }
        plg_out_put(&n, s_list_buf + b, pos - b);                   /* original line break(s) */
    }
    if (n + 1u >= sizeof(s_list_out)) return S5_ERR_INVAL;          /* never write a truncated list */
    int rc = s5_file_write_all(path, s_list_out, n);
    if (rc == S5_OK) {
        s_lst_dirty = 0u;
        s5_ui_diag_event("PLST", n, s_lst_cnt, 0u);
    }
    return rc;
}

int s5_plugin_hot_load(const char *name, const uint8_t *s5p_buf, uint32_t s5p_len,
                       uint32_t *out_slot, uint32_t *out_load_base, int32_t *out_init_rc) {
    if (out_slot) *out_slot = 0xFFFFFFFFu;
    if (out_load_base) *out_load_base = 0u;
    if (out_init_rc) *out_init_rc = 0;

    if (!s_core_api || !name || !name[0] || !s5p_buf || s5p_len < (uint32_t)sizeof(S5PluginHeader))
        return (int)S5_PLG_ERR_HDR;

    /* Reject path separators / overly long names */
    uint32_t nlen = plg_strlen(name);
    if (nlen == 0u || nlen >= S5_PLUGIN_NAME_MAX)
        return (int)S5_PLG_ERR_HDR;
    for (uint32_t i = 0u; i < nlen; ++i) {
        char c = name[i];
        if (c == '/' || c == '\\' || c == ':') return (int)S5_PLG_ERR_HDR;
    }

    /* Step 1: Parse & verify entire S5P1 header + CRC32 BEFORE unloading any live plugin! */
    S5PluginHeader hdr;
    __builtin_memcpy(&hdr, s5p_buf, sizeof(hdr));
    if (hdr.magic != S5_PLUGIN_HDR_MAGIC ||
        hdr.abi_major != S5_PLUGIN_ABI_MAJOR ||
        hdr.payload_size == 0u ||
        (hdr.payload_size & 3u) != 0u ||
        hdr.entry_off >= hdr.payload_size ||
        !(hdr.entry_off & 1u) ||
        hdr.reloc_count > 1024u) {
        return (int)S5_PLG_ERR_HDR;
    }

    uint32_t reloc_bytes = hdr.reloc_count * 4u;
    if (hdr.payload_size > S5_PLUGIN_ARENA_TOTAL_SIZE ||
        hdr.bss_size > S5_PLUGIN_ARENA_TOTAL_SIZE - hdr.payload_size ||
        s5p_len < (uint32_t)sizeof(S5PluginHeader) + hdr.payload_size + reloc_bytes) {
        return (int)S5_PLG_ERR_HDR;
    }

    const uint8_t *src_payload = s5p_buf + sizeof(S5PluginHeader);
    const uint8_t *src_relocs  = src_payload + hdr.payload_size;
    uint32_t crc = 0xFFFFFFFFu;
    crc = plg_crc32_update(crc, src_payload, hdr.payload_size);
    if (reloc_bytes > 0u)
        crc = plg_crc32_update(crc, src_relocs, reloc_bytes);
    crc = ~crc;
    if (crc != hdr.crc32)
        return (int)S5_PLG_ERR_CRC;

    /* Pre-validate all relocation offsets before touching any active plugin */
    for (uint32_t i = 0u; i < hdr.reloc_count; ++i) {
        uint32_t r_off = 0u;
        __builtin_memcpy(&r_off, src_relocs + i * 4u, 4u);
        if ((r_off & 3u) != 0u || r_off + 4u > hdr.payload_size)
            return (int)S5_PLG_ERR_RELOC;
    }

    uint32_t image_bytes = hdr.payload_size + hdr.bss_size;
    uint32_t need_bytes  = (image_bytes + 127u) & ~127u;

    /* Step 2: Find existing slot (hot-reload!) or allocate a new ledger slot */
    int existing_slot = plg_find_slot_by_name(name);
    uint32_t slot = 0u;
    if (existing_slot >= 0) {
        slot = (uint32_t)existing_slot;
    } else {
        /* Prefer reusing an UNLOADED slot if ledger is full, else append */
        int free_slot = -1;
        if (g_plugin_ledger.listed_count < S5_PLUGIN_MAX_COUNT) {
            free_slot = (int)g_plugin_ledger.listed_count++;
        } else {
            for (uint32_t i = 0u; i < S5_PLUGIN_MAX_COUNT; ++i) {
                if (g_plugin_ledger.records[i].status == S5_PLG_UNLOADED) {
                    free_slot = (int)i;
                    break;
                }
            }
        }
        if (free_slot < 0)
            return (int)S5_PLG_ERR_OOM;
        slot = (uint32_t)free_slot;
    }

    /* Step 3: Cleanly unload old instance (preserving its RAM slot if large enough,
     * else returning & coalescing the old span with zero leak!) */
    int can_reuse = (s_slot_meta[slot].load_base != 0u && s_slot_meta[slot].alloc_size >= need_bytes);
    if (s_slot_meta[slot].active || existing_slot >= 0) {
        if (plg_unload_slot_internal(slot, can_reuse) != S5_OK)
            return S5_ERR_INVAL;
    }

    uint32_t load_base  = 0u;
    uint32_t alloc_size = need_bytes;
    uint8_t  seg_idx    = 0u;
    if (can_reuse) {
        load_base  = s_slot_meta[slot].load_base;
        alloc_size = s_slot_meta[slot].alloc_size;
        seg_idx    = s_slot_meta[slot].seg_idx;
    } else {
        if (plg_arena_alloc(need_bytes, &load_base, &seg_idx, &alloc_size) < 0) {
            plg_strcpy_lim(g_plugin_ledger.records[slot].name, name, S5_PLUGIN_NAME_MAX);
            g_plugin_ledger.records[slot].status = S5_PLG_ERR_OOM;
            plg_recalc_ledger_counts();
            return (int)S5_PLG_ERR_OOM;
        }
    }

    /* Step 4: Copy payload, apply R_ARM_ABS32 relocs, zero .bss, sync 4-core I-Cache */
    uint8_t *dst = (uint8_t *)(uintptr_t)load_base;
    __builtin_memcpy(dst, src_payload, hdr.payload_size);
    for (uint32_t i = 0u; i < hdr.reloc_count; ++i) {
        uint32_t r_off = 0u;
        __builtin_memcpy(&r_off, src_relocs + i * 4u, 4u);
        uint32_t *word = (uint32_t *)(uintptr_t)(load_base + r_off);
        *word += load_base;
    }
    if (hdr.bss_size > 0u)
        __builtin_memset(dst + hdr.payload_size, 0, hdr.bss_size);
    s5_icache_sync_smp(load_base, image_bytes);

    S5PluginRecord *rec = &g_plugin_ledger.records[slot];
    plg_strcpy_lim(rec->name, name, S5_PLUGIN_NAME_MAX);
    rec->load_base    = load_base;
    rec->payload_size = hdr.payload_size;
    rec->bss_size     = hdr.bss_size;
    rec->crc32        = crc;

    s_slot_meta[slot].load_base  = load_base;
    s_slot_meta[slot].alloc_size = alloc_size;
    s_slot_meta[slot].seg_idx    = seg_idx;
    s_slot_meta[slot].active     = 1u;
    s_slot_meta[slot].deinit_fn  = 0;

    /* Step 5: Execute s5_plugin_init(core_api) with full owner tracking */
    s_loading_slot = (int32_t)slot;
    s5_hook_set_loading_owner((int32_t)slot);
    s5_ui_set_loading_owner((int32_t)slot);
    s5_kv_set_loading_owner(rec->name);
    s5_heap_set_loading_owner((int32_t)slot);
    s5_photo_set_loading_owner((int32_t)slot);
    s5_key_set_loading_owner((int32_t)slot);
    s5_plugin_init_fn init_fn = (s5_plugin_init_fn)(uintptr_t)(load_base + hdr.entry_off);
    int rc = init_fn(s_core_api);
    s5_key_set_loading_owner(-1);
    s5_photo_set_loading_owner(-1);
    s5_heap_set_loading_owner(-1);
    s5_kv_set_loading_owner(0);
    s5_ui_set_loading_owner(-1);
    s5_hook_set_loading_owner(-1);
    s_loading_slot = -1;

    rec->init_rc = rc;
    if (out_slot) *out_slot = slot;
    if (out_load_base) *out_load_base = load_base;
    if (out_init_rc) *out_init_rc = rc;

    if (rc != 0) {
        s5_key_release_owner((int32_t)slot);
        s5_photo_release_owner((int32_t)slot);
        uint32_t removed_hooks = s5_hook_remove_owner((int32_t)slot);
        s5_ui_rollback_owner((int32_t)slot);
        if (removed_hooks > 0u)
            s5_yield_ms(40u);
        (void)s5_heap_free_owner((int32_t)slot);
        __builtin_memset((void *)(uintptr_t)load_base, 0, alloc_size);
        s5_icache_sync_smp(load_base, alloc_size);
        plg_arena_free(load_base, alloc_size, seg_idx);
        s_slot_meta[slot].load_base  = 0u;
        s_slot_meta[slot].alloc_size = 0u;
        s_slot_meta[slot].active     = 0u;
        s_slot_meta[slot].deinit_fn  = 0;
        rec->status = S5_PLG_ERR_INIT;
        plg_recalc_ledger_counts();
        return (int)S5_PLG_ERR_INIT;
    }

    rec->status = S5_PLG_OK;
    plg_recalc_ledger_counts();
    s5_ui_invalidate();
    return (int)S5_PLG_OK;
}
