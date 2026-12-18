#pragma once
#include "factory_record.h"
factory_result_t factory_identity_init(void);
factory_result_t factory_identity_read(factory_record_t *);
factory_result_t factory_identity_provision(const factory_record_t *);
factory_result_t factory_identity_lock(void);
bool factory_identity_ready(void);
/* Boot revision is immutable. Stored revisions can change before a restart. */
uint32_t factory_identity_runtime_generation(void);
uint32_t factory_identity_revision(void);
bool factory_identity_admin_sn(char *out,size_t capacity);
factory_result_t factory_identity_set_admin_sn(const char *sn,bool allow_unprovisioned);

#ifdef PANEL_FULL_DIRECT
#define FACTORY_PANEL_MODEL "CS-MB-PANEL"
typedef struct {
    char sn[17], model[32], hardware[16];
    bool compact, locked, pending_reboot;
} factory_panel_identity_t;
/* A compact panel record, or the effective identity from an earlier image. */
factory_result_t factory_identity_panel_read(factory_panel_identity_t *,bool allow_legacy_admin);
/* An omitted hardware code preserves this board's current code. */
factory_result_t factory_identity_panel_provision(const char *sn,const char *hardware);
/* USB maintenance of a compact, unlocked record for the connected board. */
factory_result_t factory_identity_panel_correct_sn(const uint8_t expected_mac[6],const char *old_sn,
                                                   const char *new_sn,bool *pairing_exists);
#endif

/* Pairing requires a persisted identity SN, never an unpersisted development
 * fallback. Caller supplies the runtime SN; mismatch keeps the QR unavailable. */
bool factory_identity_pairing(const char *sn,char pin[7]);
factory_result_t factory_identity_set_pairing(const char *sn,const char *pin,bool allow_unprovisioned);
