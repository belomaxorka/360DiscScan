#ifndef DISCSCAN_SPINDLE_POLICY_H
#define DISCSCAN_SPINDLE_POLICY_H

#include <stdbool.h>
#include <stdint.h>

/* These are request profiles. They do not measure RPM or optical read speed. */
typedef enum {
    DS_SPINDLE_AUTO,
    DS_SPINDLE_PROFILE_1,
    DS_SPINDLE_PROFILE_2,
    DS_SPINDLE_PROFILE_3,
    DS_SPINDLE_PROFILE_4,
} DsSpindleProfile;

typedef enum {
    DS_SPINDLE_START_AUTO,
    DS_SPINDLE_START_APPLIED,
    DS_SPINDLE_START_UNAVAILABLE,
    DS_SPINDLE_START_SET_FAILED,
    DS_SPINDLE_START_RESTORE_BLOCKED,
    DS_SPINDLE_START_INVALID,
} DsSpindleStart;

typedef struct {
    bool ok;
    uint32_t status;
} DsSpindleReply;

typedef DsSpindleReply (*DsSpindleSetFn)(void *context, DsSpindleProfile profile);
typedef DsSpindleReply (*DsSpindleRestoreFn)(void *context);

typedef struct {
    DsSpindleSetFn set;
    /* Restores a backend-verified default. The former drive state may be unknown. */
    DsSpindleRestoreFn restore_default;
    void *context;
} DsSpindleBackend;

typedef struct {
    DsSpindleProfile requested;
    bool apply_attempted;
    DsSpindleReply apply;
    bool restore_attempted;
    DsSpindleReply restore;
    bool prior_restore_attempted;
    DsSpindleReply prior_restore;
    bool restore_pending;
    DsSpindleRestoreFn restore_default;
    void *restore_context;
} DsSpindlePolicy;

/* Start with a zeroed policy and serialize calls. Keep backend context alive
 * until finish. Re-entry resolves an outstanding override before applying a
 * new profile. A failed restore preserves its status and blocks further use. */
DsSpindleStart ds_spindle_prepare(DsSpindlePolicy *policy, DsSpindleProfile profile,
                                  const DsSpindleBackend *backend);

/* Makes at most one restore request for each attempted override. */
bool ds_spindle_finish(DsSpindlePolicy *policy);

#endif
