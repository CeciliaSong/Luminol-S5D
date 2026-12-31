/* Fast wake from sleep / power-off (DRAM stays in self-refresh).
 *
 * Power-off removes every hook, as before. The Core's code and constants are still intact at
 * 0x07100000, so instead of letting the Stage-1 loader read S5_DK.BIN again, the loader's call at
 * the key gate is pointed at a small stub (outside the Core slot). On the first key event
 * s5_resume_try
 *   1. reads only the 32-byte header of S5_DK.BIN and compares it with the build in RAM,
 *   2. restores .data, checks the CRC of the whole image and clears .bss,
 *   3. calls s5_devkit_main, exactly as the loader does (same lock and boot-loop breaker).
 * Anything unexpected (new build on the card, CRC mismatch, an earlier failed start) puts the
 * loader's call back and lets the loader do its normal job. No card: nothing starts, as before.
 * A battery pull reloads 03_program from NAND, so the original call is back by itself.
 *
 * s5_resume_try and what it calls must not rely on .data or .bss: they hold the previous session. */
#include "s5_sdk.h"
#include "s5_resume.h"
#include "s5_devkit_abi.h"
#include "common/s5_bits.h"

#define RESUME_MAGIC      0x4D535253u  /* "SRSM" */
#define RESUME_TAG        0x47415453u  /* "STAG" */
#define RESUME_DATA_MAX   1024u
#define KEY_GATE_CALL     0x06642F5Cu
#define RTOS_TICK_MS      (*(const volatile uint32_t *)(uintptr_t)0x08AB6394u)

typedef struct {
    uint32_t magic;                    /* +0: armed; offsets +0..+12 are used by the stub */
    uint32_t loader_fn;                /* +4 */
    uint32_t try_fn;                   /* +8 */
    uint32_t mod_crc32;                /* +12 */
    uint32_t loader_bl;                /* original instruction word at the key gate */
    uint32_t mod_size;
    uint32_t tag, t_enter, from_ram;   /* how this start began, consumed by s5_resume_boot_begin */
    uint32_t data_len;
    uint32_t data[RESUME_DATA_MAX / 4u];
} S5Resume;

/* abi_region, above the loader's DMA buffer */
#define RESUME_ADDR       0x070FE000u
#define STUB_ADDR         0x070FE800u
#define STUB_BYTES        96u
#define R ((volatile S5Resume *)(uintptr_t)RESUME_ADDR)
_Static_assert(sizeof(S5Resume) <= STUB_ADDR - RESUME_ADDR, "resume state too large");
_Static_assert(__builtin_offsetof(S5Resume, loader_fn) == 4 && __builtin_offsetof(S5Resume, try_fn) == 8 &&
               __builtin_offsetof(S5Resume, mod_crc32) == 12, "stub offsets");
_Static_assert(S5_BOOT_ENV_ADDR == 0x070FC000u && __builtin_offsetof(S5BootstrapEnv, loaded) == 12 &&
               __builtin_offsetof(S5BootstrapEnv, probe_attempts) == 16 &&
               __builtin_offsetof(S5BootstrapEnv, mod_crc32) == 24, "stub offsets");

extern uint8_t __s5_data_start[], __s5_payload_end[], __s5_bss_start[], __s5_bss_end[];
int  s5_devkit_main(volatile S5BootstrapEnv *env);
void s5_resume_stub(void);

static uint8_t  s_from_ram;
static uint32_t s_pre_ms;

static uint32_t bl_word(uint32_t pc, uint32_t target) {
    uint32_t d  = (target & ~1u) - (pc + 4u);
    uint32_t S  = (d >> 24) & 1u;
    uint32_t j1 = (((d >> 23) & 1u) ^ 1u) ^ S;
    uint32_t j2 = (((d >> 22) & 1u) ^ 1u) ^ S;
    uint32_t h1 = 0xF000u | (S << 10) | ((d >> 12) & 0x3FFu);
    uint32_t h2 = 0xD000u | (j1 << 13) | (j2 << 11) | ((d >> 1) & 0x7FFu);
    return (h2 << 16) | h1;
}

static void gate_write(uint32_t word) {
    *(volatile uint32_t *)(uintptr_t)KEY_GATE_CALL = word; /* 4-byte aligned: one atomic store */
    s5_icache_sync_smp(KEY_GATE_CALL, 4u);
}

static void resume_disarm(void) {
    gate_write(R->loader_bl);
    R->magic = 0u;
}

/* 0 = go on to the loader (which only passes the key on once the Core runs), 1 = stock key gate. */
__attribute__((used, noinline)) uint32_t s5_resume_try(void) {
    volatile S5BootstrapEnv *env = (volatile S5BootstrapEnv *)(uintptr_t)S5_BOOT_ENV_ADDR;
    if (R->magic != RESUME_MAGIC || env->magic != S5_DK_ENV_MAGIC || env->loaded || env->safe_mode)
        return 0u;
    volatile uint32_t *lock = (volatile uint32_t *)(uintptr_t)S5_LOADER_LOCK_ADDR;
    if (__sync_lock_test_and_set(lock, 1u) != 0u)
        return 0u;
    if (env->loaded) {
        __sync_lock_release(lock);
        return 0u;
    }
    R->tag      = RESUME_TAG;
    R->t_enter  = RTOS_TICK_MS;
    R->from_ram = 0u;

    volatile S5BootGuard *bg = (volatile S5BootGuard *)(uintptr_t)S5_BOOT_GUARD_ADDR;
    S5DevKitHeader *hdr = (S5DevKitHeader *)(uintptr_t)S5_LOADER_DMA_BUF_ADDR;
    int found = 0, same = 0;
    uint8_t d = 0u;
    if (bg->magic == S5_BOOT_GUARD_MAGIC && bg->consecutive_fail == 0u) {
        for (; d < 2u; ++d) {
            uint32_t drv = 0u, fd = 0u, stat[2] = { 0u, 0u };
            const char *rel = 0;
            uint16_t flag = 0u;
            if (s5_fw_fs_parse_path(d ? "B:\\S5_DK.BIN" : "A:\\S5_DK.BIN", &drv, &rel, &flag) != 0u ||
                s5_fw_fs_open(drv, &fd, rel, S5_FS_MODE_READ) != 0u)
                continue;
            s5_dcache_clean_inv(S5_LOADER_DMA_BUF_ADDR, sizeof(*hdr));
            uint32_t rc = s5_fw_fs_read(fd, hdr, 0u, sizeof(*hdr), 0u, stat);
            s5_dcache_clean_inv(S5_LOADER_DMA_BUF_ADDR, sizeof(*hdr));
            s5_fw_fs_close(fd, 0u);
            found = 1;
            same = rc == 0u && stat[1] == sizeof(*hdr) && hdr->magic == S5_DK_HDR_MAGIC &&
                   hdr->abi_major == S5_DK_ABI_MAJOR && hdr->load_addr == S5_MOD_LOAD_ADDR &&
                   hdr->payload_size == R->mod_size && hdr->crc32 == R->mod_crc32 &&
                   hdr->entry_addr == ((uint32_t)(uintptr_t)s5_devkit_main | 1u) &&
                   hdr->bss_size == (uint32_t)(__s5_bss_end - __s5_bss_start);
            break;
        }
        if (!found) { /* card missing or not ready: stay armed, try again at the next key event */
            __sync_lock_release(lock);
            return 1u;
        }
    }

    if (same) {
        volatile uint8_t *dst = __s5_data_start;
        const volatile uint8_t *src = (const volatile uint8_t *)R->data;
        for (uint32_t i = 0u; i < R->data_len; ++i) dst[i] = src[i];
        same = ~s5_crc32_update(0xFFFFFFFFu, (const uint8_t *)(uintptr_t)S5_MOD_LOAD_ADDR, R->mod_size)
               == R->mod_crc32;
    }
    resume_disarm();
    if (!same) {
        __sync_lock_release(lock); /* the loader takes it from here */
        return 0u;
    }

    __builtin_memset(__s5_bss_start, 0, (uint32_t)(__s5_bss_end - __s5_bss_start));
    s5_icache_sync_smp(S5_MOD_LOAD_ADDR, (uint32_t)(__s5_bss_end) - S5_MOD_LOAD_ADDR);
    bg->consecutive_fail++;
    bg->total_boots++;
    s5_dcache_clean(S5_BOOT_GUARD_ADDR, sizeof(S5BootGuard));
    env->drive_idx = d;
    env->load_err  = S5_LOAD_OK;
    R->from_ram    = 1u;
    if (s5_devkit_main(env) == 0) {
        bg->consecutive_fail = 0u;
        s5_dcache_clean(S5_BOOT_GUARD_ADDR, sizeof(S5BootGuard));
        s5_dmb_sy();
        env->loaded = 1u;
        s5_dcache_clean(S5_BOOT_ENV_ADDR, sizeof(S5BootstrapEnv));
    }
    __sync_lock_release(lock);
    return 0u;
}

/* Position-independent; copied to STUB_ADDR. The Core slot is entered only while it still holds the
 * image that was armed: the loader has not touched it since (probe_attempts == 0, it can also be
 * started by the soft-key path) and the last image it loaded is that one. */
__attribute__((naked, used, noinline)) void s5_resume_stub(void) {
    __asm__ volatile(
        "push {r3, r4, r5, lr}\n\t"
        "movw r4, #0xC000\n\t"          /* S5BootstrapEnv */
        "movt r4, #0x070F\n\t"
        "movw r5, #0xE000\n\t"          /* S5Resume */
        "movt r5, #0x070F\n\t"
        "ldrb r0, [r4, #12]\n\t"
        "cbnz r0, 1f\n\t"
        "ldr  r0, [r4, #16]\n\t"
        "cbnz r0, 1f\n\t"
        "ldr  r0, [r5, #0]\n\t"
        "movw r1, #0x5253\n\t"          /* RESUME_MAGIC */
        "movt r1, #0x4D53\n\t"
        "cmp  r0, r1\n\t"
        "bne  1f\n\t"
        "ldr  r0, [r4, #24]\n\t"
        "ldr  r1, [r5, #12]\n\t"
        "cmp  r0, r1\n\t"
        "bne  1f\n\t"
        "ldr  r0, [r5, #8]\n\t"
        "blx  r0\n\t"
        "cbz  r0, 1f\n\t"
        "movw r12, #0xFD23\n\t"         /* stock key gate 0x066BFD22 */
        "movt r12, #0x066B\n\t"
        "b    2f\n\t"
        "1: ldr r12, [r5, #4]\n\t"
        "2: pop.w {r3, r4, r5, lr}\n\t"
        "bx   r12\n\t");
}

void s5_resume_boot_begin(void) {
    s_from_ram = 0u;
    s_pre_ms   = 0xFFFFFFFFu;
    if (R->tag == RESUME_TAG) {
        s_from_ram = (uint8_t)R->from_ram;
        s_pre_ms   = RTOS_TICK_MS - R->t_enter;
        R->tag     = 0u;
    }
    /* The loader may have been started by the soft-key path while the stub was still in place. */
    if (*(const volatile uint32_t *)(uintptr_t)KEY_GATE_CALL == bl_word(KEY_GATE_CALL, STUB_ADDR))
        gate_write(R->loader_bl);
    /* Copy .data before anything changes it. */
    uint32_t n = (uint32_t)(__s5_payload_end - __s5_data_start);
    R->magic    = 0u;
    R->data_len = 0u;
    if (n <= RESUME_DATA_MAX) {
        volatile uint8_t *dst = (volatile uint8_t *)R->data;
        for (uint32_t i = 0u; i < n; ++i) dst[i] = __s5_data_start[i];
        R->data_len = n;
    }
}

void s5_resume_arm(void) {
    const volatile S5BootstrapEnv *env = (const volatile S5BootstrapEnv *)(uintptr_t)S5_BOOT_ENV_ADDR;
    uint32_t word = *(const volatile uint32_t *)(uintptr_t)KEY_GATE_CALL;
    uint32_t fn = 0u;
    for (uint32_t a = S5_LOADER_CODE_ADDR; a < S5_LOADER_CODE_ADDR + 0x2000u; a += 2u)
        if (bl_word(KEY_GATE_CALL, a) == word) { fn = a | 1u; break; }
    if (fn == 0u || R->data_len == 0u || env->mod_size == 0u || env->mod_crc32 == 0u)
        return; /* not the loader's call: leave everything alone, the loader reads the card */
    R->loader_fn = fn;
    R->loader_bl = word;
    R->try_fn    = (uint32_t)(uintptr_t)s5_resume_try | 1u;
    R->mod_size  = env->mod_size;
    R->mod_crc32 = env->mod_crc32;
    R->tag       = 0u;
    R->magic     = RESUME_MAGIC;
    s5_dcache_clean((uint32_t)(uintptr_t)R, sizeof(S5Resume));
    volatile uint16_t *stub = (volatile uint16_t *)(uintptr_t)STUB_ADDR;
    const volatile uint16_t *src = (const volatile uint16_t *)((uintptr_t)s5_resume_stub & ~(uintptr_t)1u);
    for (uint32_t i = 0u; i < STUB_BYTES / 2u; ++i) stub[i] = src[i];
    s5_icache_sync_smp(STUB_ADDR, STUB_BYTES);
    gate_write(bl_word(KEY_GATE_CALL, STUB_ADDR));
}

int      s5_resume_was_ram(void) { return s_from_ram; }
uint32_t s5_resume_pre_ms(void)  { return s_pre_ms; }

/* ============================================================================
 * Kept files
 * ============================================================================ */
#define KEEP_MAGIC   0x5045454Bu /* "KEEP" */
#define KEEP_MAX     28u
#define KEEP_DATA    (S5_KEEP_ADDR + 1024u)
#define KEEP_CAP     (S5_KEEP_SIZE - 1024u)

typedef struct {
    uint32_t key;    /* FNV-1a of the upper-case path */
    uint32_t size, mtime;
    uint32_t off;    /* entries are stored in ascending offset order */
    uint32_t crc;
    uint32_t gen;    /* start that last used it */
} S5KeepEnt;

typedef struct {
    uint32_t  magic, gen, count, used;
    S5KeepEnt e[KEEP_MAX];
    uint32_t  crc;
} S5KeepTab;
_Static_assert(sizeof(S5KeepTab) <= 1024u, "keep table too large");

#define K ((S5KeepTab *)(uintptr_t)S5_KEEP_ADDR)

static volatile uint32_t s_keep_busy;
static uint8_t  s_keep_on;
static uint32_t s_keep_hit, s_keep_miss;

static uint32_t keep_tab_crc(void) {
    return ~s5_crc32_update(0xFFFFFFFFu, (const uint8_t *)K, (uint32_t)__builtin_offsetof(S5KeepTab, crc));
}

static uint32_t keep_key(const char *p) {
    uint32_t h = 2166136261u;
    for (; *p; ++p) {
        uint8_t c = (uint8_t)*p;
        if (c >= 'a' && c <= 'z') c = (uint8_t)(c - 32u);
        h = (h ^ c) * 16777619u;
    }
    return h;
}

static int keep_lock(void) {
    if (!s_keep_on || __sync_lock_test_and_set(&s_keep_busy, 1u) != 0u) return 0;
    if (s_keep_on) return 1;
    __sync_lock_release(&s_keep_busy);
    return 0;
}

/* Drop entry i and close the gap. */
static void keep_drop(uint32_t i) {
    uint32_t gap = (K->e[i].size + 31u) & ~31u, from = K->e[i].off + gap;
    volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)(KEEP_DATA + K->e[i].off);
    const volatile uint32_t *src = (const volatile uint32_t *)(uintptr_t)(KEEP_DATA + from);
    for (uint32_t w = (K->used - from) / 4u; w != 0u; --w) *dst++ = *src++; /* moves down, entries are 32-byte aligned */
    K->used -= gap;
    for (uint32_t j = i; j + 1u < K->count; ++j) {
        K->e[j] = K->e[j + 1u];
        K->e[j].off -= gap;
    }
    K->count--;
}

void s5_keep_open(void) {
    s_keep_hit = s_keep_miss = 0u;
    s_keep_busy = 0u;
    int ok = K->magic == KEEP_MAGIC && K->crc == keep_tab_crc() && K->count <= KEEP_MAX && K->used <= KEEP_CAP;
    uint32_t at = 0u;
    for (uint32_t i = 0u; ok && i < K->count; ++i) {
        ok = K->e[i].off == at && K->e[i].size <= KEEP_CAP - at;
        at += (K->e[i].size + 31u) & ~31u;
    }
    if (!ok || at != K->used)
        __builtin_memset(K, 0, sizeof(*K));
    K->magic = KEEP_MAGIC;
    K->crc   = ~keep_tab_crc(); /* invalid until sealed */
    K->gen++;
    s_keep_on = 1u;
}

void s5_keep_seal(void) {
    if (!keep_lock()) return;
    s_keep_on = 0u;
    s5_dcache_clean(KEEP_DATA, K->used);
    K->crc = keep_tab_crc();
    s5_dcache_clean(S5_KEEP_ADDR, sizeof(*K));
    __sync_lock_release(&s_keep_busy);
}

void s5_keep_release(void) {
    s_keep_on = 0u;
    K->magic = 0u;
}

int s5_keep_active(void) { return s_keep_on; }

uint32_t s5_keep_get(const char *path, uint32_t size, uint32_t mtime, void *dst, uint32_t cap) {
    if (!path || !dst || size == 0u || size > cap || !keep_lock()) return 0u;
    uint32_t key = keep_key(path), got = 0u;
    for (uint32_t i = 0u; i < K->count; ++i) {
        S5KeepEnt *e = &K->e[i];
        if (e->key != key) continue;
        if (e->size == size && e->mtime == mtime) {
            __builtin_memcpy(dst, (const void *)(uintptr_t)(KEEP_DATA + e->off), size);
            if (~s5_crc32_update(0xFFFFFFFFu, (const uint8_t *)dst, size) == e->crc) {
                e->gen = K->gen;
                got = size;
            }
        }
        break;
    }
    if (got) s_keep_hit++; else s_keep_miss++;
    __sync_lock_release(&s_keep_busy);
    return got;
}

void s5_keep_put(const char *path, uint32_t size, uint32_t mtime, const void *src) {
    uint32_t need = (size + 31u) & ~31u;
    if (!path || !src || size == 0u || need > KEEP_CAP || !keep_lock()) return;
    uint32_t key = keep_key(path);
    for (uint32_t i = 0u; i < K->count; ++i)
        if (K->e[i].key == key) { keep_drop(i); break; }
    /* Make room with files this start has not used (a LUT or plugin that is no longer selected). */
    for (uint32_t i = 0u; i < K->count && (need > KEEP_CAP - K->used || K->count >= KEEP_MAX); )
        if (K->e[i].gen != K->gen) keep_drop(i); else ++i;
    if (need <= KEEP_CAP - K->used && K->count < KEEP_MAX) {
        S5KeepEnt *e = &K->e[K->count];
        e->key = key; e->size = size; e->mtime = mtime; e->off = K->used; e->gen = K->gen;
        __builtin_memcpy((void *)(uintptr_t)(KEEP_DATA + K->used), src, size);
        e->crc = ~s5_crc32_update(0xFFFFFFFFu, (const uint8_t *)src, size);
        K->used += need;
        K->count++;
    }
    __sync_lock_release(&s_keep_busy);
}

/* Called for every file the Core opens for writing, so a rewrite within the same directory-time
 * tick and with the same size is still noticed. */
void s5_keep_forget(const char *path) {
    if (!path || !s_keep_on) return;
    for (uint32_t t = 0u; !keep_lock(); ++t) {
        if (!s_keep_on) return;
        if (t >= 500u) { s5_keep_release(); return; } /* never leave a copy that may be out of date */
        s5_yield_ms(1u);
    }
    uint32_t key = keep_key(path);
    for (uint32_t i = 0u; i < K->count; ++i)
        if (K->e[i].key == key) { keep_drop(i); break; }
    __sync_lock_release(&s_keep_busy);
}

uint32_t s5_keep_hits(void)   { return s_keep_hit; }
uint32_t s5_keep_misses(void) { return s_keep_miss; }
