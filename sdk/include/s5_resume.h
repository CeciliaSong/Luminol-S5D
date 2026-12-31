#ifndef S5_RESUME_H
#define S5_RESUME_H
/* Fast wake: the camera keeps DRAM powered while it sleeps or is switched off, so the Core stays in
 * place and the plugin/LUT files are kept in RAM. See sdk/src/s5_resume.c. */
#include <stdint.h>
#include "s5_fs_abi.h"

/* ---- Core resume ---- */
void     s5_resume_boot_begin(void);   /* first thing in s5_devkit_main */
void     s5_resume_arm(void);          /* last thing before dram_sleep, all hooks already removed */
int      s5_resume_was_ram(void);      /* 1 = this start came from RAM, 0 = from the SD card */
uint32_t s5_resume_pre_ms(void);       /* first key event -> s5_devkit_main (0xFFFFFFFF = unknown) */

/* ---- Kept files: a file is identified by path, size and directory time ---- */
#define S5_KEEP_ADDR  0x07160000u      /* top of Plugin Arena 1, given back if plugins need it */
#define S5_KEEP_SIZE  0x00060000u      /* 384 KiB */

/* Directory time packed into 32 bits */
static inline uint32_t s5_keep_mtime(const S5DirEntry *e) {
    return ((((uint32_t)e->year - 1980u) & 63u) << 26) | (((uint32_t)e->month & 15u) << 22) |
           (((uint32_t)e->day & 31u) << 17) | (((uint32_t)e->hour & 31u) << 12) |
           (((uint32_t)e->minute & 63u) << 6) | ((uint32_t)e->second & 63u);
}

void     s5_keep_open(void);
void     s5_keep_seal(void);           /* power-off: make the table valid for the next start */
void     s5_keep_release(void);        /* give the memory up until the next start */
int      s5_keep_active(void);
uint32_t s5_keep_get(const char *path, uint32_t size, uint32_t mtime, void *dst, uint32_t cap);
void     s5_keep_put(const char *path, uint32_t size, uint32_t mtime, const void *src);
void     s5_keep_forget(const char *path);
uint32_t s5_keep_hits(void);
uint32_t s5_keep_misses(void);

#endif /* S5_RESUME_H */
