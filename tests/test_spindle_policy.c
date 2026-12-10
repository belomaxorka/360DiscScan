#include "spindle_policy.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

typedef struct {
    DsSpindleReply set_reply, restore_reply;
    DsSpindleProfile profile;
    unsigned set_calls, restore_calls;
    bool active;
    const bool *must_be_inactive;
} Drive;

static DsSpindleReply set_profile(void *context, DsSpindleProfile profile)
{
    Drive *const drive = context;
    CHECK(!drive->active);
    CHECK(!drive->must_be_inactive || !*drive->must_be_inactive);
    CHECK(profile >= DS_SPINDLE_PROFILE_1 && profile <= DS_SPINDLE_CD_PROFILE_2);
    drive->set_calls++;
    drive->profile = profile;
    drive->active = true;
    return drive->set_reply;
}

static DsSpindleReply restore_default(void *context)
{
    Drive *const drive = context;
    CHECK(drive->active);
    drive->restore_calls++;
    drive->active = false;
    return drive->restore_reply;
}

static DsSpindleBackend mock_backend(Drive *drive)
{
    return (DsSpindleBackend){.set = set_profile, .restore_default = restore_default, .context = drive};
}

static void test_auto(void)
{
    DsSpindlePolicy policy = {0};
    Drive drive = {0};
    const DsSpindleBackend backend = mock_backend(&drive);
    CHECK(ds_spindle_prepare(&policy, DS_SPINDLE_AUTO, &backend) == DS_SPINDLE_START_AUTO);
    CHECK(ds_spindle_finish(&policy));
    CHECK(!policy.apply_attempted && !policy.restore_attempted && !policy.restore_pending);
    CHECK(drive.set_calls == 0 && drive.restore_calls == 0);
}

static void test_capability_gate(void)
{
    DsSpindlePolicy policy = {0};
    Drive drive = {0};
    DsSpindleBackend backend = mock_backend(&drive);
    backend.restore_default = NULL;
    CHECK(ds_spindle_prepare(&policy, DS_SPINDLE_PROFILE_1, &backend) == DS_SPINDLE_START_UNAVAILABLE);
    CHECK(!policy.apply_attempted && !policy.restore_pending && ds_spindle_finish(&policy));

    backend = mock_backend(&drive);
    backend.set = NULL;
    CHECK(ds_spindle_prepare(&policy, DS_SPINDLE_PROFILE_2, &backend) == DS_SPINDLE_START_UNAVAILABLE);
    CHECK(!policy.apply_attempted && !policy.restore_pending && ds_spindle_finish(&policy));
    CHECK(ds_spindle_prepare(&policy, DS_SPINDLE_PROFILE_3, NULL) == DS_SPINDLE_START_UNAVAILABLE);
    CHECK(!policy.apply_attempted && !policy.restore_pending && ds_spindle_finish(&policy));
    CHECK(ds_spindle_prepare(&policy, (DsSpindleProfile)7, &backend) == DS_SPINDLE_START_INVALID);
    CHECK(drive.set_calls == 0 && drive.restore_calls == 0);
}

static void test_fixed_profiles(void)
{
    const DsSpindleProfile profiles[] = {
        DS_SPINDLE_PROFILE_1, DS_SPINDLE_PROFILE_2, DS_SPINDLE_PROFILE_3, DS_SPINDLE_PROFILE_4,
        DS_SPINDLE_CD_PROFILE_1, DS_SPINDLE_CD_PROFILE_2,
    };
    for (size_t i = 0; i < sizeof profiles / sizeof profiles[0]; i++) {
        DsSpindlePolicy policy = {0};
        Drive drive = {.set_reply = {.ok = true, .status = 3}, .restore_reply = {.ok = true, .status = 4}};
        const DsSpindleBackend backend = mock_backend(&drive);
        CHECK(ds_spindle_prepare(&policy, profiles[i], &backend) == DS_SPINDLE_START_APPLIED);
        CHECK(policy.requested == profiles[i] && drive.profile == profiles[i] && drive.set_calls == 1);
        CHECK(policy.apply_attempted && policy.apply.ok && policy.apply.status == 3);
        CHECK(policy.restore_pending && !policy.restore_attempted);
        CHECK(ds_spindle_finish(&policy) && ds_spindle_finish(&policy));
        CHECK(policy.restore_attempted && policy.restore.ok && policy.restore.status == 4);
        CHECK(!policy.restore_pending && drive.restore_calls == 1);
    }
}

static void test_failed_apply_requires_restore(void)
{
    const uint32_t rejected = UINT32_C(0xc000000d);
    Drive drive = {.set_reply = {.status = rejected}, .restore_reply = {.ok = true}};
    const DsSpindleBackend backend = mock_backend(&drive);
    DsSpindlePolicy policy = {0};
    CHECK(ds_spindle_prepare(&policy, DS_SPINDLE_PROFILE_1, &backend) == DS_SPINDLE_START_SET_FAILED);
    CHECK(policy.apply_attempted && !policy.apply.ok && policy.apply.status == rejected);
    CHECK(policy.restore_pending && !policy.restore_attempted);
    CHECK(ds_spindle_finish(&policy) && ds_spindle_finish(&policy));
    CHECK(drive.set_calls == 1 && drive.restore_calls == 1);
}

static void test_reentry_restores_first(void)
{
    Drive original = {.set_reply = {.ok = true}, .restore_reply = {.ok = true, .status = 7}};
    Drive next = {
        .set_reply = {.ok = true}, .restore_reply = {.ok = true, .status = 8},
        .must_be_inactive = &original.active,
    };
    const DsSpindleBackend original_backend = mock_backend(&original);
    const DsSpindleBackend next_backend = mock_backend(&next);
    DsSpindlePolicy policy = {0};
    CHECK(ds_spindle_prepare(&policy, DS_SPINDLE_PROFILE_1, &original_backend) == DS_SPINDLE_START_APPLIED);
    CHECK(ds_spindle_prepare(&policy, (DsSpindleProfile)7, &next_backend) == DS_SPINDLE_START_INVALID);
    CHECK(original.restore_calls == 0 && next.set_calls == 0);

    CHECK(ds_spindle_prepare(&policy, DS_SPINDLE_PROFILE_2, &next_backend) == DS_SPINDLE_START_APPLIED);
    CHECK(original.restore_calls == 1 && next.set_calls == 1);
    CHECK(policy.prior_restore_attempted && policy.prior_restore.ok && policy.prior_restore.status == 7);
    CHECK(policy.restore_pending && !policy.restore_attempted);

    CHECK(ds_spindle_prepare(&policy, DS_SPINDLE_AUTO, &next_backend) == DS_SPINDLE_START_AUTO);
    CHECK(ds_spindle_finish(&policy));
    CHECK(next.set_calls == 1 && next.restore_calls == 1);
    CHECK(policy.prior_restore_attempted && policy.prior_restore.ok && policy.prior_restore.status == 8);
    CHECK(!policy.apply_attempted && !policy.restore_attempted);
}

static void test_fail_closed_after_restore_error(void)
{
    const uint32_t rejected = UINT32_C(0xc0000001);
    Drive drive = {.set_reply = {.ok = true}, .restore_reply = {.status = rejected}};
    const DsSpindleBackend backend = mock_backend(&drive);
    DsSpindlePolicy policy = {0};
    CHECK(ds_spindle_prepare(&policy, DS_SPINDLE_PROFILE_1, &backend) == DS_SPINDLE_START_APPLIED);
    CHECK(ds_spindle_prepare(&policy, DS_SPINDLE_PROFILE_2, &backend) == DS_SPINDLE_START_RESTORE_BLOCKED);
    CHECK(!ds_spindle_finish(&policy));
    CHECK(ds_spindle_prepare(&policy, DS_SPINDLE_AUTO, &backend) == DS_SPINDLE_START_RESTORE_BLOCKED);
    CHECK(drive.set_calls == 1 && drive.restore_calls == 1);
    CHECK(!policy.restore_pending && policy.restore_attempted && !policy.restore.ok);
    CHECK(policy.restore.status == rejected && policy.requested == DS_SPINDLE_PROFILE_1);
}

int main(void)
{
    test_auto();
    test_capability_gate();
    test_fixed_profiles();
    test_failed_apply_requires_restore();
    test_reentry_restores_first();
    test_fail_closed_after_restore_error();
    puts("DiscScan spindle policy cases passed.");
    return EXIT_SUCCESS;
}
