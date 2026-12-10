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
    DS_SPINDLE_CD_PROFILE_1 = 5,
    DS_SPINDLE_CD_PROFILE_2 = 6,
} DsSpindleProfile;

typedef struct {
    uint32_t current, maximum, fastest, desired;
} DsCdSpindleSnapshot;

typedef struct {
    bool before_valid, applied_valid, restored_valid;
    bool set_attempted, apply_check_attempted, restore_set_attempted, restore_check_attempted;
    uint32_t set_status, apply_check_status, restore_set_status, restore_check_status;
    DsCdSpindleSnapshot before, applied, restored;
} DsCdSpindleReport;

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
    /* Restores the backend-verified setting, either saved or a defined default. */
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
