#include "spindle_policy.h"

#include <stddef.h>

bool ds_spindle_finish(DsSpindlePolicy *policy)
{
    if (!policy->restore_pending)
        return !policy->restore_attempted || policy->restore.ok;

    policy->restore_pending = false;
    policy->restore_attempted = true;
    policy->restore = policy->restore_default(policy->restore_context);
    policy->restore_default = NULL;
    policy->restore_context = NULL;
    return policy->restore.ok;
}

DsSpindleStart ds_spindle_prepare(DsSpindlePolicy *policy, DsSpindleProfile profile,
                                  const DsSpindleBackend *backend)
{
    if ((unsigned)profile > DS_SPINDLE_CD_PROFILE_2)
        return DS_SPINDLE_START_INVALID;

    const bool restoring_previous = policy->restore_pending;
    if (!ds_spindle_finish(policy))
        return DS_SPINDLE_START_RESTORE_BLOCKED;

    *policy = (DsSpindlePolicy){
        .requested = profile,
        .prior_restore_attempted = restoring_previous,
        .prior_restore = restoring_previous ? policy->restore : (DsSpindleReply){0},
    };
    if (profile == DS_SPINDLE_AUTO)
        return DS_SPINDLE_START_AUTO;
    if (!backend || !backend->set || !backend->restore_default)
        return DS_SPINDLE_START_UNAVAILABLE;

    /* A transport failure can leave the drive's actual mode uncertain. */
    policy->restore_default = backend->restore_default;
    policy->restore_context = backend->context;
    policy->restore_pending = true;
    policy->apply_attempted = true;
    policy->apply = backend->set(backend->context, profile);
    return policy->apply.ok ? DS_SPINDLE_START_APPLIED : DS_SPINDLE_START_SET_FAILED;
}
