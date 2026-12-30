#ifndef S5_COMMON_STR_H
#define S5_COMMON_STR_H

/* Header-only freestanding string & integer-formatting helpers for Luminol Core & .s5p plugins.
 * Zero libc symbols, zero FPU, zero .rodata LUT relocations, --gc-sections friendly. */

#include <stdint.h>

/* Bilingual UI text: S5_L("English", "简体中文") is one literal, 0x01 English 0x00 Chinese. Core
 * resolves it wherever it draws or copies text (labels, values, help, dialogs, toasts, HUD), and
 * s5_str_append / s5_strcpy_lim below do the same, so UI text follows the camera language at once.
 * Code that reads such a string by itself must pass it through s5_tr() first.
 * Simplified Chinese (OSD language 6) shows the Chinese half; every other language shows English. */
#define S5_L(en, sc) "\x01" en "\0" sc

#define S5_OSD_LANG_ID_VA    0x0B1C3D68u /* u8: active OSD language */
#define S5_OSD_LANG_READY_VA 0x0B1C3D6Cu /* u32: 0 until the OSD strings are loaded */

static inline int s5_ui_lang_is_sc(void) {
#ifdef S5_HOST_TEST
    return 0;
#else
    return *(const volatile uint32_t *)(uintptr_t)S5_OSD_LANG_READY_VA != 0u &&
           *(const volatile uint8_t *)(uintptr_t)S5_OSD_LANG_ID_VA == 6u;
#endif
}

static inline const char *s5_tr(const char *s) {
    if (!s || s[0] != '\x01') return s;
    s++;
    if (s5_ui_lang_is_sc()) {
        while (*s) s++;
        s++;
    }
    return s;
}

static inline uint32_t s5_strlen(const char *s) {
    uint32_t n = 0u;
    if (!s) return 0u;
    while (s[n]) n++;
    return n;
}

static inline int s5_strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) {
        a++;
        b++;
    }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

static inline int s5_streq_ci(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a;
        char cb = (*b >= 'a' && *b <= 'z') ? (char)(*b - 32) : *b;
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

static inline uint32_t s5_strcpy_lim(char *dst, const char *src, uint32_t cap) {
    uint32_t i = 0u;
    if (!dst || cap == 0u) return 0u;
    src = s5_tr(src);
    if (src) {
        while (src[i] && i + 1u < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
    return i;
}

static inline void s5_str_append_ch(char *dst, uint32_t *pos, uint32_t cap, char c) {
    if (!dst || !pos || cap == 0u) return;
    if (*pos + 1u < cap)
        dst[(*pos)++] = c;
    if (*pos < cap)
        dst[*pos] = '\0';
}

static inline void s5_str_append(char *dst, uint32_t *pos, uint32_t cap, const char *s) {
    if (!dst || !pos || cap == 0u) return;
    s = s5_tr(s);
    if (s) {
        while (*s && *pos + 1u < cap)
            dst[(*pos)++] = *s++;
    }
    if (*pos < cap)
        dst[*pos] = '\0';
}

static inline void s5_str_append_u32(char *dst, uint32_t *pos, uint32_t cap, uint32_t v) {
    char tmp[12];
    uint32_t n = 0u;
    if (!dst || !pos || cap == 0u) return;
    if (v == 0u) {
        s5_str_append_ch(dst, pos, cap, '0');
        return;
    }
    while (v > 0u && n < (uint32_t)sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u && *pos + 1u < cap)
        dst[(*pos)++] = tmp[--n];
    if (*pos < cap)
        dst[*pos] = '\0';
}

static inline void s5_str_append_i32(char *dst, uint32_t *pos, uint32_t cap, int32_t v) {
    uint32_t mag;
    if (v < 0) {
        s5_str_append_ch(dst, pos, cap, '-');
        mag = (uint32_t)(-(v + 1)) + 1u;
    } else {
        mag = (uint32_t)v;
    }
    s5_str_append_u32(dst, pos, cap, mag);
}

static inline void s5_str_append_hex(char *dst, uint32_t *pos, uint32_t cap,
                                     uint32_t v, uint32_t digits) {
    if (!dst || !pos || cap == 0u || digits == 0u) return;
    if (digits > 8u) digits = 8u;
    for (int sh = (int)((digits - 1u) * 4u); sh >= 0 && *pos + 1u < cap; sh -= 4) {
        uint32_t nib = (v >> (uint32_t)sh) & 0xFu;
        dst[(*pos)++] = (char)((nib < 10u) ? ('0' + nib) : ('A' + (nib - 10u)));
    }
    if (*pos < cap)
        dst[*pos] = '\0';
}

static inline void s5_str_append_hex16(char *dst, uint32_t *pos, uint32_t cap, uint16_t v) {
    s5_str_append_hex(dst, pos, cap, (uint32_t)v, 4u);
}

static inline void s5_str_append_hex32(char *dst, uint32_t *pos, uint32_t cap, uint32_t v) {
    s5_str_append_hex(dst, pos, cap, v, 8u);
}

#endif /* S5_COMMON_STR_H */
