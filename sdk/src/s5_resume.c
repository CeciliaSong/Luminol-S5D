/* Fast wake from sleep / power-off (DRAM stays in self-refresh).
 *
 * Power-off removes every hook, as before. The Core's code and constants are still intact at
 * 0x07100000 and everything it read from the card while starting is in the start-up store, so the
 * next start needs no card access at all. The loader's call at the key gate is pointed at a small
 * stub (outside the Core slot); on the first key event, or from the uiTSK
 * heartbeat if none comes, s5_resume_try waits until the camera has set up postboot1..5, restores .data, checks the CRC
 * of the whole image, clears .bss and calls s5_devkit_main exactly as the loader does (same lock and
 * boot-loop breaker). The start-up file reads are answered from the store.
 *
 * A few seconds later the store is compared with the card (s5_store_service). Only a session whose
 * store is known to match the card arms the next fast start. If the card was changed, removed, or has
 * no Luminol, this session keeps running from RAM and the next start goes through the loader, which
 * reads the card or finds nothing. The same happens after a CRC mismatch or an earlier failed start.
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
#define HEARTBEAT_CALL    0x06475E62u   /* uiTSK loop: BL 0x06832C1C, ~100 Hz without any key */
#define HEARTBEAT_FN      0x06832C1Du
/* Stock check used before calling into postboot1..5 (e.g. 0x06474DE2): 0 = every stage in the mask is
 * done. The flags are cleared at the start of every boot (0x063C88BA). On a normal wake the images
 * themselves are kept in DRAM (0x06549440), only their .data/.bss are set up again. */
#define FW_STAGES_PENDING ((uint32_t (*)(uint32_t))(uintptr_t)0x06469EBFu)
#define NEED_PB1          0x02u  /* the UI and some hooks */
#define NEED_PB3          0x80u  /* some hooks; done at ~280 ms, but much later if the key gate is kept waiting */
/* The two conditions under which 0x06549440 does not read the images from NAND again. */
#define FW_IMAGES_KEPT_1  ((uint32_t (*)(void))(uintptr_t)0x0642C0FBu)
#define FW_IMAGES_KEPT_2  ((uint32_t (*)(void))(uintptr_t)0x0642C107u)
#define N_STAGES          4u
#define READY_WAIT_MS     700u   /* key pressed first: about as long as the first card access used to take */
#define HB_DELAY_MS       100u   /* heartbeat start: about when the first key event comes on a DC-S5D */
#define RTOS_TICK_MS      (*(const volatile uint32_t *)(uintptr_t)0x08AB6394u)

typedef struct {
    uint32_t magic;                    /* +0: armed; offsets +0..+16 are used by the stubs */
    uint32_t loader_fn;                /* +4 */
    uint32_t try_fn;                   /* +8 */
    uint32_t mod_crc32;                /* +12 */
    uint32_t hb_fn;                    /* +16: called by the heartbeat stub */
    uint32_t loader_bl;                /* original instruction word at the key gate */
    uint32_t mod_size;
    uint32_t tag, t_enter, from_ram;   /* how this start began, consumed by s5_resume_boot_begin */
    uint32_t hb_bl;                    /* original instruction at the heartbeat */
    uint32_t hb_first, t_ready;        /* ms ticks: first heartbeat, images found ready */
    uint32_t by_hb;                    /* started by the heartbeat, not by a key */
    uint32_t t_stage[N_STAGES];        /* ms ticks: postboot1, 2, 3 and all stages done */
    uint32_t data_len;
    uint32_t data[RESUME_DATA_MAX / 4u];
} S5Resume;

/* abi_region, above the loader's DMA buffer */
#define RESUME_ADDR       0x070FE000u
#define STUB_ADDR         0x070FE800u
#define STUB_BYTES        96u
#define HB_STUB_ADDR      0x070FE880u
#define R ((volatile S5Resume *)(uintptr_t)RESUME_ADDR)
_Static_assert(sizeof(S5Resume) <= STUB_ADDR - RESUME_ADDR, "resume state too large");
_Static_assert(__builtin_offsetof(S5Resume, loader_fn) == 4 && __builtin_offsetof(S5Resume, try_fn) == 8 &&
               __builtin_offsetof(S5Resume, mod_crc32) == 12 && __builtin_offsetof(S5Resume, hb_fn) == 16, "stub offsets");
_Static_assert(S5_BOOT_ENV_ADDR == 0x070FC000u && __builtin_offsetof(S5BootstrapEnv, loaded) == 12 &&
               __builtin_offsetof(S5BootstrapEnv, probe_attempts) == 16 &&
               __builtin_offsetof(S5BootstrapEnv, mod_crc32) == 24, "stub offsets");

extern uint8_t __s5_data_start[], __s5_payload_end[], __s5_bss_start[], __s5_bss_end[];
int  s5_devkit_main(volatile S5BootstrapEnv *env);
void s5_resume_stub(void);
void s5_resume_hb_stub(void);

static uint8_t  s_from_ram;
static uint32_t s_probe[5];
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

/* 2-byte aligned site. Only uiTSK executes it; it is written from uiTSK, or at power-off. */
static uint32_t hb_read(void) {
    const volatile uint16_t *p = (const volatile uint16_t *)(uintptr_t)HEARTBEAT_CALL;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 16);
}

static void hb_write(uint32_t word) {
    volatile uint16_t *p = (volatile uint16_t *)(uintptr_t)HEARTBEAT_CALL;
    p[0] = (uint16_t)word;
    p[1] = (uint16_t)(word >> 16);
    s5_icache_sync_smp(HEARTBEAT_CALL, 4u);
}

/* Put back what s5_resume_arm changed. */
static void resume_disarm(void) {
    if (*(const volatile uint32_t *)(uintptr_t)KEY_GATE_CALL == bl_word(KEY_GATE_CALL, STUB_ADDR))
        gate_write(R->loader_bl);
    if (hb_read() == bl_word(HEARTBEAT_CALL, HB_STUB_ADDR))
        hb_write(R->hb_bl);
    R->magic = 0u;
}

static const uint32_t STAGE_MASK[N_STAGES] = { 0x02u, 0x10u, 0x80u, 0x7FFFFFFFu };

/* Only for the log line; also called for a while after the start. 1 = all noted. */
static int note_stages(void) {
    uint32_t left = 0u;
    for (uint32_t i = 0u; i < N_STAGES; ++i) {
        if (FW_STAGES_PENDING(STAGE_MASK[i]) != 0u) { R->t_stage[i] = 0u; left++; }
        else if (R->t_stage[i] == 0u) R->t_stage[i] = RTOS_TICK_MS | 1u;
    }
    return left == 0u;
}

static int images_ready(void) {
    (void)note_stages();
    /* Always ask: after an on/off too short to start the Core, the notes here are from that boot. */
    /* Hooks written into a kept image stay; one that will be read again has to be waited for. The two
     * conditions hold what the camera uses itself once the postboot1 stage is done. */
    uint32_t need = NEED_PB1;
    if (FW_STAGES_PENDING(need) == 0u && !(FW_IMAGES_KEPT_1() && FW_IMAGES_KEPT_2())) need |= NEED_PB3;
    if (FW_STAGES_PENDING(need) != 0u) { R->t_ready = 0u; return 0; }
    if (R->t_ready == 0u) R->t_ready = RTOS_TICK_MS | 1u;
    return 1;
}

/* Afterwards the loader's function runs: it only passes the key on once the Core is loaded, and
 * starts from the card otherwise. */
__attribute__((used, noinline)) void s5_resume_try(void) {
    volatile S5BootstrapEnv *env = (volatile S5BootstrapEnv *)(uintptr_t)S5_BOOT_ENV_ADDR;
    if (R->magic != RESUME_MAGIC || env->magic != S5_DK_ENV_MAGIC || env->loaded || env->safe_mode)
        return;
    volatile uint32_t *lock = (volatile uint32_t *)(uintptr_t)S5_LOADER_LOCK_ADDR;
    if (__sync_lock_test_and_set(lock, 1u) != 0u)
        return;
    if (env->loaded) {
        __sync_lock_release(lock);
        return;
    }
    R->tag      = RESUME_TAG;
    R->t_enter  = RTOS_TICK_MS;
    R->from_ram = 0u;

    volatile S5BootGuard *bg = (volatile S5BootGuard *)(uintptr_t)S5_BOOT_GUARD_ADDR;
    int ok = bg->magic == S5_BOOT_GUARD_MAGIC && bg->consecutive_fail == 0u;
    if (ok) {
        volatile uint8_t *dst = __s5_data_start;
        const volatile uint8_t *src = (const volatile uint8_t *)R->data;
        for (uint32_t i = 0u; i < R->data_len; ++i) dst[i] = src[i];
        ok = ~s5_crc32_update(0xFFFFFFFFu, (const uint8_t *)(uintptr_t)S5_MOD_LOAD_ADDR, R->mod_size)
             == R->mod_crc32;
    }
    for (uint32_t i = 0u; ok && !images_ready() && i < READY_WAIT_MS / 10u; ++i)
        s5_yield_ms(10u);
    resume_disarm();
    if (!ok) {
        __sync_lock_release(lock); /* the loader takes it from here */
        return;
    }

    __builtin_memset(__s5_bss_start, 0, (uint32_t)(__s5_bss_end - __s5_bss_start));
    s5_icache_sync_smp(S5_MOD_LOAD_ADDR, (uint32_t)(__s5_bss_end) - S5_MOD_LOAD_ADDR);
    bg->consecutive_fail++;
    bg->total_boots++;
    s5_dcache_clean(S5_BOOT_GUARD_ADDR, sizeof(S5BootGuard));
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
}

/* Each heartbeat before the start. Key events do not always come (shutter held down since before the
 * camera woke up), so start without one as soon as the camera is ready. */
__attribute__((used, noinline)) void s5_resume_hb(void) {
    uint32_t now = RTOS_TICK_MS;
    if (R->hb_first == 0u || now < R->hb_first) R->hb_first = now;
    if (!images_ready() || now - R->hb_first < HB_DELAY_MS) return;
    R->by_hb = 1u;
    s5_resume_try();
}

/* Position-independent; copied to STUB_ADDR. The Core slot is entered only while it still holds the
 * image that was armed: the loader has not touched it since (probe_attempts == 0, it can also be
 * started by the soft-key path) and the last image it loaded is that one. */
__attribute__((naked, used, noinline)) void s5_resume_stub(void) {
    __asm__ volatile(
        "push {r0-r5, r12, lr}\n\t"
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
        "1: pop.w {r0-r5, r12, lr}\n\t"
        "movw r12, #0xE004\n\t"         /* loader_fn */
        "movt r12, #0x070F\n\t"
        "ldr  r12, [r12]\n\t"
        "bx   r12\n\t");
}

/* Same checks, then the stock heartbeat function. */
__attribute__((naked, used, noinline)) void s5_resume_hb_stub(void) {
    __asm__ volatile(
        "push {r0-r5, r12, lr}\n\t"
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
        "ldr  r0, [r5, #16]\n\t"
        "blx  r0\n\t"
        "1: pop.w {r0-r5, r12, lr}\n\t"
        "movw r12, #0x2C1D\n\t"         /* HEARTBEAT_FN */
        "movt r12, #0x0683\n\t"
        "bx   r12\n\t");
}

void s5_resume_boot_begin(void) {
    s_from_ram = 0u;
    s_pre_ms   = 0xFFFFFFFFu;
    if (R->tag == RESUME_TAG) {
        s_from_ram = (uint8_t)R->from_ram;
        s_pre_ms   = RTOS_TICK_MS - R->t_enter;
        s_probe[0] = R->hb_first; s_probe[1] = R->t_ready; s_probe[2] = R->t_enter;
        s_probe[3] = RTOS_TICK_MS; s_probe[4] = R->by_hb;
        R->tag     = 0u;
    }
    /* The loader may have been started by the soft-key path while the stub was still in place. */
    resume_disarm();
    /* Copy .data before anything changes it. */
    uint32_t n = (uint32_t)(__s5_payload_end - __s5_data_start);
    R->data_len = 0u;
    if (n <= RESUME_DATA_MAX) {
        volatile uint8_t *dst = (volatile uint8_t *)R->data;
        for (uint32_t i = 0u; i < n; ++i) dst[i] = __s5_data_start[i];
        R->data_len = n;
    }
}

static void stub_copy(uint32_t to, uintptr_t from) {
    volatile uint16_t *dst = (volatile uint16_t *)(uintptr_t)to;
    const volatile uint16_t *src = (const volatile uint16_t *)(from & ~(uintptr_t)1u);
    for (uint32_t i = 0u; i < STUB_BYTES / 2u; ++i) dst[i] = src[i];
    s5_icache_sync_smp(to, STUB_BYTES);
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
    stub_copy(STUB_ADDR, (uintptr_t)s5_resume_stub);
    gate_write(bl_word(KEY_GATE_CALL, STUB_ADDR));

    R->hb_first = R->t_ready = R->by_hb = 0u;
    for (uint32_t i = 0u; i < N_STAGES; ++i) R->t_stage[i] = 0u;
    R->hb_bl = hb_read();
    R->hb_fn = (uint32_t)(uintptr_t)s5_resume_hb | 1u;
    if (R->hb_bl == bl_word(HEARTBEAT_CALL, HEARTBEAT_FN)) {
        stub_copy(HB_STUB_ADDR, (uintptr_t)s5_resume_hb_stub);
        hb_write(bl_word(HEARTBEAT_CALL, HB_STUB_ADDR));
    }
    s5_dcache_clean((uint32_t)(uintptr_t)R, sizeof(S5Resume));
}

void s5_resume_probe(uint32_t out[5]) {
    for (uint32_t i = 0u; i < 5u; ++i) out[i] = s_probe[i];
}

int      s5_resume_was_ram(void) { return s_from_ram; }
uint32_t s5_resume_pre_ms(void)  { return s_pre_ms; }

/* ============================================================================
 * Start-up store: one entry per file or directory the Core and the plugins read while starting,
 * including "not found". Kept up to date when the Core rewrites one of these files.
 * ============================================================================ */
#define ST_MAGIC   0x524F5453u /* "STOR" */
#define ST_MAX     60u
#define ST_DATA    (S5_STORE_ADDR + 2048u)
#define ST_CAP     (S5_STORE_SIZE - 2048u)
#define ST_KEEP    1u          /* gen of a LUT picked in the menu: read again at the next start */

typedef struct {
    uint32_t key;              /* FNV-1a of the upper-case path; directories use another seed */
    int32_t  rc;               /* result of the read / listing */
    uint32_t len, max_len;     /* bytes kept; bytes asked for (0xFFFFFFFF = the whole file is here) */
    uint32_t off;              /* entries are stored in ascending offset order */
    uint32_t crc;
    uint32_t gen;              /* start that last used it */
} S5StoreEnt;

typedef struct {
    uint32_t   magic, gen, count, used, drive;
    uint32_t   mods_sig;       /* hash of the \MODS listing, 0 = not taken yet */
    S5StoreEnt e[ST_MAX];
    uint32_t   crc;
} S5StoreTab;
_Static_assert(sizeof(S5StoreTab) <= 2048u, "store table too large");

#define K ((S5StoreTab *)(uintptr_t)S5_STORE_ADDR)
#define FNV0      2166136261u
#define FNV_DIR   0x2F0B4C47u
#define ALIGN32(n) (((n) + 31u) & ~31u)

enum { V_PENDING = 0, V_OK, V_CHANGED };

static volatile uint32_t s_busy;
static uint8_t  s_on, s_boot, s_replay, s_stale, s_healthy;
static uint8_t  s_state, s_step, s_same_card, s_misses_dk, s_noted;
static uint32_t s_hit, s_miss, s_t_boot_end, s_t_step;
static uint32_t s_rec_off;     /* directory being recorded: start of its entry data, 0 = none */
static uint32_t s_sig;

static uint32_t tab_crc(void) {
    return ~s5_crc32_update(0xFFFFFFFFu, (const uint8_t *)K, (uint32_t)__builtin_offsetof(S5StoreTab, crc));
}

static uint32_t fnv(uint32_t h, const void *p, uint32_t n) {
    const uint8_t *b = (const uint8_t *)p;
    while (n--) h = (h ^ *b++) * 16777619u;
    return h;
}

static uint32_t path_key(uint32_t h, const char *p) {
    for (; *p; ++p) {
        uint8_t c = (uint8_t)*p;
        if (c >= 'a' && c <= 'z') c = (uint8_t)(c - 32u);
        h = (h ^ c) * 16777619u;
    }
    return h;
}

/* Upper-case match; a trailing '*' in pat matches the rest. */
static int path_is(const char *p, const char *pat) {
    for (;; ++p, ++pat) {
        if (*pat == '*') return 1;
        char c = (*p >= 'a' && *p <= 'z') ? (char)(*p - 32) : *p;
        if (c != *pat) return 0;
        if (c == '\0') return 1;
    }
}

static int st_lock(void) {
    if (!s_on || __sync_lock_test_and_set(&s_busy, 1u) != 0u) return 0;
    if (s_on) return 1;
    __sync_lock_release(&s_busy);
    return 0;
}

/* For changes that must not be lost. */
static int st_lock_wait(void) {
    for (uint32_t t = 0u; !st_lock(); ++t) {
        if (!s_on) return 0;
        if (t >= 500u) { s5_store_release(); return 0; }
        s5_yield_ms(1u);
    }
    return 1;
}

static void st_unlock(void) { __sync_lock_release(&s_busy); }

static S5StoreEnt *st_find(uint32_t key) {
    for (uint32_t i = 0u; i < K->count; ++i)
        if (K->e[i].key == key) return &K->e[i];
    return 0;
}

static uint8_t *st_data(const S5StoreEnt *e) { return (uint8_t *)(uintptr_t)(ST_DATA + e->off); }

static void st_drop(uint32_t i) {
    uint32_t gap = ALIGN32(K->e[i].len), from = K->e[i].off + gap;
    volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)(ST_DATA + K->e[i].off);
    const volatile uint32_t *src = (const volatile uint32_t *)(uintptr_t)(ST_DATA + from);
    for (uint32_t w = (K->used - from) / 4u; w != 0u; --w) *dst++ = *src++; /* moves down, 32-byte aligned */
    K->used -= gap;
    for (uint32_t j = i; j + 1u < K->count; ++j) {
        K->e[j] = K->e[j + 1u];
        K->e[j].off -= gap;
    }
    K->count--;
}

static void st_drop_key(uint32_t key) {
    S5StoreEnt *e = st_find(key);
    if (e) st_drop((uint32_t)(e - K->e));
}

static int st_room(uint32_t need) { return need <= ST_CAP - K->used && K->count < ST_MAX; }

/* data == 0: the bytes are already in place at the end of the used area. */
static void st_add(uint32_t key, int rc, const void *data, uint32_t len, uint32_t max_len, uint32_t gen) {
    st_drop_key(key);
    for (uint32_t i = 0u; i < K->count && !st_room(ALIGN32(len)); ) {
        if (K->e[i].gen != K->gen) st_drop(i); else ++i;
    }
    if (!st_room(ALIGN32(len))) return;
    S5StoreEnt *e = &K->e[K->count];
    e->key = key; e->rc = rc; e->len = len; e->max_len = max_len; e->off = K->used; e->gen = gen;
    if (data && len) __builtin_memcpy(st_data(e), data, len);
    e->crc = s5_crc32_fast(st_data(e), len);
    K->used += ALIGN32(len);
    K->count++;
}

void s5_store_open(uint8_t drive, int replay) {
    s_busy = 0u;
    int ok = replay && K->magic == ST_MAGIC && K->crc == tab_crc() && K->count <= ST_MAX &&
             K->used <= ST_CAP && K->drive == drive;
    uint32_t at = 0u;
    for (uint32_t i = 0u; ok && i < K->count; ++i) {
        ok = K->e[i].off == at && K->e[i].len <= ST_CAP - at;
        at += ALIGN32(K->e[i].len);
    }
    if (!ok || at != K->used) {
        __builtin_memset(K, 0, sizeof(*K));
        K->gen = ST_KEEP;
        ok = 0;
    }
    K->magic = ST_MAGIC;
    K->crc   = ~tab_crc(); /* invalid until sealed */
    K->drive = drive;
    K->gen++;
    s_replay = (uint8_t)ok;
    s_on = s_boot = 1u;
}

void s5_store_end_boot(int healthy) {
    s_healthy    = healthy ? 1u : 0u;
    s_t_boot_end = RTOS_TICK_MS;
    if (st_lock_wait()) {
        for (uint32_t i = 0u; i < K->count; ) {
            if (K->e[i].gen != K->gen) st_drop(i); else ++i;
            }
        st_unlock();
    }
    s_boot = 0u;
}

int s5_store_active(void)      { return s_on; }
int s5_store_stale(void)       { return s_stale; }
uint32_t s5_store_hits(void)   { return s_hit; }
uint32_t s5_store_misses(void) { return s_miss; }

void s5_store_release(void) {
    s_on = 0u;
    K->magic = 0u;
}

int s5_store_seal(void) {
    if (!s_healthy || s_stale || s_state != V_OK || !st_lock()) return 0;
    s_on = 0u;
    s5_dcache_clean(ST_DATA, K->used);
    K->crc = tab_crc();
    s5_dcache_clean(S5_STORE_ADDR, sizeof(*K));
    st_unlock();
    return 1;
}

int s5_store_read(const char *path, uint32_t max_len, void *dst, uint32_t *out_len, int *out_rc) {
    if (!s_boot || !s_replay || !path || !dst || !st_lock()) return 0;
    S5StoreEnt *e = st_find(path_key(FNV0, path));
    int hit = 0;
    if (e && (e->max_len == 0xFFFFFFFFu || max_len <= e->max_len)) {
        uint32_t n = e->len < max_len ? e->len : max_len;
        if (s5_crc32_fast(st_data(e), e->len) == e->crc) {
            __builtin_memcpy(dst, st_data(e), n);
            if (out_len) *out_len = n;
            *out_rc = e->rc;
            e->gen = K->gen;
            hit = 1;
        } else {
            st_drop((uint32_t)(e - K->e));
        }
    }
    if (hit) s_hit++; else s_miss++;
    st_unlock();
    return hit;
}

/* After a read from the card. Later than the start, only a LUT picked in the menu is taken. */
void s5_store_put(const char *path, uint32_t max_len, int rc, const void *data, uint32_t len) {
    if (!path || !s_on) return;
    int lut = path[0] != '\0' && path_is(path + 1, ":\\LUT\\*") && len > 4096u;
    if (!s_boot && !lut) return;
    if (!st_lock()) return;
    uint32_t key = path_key(FNV0, path);
    uint32_t have = (rc == 0 && len < max_len) || rc != 0 ? 0xFFFFFFFFu : max_len;
    const S5StoreEnt *old = st_find(key);
    if (!old || old->max_len < have || old->len < len) {
        if (!s_boot)
            for (uint32_t i = 0u; i < K->count; ) {
                if (K->e[i].gen == ST_KEEP) st_drop(i); else ++i;
                }
        st_add(key, rc, data, rc == 0 ? len : 0u, have, s_boot ? K->gen : ST_KEEP);
    }
    st_unlock();
}

int s5_store_known(const char *path) {
    if (!path || !st_lock()) return 0;
    int k = st_find(path_key(FNV0, path)) != 0;
    st_unlock();
    return k;
}

void s5_store_note_write(const char *path) {
    if (!path || !path[0] || !s_on) return;
    const char *p = path + 1;
    if ((path_is(p, ":\\MODS\\*") || path_is(p, ":\\LUT\\*") || path_is(p, ":\\S5_DK.BIN") ||
         path_is(p, ":\\S5_UD_*")) && !path_is(p, ":\\LUT\\CACHE\\*") && !path_is(p, ":\\LUT\\INDEX.DAT"))
        s_stale = 1u; /* the next start reads the card */
    if (st_lock_wait()) {
        st_drop_key(path_key(FNV0, path));
        st_unlock();
    }
}

/* The Core rewrote a whole start-up file (settings, plugin list, LUT index): keep the new content. */
void s5_store_note_written(const char *path, const void *data, uint32_t len, int was_stale) {
    if (!path || !s_on) return;
    if (!path_is(path + 1, ":\\S5_UD_*") && !path_is(path + 1, ":\\MODS\\LIST.TXT") &&
        !path_is(path + 1, ":\\LUT\\INDEX.DAT"))
        return;
    if (!st_lock_wait()) return;
    st_add(path_key(FNV0, path), 0, data, len, 0xFFFFFFFFu, K->gen);
    s_stale = (uint8_t)was_stale;
    st_unlock();
}

/* ---- Directory listings: packed S5DirEntry records ---- */
int s5_store_dir_replay(const char *dir, s5_dir_cb cb, void *ctx, int *out_rc) {
    if (!s_boot || !s_replay || !st_lock()) return 0;
    S5StoreEnt *e = st_find(path_key(FNV_DIR, dir));
    if (!e || s5_crc32_fast(st_data(e), e->len) != e->crc) {
        s_miss++;
        st_unlock();
        return 0;
    }
    e->gen = K->gen;
    s_hit++;
    uint32_t at = ST_DATA + e->off, n = e->len / (uint32_t)sizeof(S5DirEntry);
    *out_rc = e->rc;
    st_unlock(); /* the callback never touches files, and only this task changes the store during the start */
    for (uint32_t i = 0u; i < n; ++i) {
        S5DirEntry ent;
        __builtin_memcpy(&ent, (const void *)(uintptr_t)(at + i * sizeof(ent)), sizeof(ent));
        if (!cb(&ent, ctx)) break;
    }
    return 1;
}

int s5_store_dir_begin(const char *dir) {
    (void)dir;
    s_rec_off = 0u;
    if (!s_boot || !s_on) return 0;
    s_rec_off = 1u; /* bytes recorded + 1 */
    return 1;
}

void s5_store_dir_add(const S5DirEntry *e) {
    if (s_rec_off == 0u) return;
    uint32_t n = s_rec_off - 1u;
    if (n + sizeof(*e) > ST_CAP - K->used) { s_rec_off = 0u; return; }
    S5DirEntry c;
    __builtin_memset(&c, 0, sizeof(c)); /* no stray bytes after the name: the listing is compared later */
    for (uint32_t i = 0u; i + 1u < S5_DIR_NAME_MAX && e->name[i]; ++i) c.name[i] = e->name[i];
    c.size = e->size; c.attr = e->attr;
    c.year = e->year; c.month = e->month; c.day = e->day;
    c.hour = e->hour; c.minute = e->minute; c.second = e->second;
    __builtin_memcpy((void *)(uintptr_t)(ST_DATA + K->used + n), &c, sizeof(c));
    s_rec_off += sizeof(c);
}

void s5_store_dir_end(const char *dir, int rc) {
    if (s_rec_off == 0u || !st_lock()) return;
    uint32_t key = path_key(FNV_DIR, dir), n = s_rec_off - 1u;
    if (!st_find(key))
        st_add(key, rc, 0, n, 0xFFFFFFFFu, K->gen);
    s_rec_off = 0u;
    st_unlock();
}

/* ============================================================================
 * Is the store still what is on the card? One short step per call.
 * ============================================================================ */
static const char *const CHECK_FILES[] = {
    "?:\\S5_UD_A.BIN", "?:\\S5_UD_B.BIN", "?:\\MODS\\LIST.TXT", "?:\\LUT\\S5L.TXT", "?:\\LUT\\LIST.TXT",
};
#define N_FILES  5u
#define N_STEPS  (1u + N_FILES + 3u) /* S5_DK.BIN, files, \MODS, A:\LUT, B:\LUT */

static uint8_t s_cmp_buf[1024];

static int sig_cb(const S5DirEntry *e, void *ctx) {
    (void)ctx;
    if ((e->attr & S5_DIR_ATTR_DIR) || path_is(e->name, "INDEX.DAT") || path_is(e->name, "LIST.TXT")) return 1;
    s_sig = path_key(s_sig, e->name);
    s_sig = fnv(s_sig, &e->size, 8u);
    s_sig = fnv(s_sig, &e->year, 12u);
    return 1;
}

/* 1 = as stored (or never read at start), 0 = different */
static int check_file(const char *path) {
    if (!st_lock()) return -1;
    const S5StoreEnt *e = st_find(path_key(FNV0, path));
    S5StoreEnt c = { 0 };
    if (e) c = *e;
    st_unlock();
    if (!e) return 1;
    uint32_t at = 0u, got = 0u;
    for (;;) {
        int rc = s5_file_read_chunk(path, at, s_cmp_buf, sizeof(s_cmp_buf), &got, 0);
        if (rc != 0 || c.rc != 0) return rc == c.rc;
        uint32_t left = c.len - at, n = got < left ? got : left;
        const uint8_t *kept = (const uint8_t *)(uintptr_t)(ST_DATA + c.off + at);
        for (uint32_t i = 0u; i < n; ++i)
            if (s_cmp_buf[i] != kept[i]) return 0;
        at += n;
        if (at == c.len) return c.max_len != 0xFFFFFFFFu || got == n;
        if (got < sizeof(s_cmp_buf)) return 0;
    }
}

static int check_dir(const char *dir) {
    if (!st_lock()) return -1;
    const S5StoreEnt *e = st_find(path_key(FNV_DIR, dir));
    s_sig = FNV0;
    if (e)
        for (uint32_t i = 0u; i < e->len / sizeof(S5DirEntry); ++i) {
            S5DirEntry d;
            __builtin_memcpy(&d, st_data(e) + i * sizeof(d), sizeof(d));
            (void)sig_cb(&d, 0);
        }
    st_unlock();
    if (!e) return 1;
    uint32_t want = s_sig;
    s_sig = FNV0;
    (void)s5_dir_list(dir, sig_cb, 0);
    return s_sig == want;
}

static void check_done(uint8_t state, const char *what) {
    s_state = state;
    s5_log_str(state == V_OK ? "[wake] card checked: same\n" : "[wake] card changed: ");
    if (state != V_OK) { s5_log_str(what); s5_log_str("\n"); }
}

static void check_step(void) {
    char path[24];
    char drv = K->drive ? 'B' : 'A';
    int ok = 1;
    const char *what = "files";
    if (s_step == 0u) {
        const volatile S5BootstrapEnv *env = (const volatile S5BootstrapEnv *)(uintptr_t)S5_BOOT_ENV_ADDR;
        S5DevKitHeader *h = (S5DevKitHeader *)(void *)s_cmp_buf;
        uint32_t got = 0u;
        what = "S5_DK.BIN";
        int rc = s5_file_read_chunk(drv == 'A' ? "A:\\S5_DK.BIN" : "B:\\S5_DK.BIN", 0u, h, sizeof(*h), &got, 0);
        if (rc != 0) {
            s_same_card = 0u;
            if (++s_misses_dk < 5u) return; /* the card may still be starting up */
            ok = 0;
        } else {
            s_same_card = 1u; /* has Luminol; the settings files decide below */
            ok = got == sizeof(*h) && h->magic == S5_DK_HDR_MAGIC && h->payload_size == env->mod_size &&
                 h->crc32 == env->mod_crc32;
        }
    } else if (s_step <= N_FILES) {
        const char *src = CHECK_FILES[s_step - 1u];
        uint32_t i = 0u;
        for (; src[i]; ++i) path[i] = src[i];
        path[i] = '\0';
        path[0] = s_step <= 3u ? drv : 'A';
        what = src;
        ok = check_file(path);
        if (ok == 0 && s_step <= 2u) s_same_card = 0u;
    } else if (s_step == N_FILES + 1u) {
        what = "MODS";
        s_sig = FNV0;
        (void)s5_dir_list(drv == 'A' ? "A:\\MODS" : "B:\\MODS", sig_cb, 0);
        if (K->mods_sig == 0u) K->mods_sig = s_sig ? s_sig : 1u; /* first check after a start from the card */
        ok = K->mods_sig == (s_sig ? s_sig : 1u);
    } else {
        what = "LUT";
        ok = check_dir(s_step == N_FILES + 2u ? "A:\\LUT" : "B:\\LUT");
    }
    if (ok < 0) return; /* store busy: same step again */
    /* A difference in the first steps still needs the settings files looked at. */
    static const char *first;
    if (!ok && !first) first = what;
    s_step++;
    if (first && (s_step > 2u + 1u || !s_same_card)) { check_done(V_CHANGED, first); first = 0; }
    else if (s_step == N_STEPS) { check_done(V_OK, 0); first = 0; }
}

void s5_store_service(uint32_t now_ms, uint32_t last_key_ms) {
    if (s_from_ram && !s_noted && (note_stages() || now_ms - s_t_boot_end > 5000u)) {
        s_noted = 1u;
        s5_log_str("[wake] stages=");
        for (uint32_t i = 0u; i < N_STAGES; ++i) {
            if (i) s5_log_str(",");
            char h[9];
            for (uint32_t k = 0u; k < 8u; ++k) h[k] = "0123456789ABCDEF"[(R->t_stage[i] >> (28u - 4u * k)) & 15u];
            h[8] = '\0';
            s5_log_str(h);
        }
        s5_log_str("\n");
    }
    if (s_state != V_PENDING || !s_on || s_boot || !s_healthy) return;
    if (now_ms - s_t_boot_end < 1500u || now_ms - last_key_ms < 700u) return;
    if (now_ms - s_t_step < ((s_step == 0u && s_misses_dk) ? 1000u : 60u)) return;
    check_step();
    s_t_step = RTOS_TICK_MS;
}

/* A start from the card, or a card that has Luminol and the same settings files: fine to write. */
int s5_store_card_ok(void) {
    if (!s_from_ram) return 1;
    for (uint32_t t = 0u; s_state == V_PENDING && s_on && t < 100u; ++t) {
        check_step();
        if (s_misses_dk) break;
    }
    return s_same_card;
}
