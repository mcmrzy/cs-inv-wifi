#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "panel_types.h"

typedef struct {
    const char *suffix,*model,*product;
    panel_profile_t profile;
    uint8_t id,kind;
} cvte_profile_t;
typedef struct {
    const cvte_profile_t *profile;
    uint32_t app[2];
} cvte_target_t;

const cvte_profile_t *cvte_identity_profile(uint16_t id);
bool cvte_model_matches(const cvte_target_t *target,const char *model);

typedef struct {
    void *file;
    bool (*read)(void *,size_t,uint8_t *,size_t);
    bool (*exchange)(const uint8_t *,size_t,uint8_t *,size_t);
    void (*delay)(unsigned);
    /* Acknowledged PCS payload, including packet zero, excluding BIN padding. */
    void (*progress)(uint32_t done,uint32_t total);
} cvte_io_t;

bool cvte_version(const char *version, cvte_target_t *target);
/* Read-only check. Repeat immediately before Boot, even after a successful download. */
const char *cvte_preflight(const cvte_io_t *io,const cvte_target_t *target,bool *rejected);
/* Returns NULL only after a fresh APP identity and all required versions match. */
const char *cvte_install(const cvte_io_t *io,size_t size,const cvte_target_t *target,unsigned *packet,uint32_t actual[2]);
/* Returns zero if unavailable. Optional output is a 32-byte buffer. */
uint32_t panel_cvte_info(const char *model,char *version);
bool panel_cvte_acquire(cvte_io_t *io);
void panel_cvte_release(void);
