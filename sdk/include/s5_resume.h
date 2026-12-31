#ifndef S5_RESUME_H
#define S5_RESUME_H
/* Fast wake: the camera keeps DRAM powered while it sleeps or is switched off, so the Core stays in
 * place and everything it reads from the card at start is kept in RAM. See sdk/src/s5_resume.c. */
#include <stdint.h>
#include "s5_fs_abi.h"

/* ---- Core resume ---- */
void     s5_resume_boot_begin(void);   /* first thing in s5_devkit_main */
void     s5_resume_arm(void);          /* last thing before dram_sleep, all hooks already removed */
int      s5_resume_was_ram(void);      /* 1 = this start came from RAM, 0 = from the SD card */
uint32_t s5_resume_pre_ms(void);       /* first key event or heartbeat start -> s5_devkit_main (0xFFFFFFFF = unknown) */
void     s5_resume_probe(uint32_t out[5]); /* wake timeline in ms ticks, see s5_resume.c */

/* ---- Start-up store: results of the card reads made while starting ---- */
#define S5_STORE_ADDR  0x07140000u     /* Plugin Arena 1, given back if plugins need it */
#define S5_STORE_SIZE  0x00080000u     /* 512 KiB */

void     s5_store_open(uint8_t drive, int replay);
void     s5_store_end_boot(int healthy);
void     s5_store_release(void);       /* give the memory up until the next start */
int      s5_store_active(void);
int      s5_store_seal(void);          /* power-off: 1 = the next start may use the store */
uint32_t s5_store_hits(void);
uint32_t s5_store_misses(void);

/* File layer (s5_sdk_core.c) */
int      s5_store_read(const char *path, uint32_t max_len, void *dst, uint32_t *out_len, int *out_rc);
void     s5_store_put(const char *path, uint32_t max_len, int rc, const void *data, uint32_t len);
int      s5_store_dir_replay(const char *dir, s5_dir_cb cb, void *ctx, int *out_rc);
int      s5_store_dir_begin(const char *dir);                  /* 1 = pass entries to dir_add */
void     s5_store_dir_add(const S5DirEntry *e);
void     s5_store_dir_end(const char *dir, int rc);
int      s5_store_known(const char *path);                     /* 1 = has an entry for this file */
void     s5_store_note_write(const char *path);                /* opened for writing */
void     s5_store_note_written(const char *path, const void *data, uint32_t len, int was_stale);
int      s5_store_stale(void);

/* Check against the card, one short step per call, from the uiTSK heartbeat */
void     s5_store_service(uint32_t now_ms, uint32_t last_key_ms);
int      s5_store_card_ok(void);       /* may settings be written to the card that is in the camera? */

#endif /* S5_RESUME_H */
