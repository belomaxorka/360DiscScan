#include "spindle_control.h"

#include <stddef.h>

#include "optical.h"
#include "xsdk/thread.h"

enum {
    NT_DEVICE_IO_CONTROL_FILE = 0xD9,
    IOCTL_SATA_SET_SPINDLE_SPEED = 0x00024084,
    IOCTL_SATA_GET_SPINDLE_SPEED = 0x000240A8,
    STATUS_CD_PROFILE_UNAVAILABLE = (int32_t)0xC00000BB,
    PROFILE_VERIFY_ATTEMPTS = 4,
    PROFILE_VERIFY_REST_MS = 250,
};

_Static_assert(sizeof(DsCdSpindleSnapshot) == 16 && offsetof(DsCdSpindleSnapshot, desired) == 12,
    "Unexpected Xbox CD spindle status layout");

static NTSTATUS spindle_request(DiscCdSpindle *drive, uint32_t code, void *input, uint32_t input_size,
    void *output, uint32_t output_size, uint32_t *returned)
{
    IO_STATUS_BLOCK io_status = {.status = STATUS_PENDING};
    NTSTATUS status = drive->control(drive->device, 0, NULL, NULL, &io_status, code, input, input_size,
        output, output_size);
    if (status == STATUS_PENDING) {
        NtWaitForSingleObjectEx(drive->device, 0, 0, NULL);
        while ((status = __atomic_load_n(&io_status.status, __ATOMIC_ACQUIRE)) == STATUS_PENDING)
            xsdk_thread_sleep(20);
    }
    if (returned)
        *returned = io_status.information;
    return status;
}

static NTSTATUS read_profile(DiscCdSpindle *drive, DsCdSpindleSnapshot *snapshot, bool *valid)
{
    uint32_t returned = 0;
    const NTSTATUS status = spindle_request(drive, IOCTL_SATA_GET_SPINDLE_SPEED, NULL, 0,
        snapshot, sizeof *snapshot, &returned);
    *valid = status == STATUS_SUCCESS && returned == sizeof *snapshot;
    return status;
}

static NTSTATUS set_profile(DiscCdSpindle *drive, uint32_t profile)
{
    uint32_t fastest = 0;
    return spindle_request(drive, IOCTL_SATA_SET_SPINDLE_SPEED, &profile, sizeof profile,
        &fastest, sizeof fastest, NULL);
}

static bool matching_profile(const DsCdSpindleSnapshot *state, const DsCdSpindleSnapshot *original)
{
    return state->current == original->current && state->maximum == original->maximum &&
        state->fastest == original->fastest && state->desired == original->desired;
}

static DsSpindleReply request_cd_profile(void *context, DsSpindleProfile profile)
{
    DiscCdSpindle *drive = context;
    uint32_t requested;
    switch (profile) {
    case DS_SPINDLE_CD_PROFILE_1: requested = 1; break;
    case DS_SPINDLE_CD_PROFILE_2: requested = 2; break;
    default: return (DsSpindleReply){.status = (uint32_t)STATUS_INVALID_PARAMETER};
    }
    if (requested > drive->report.before.fastest)
        return (DsSpindleReply){.status = (uint32_t)STATUS_CD_PROFILE_UNAVAILABLE};
    if (!optical_audio_cd_present())
        return (DsSpindleReply){.status = (uint32_t)STATUS_NO_MEDIA_IN_DEVICE};

    drive->report.set_attempted = true;
    const NTSTATUS set_status = set_profile(drive, requested);
    drive->report.set_status = (uint32_t)set_status;
    if (set_status != STATUS_SUCCESS)
        return (DsSpindleReply){.status = (uint32_t)set_status};

    NTSTATUS read_status = STATUS_SUCCESS;
    for (unsigned attempt = 0; attempt < PROFILE_VERIFY_ATTEMPTS; ++attempt) {
        if (attempt)
            xsdk_thread_sleep(PROFILE_VERIFY_REST_MS);
        read_status = read_profile(drive, &drive->report.applied, &drive->report.applied_valid);
        drive->report.apply_check_attempted = true;
        drive->report.apply_check_status = (uint32_t)read_status;
        if ((drive->report.applied_valid && drive->report.applied.current == requested &&
            drive->report.applied.maximum == requested) || optical_status_media_removed((uint32_t)read_status))
            break;
    }

    return (DsSpindleReply){.status = (uint32_t)read_status,
        .ok = drive->report.applied_valid && drive->report.applied.current == requested &&
        drive->report.applied.maximum == requested};
}

static DsSpindleReply restore_cd_profile(void *context)
{
    DiscCdSpindle *drive = context;
    if (!drive->report.set_attempted)
        return (DsSpindleReply){.ok = true, .status = STATUS_SUCCESS};
    const DsCdSpindleSnapshot *original = &drive->report.before;
    drive->report.restore_check_attempted = true;
    NTSTATUS status = STATUS_SUCCESS;
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        // A failed request can still leave the original profile active.
        status = read_profile(drive, &drive->report.restored, &drive->report.restored_valid);
        drive->report.restore_check_status = (uint32_t)status;
        if (drive->report.restored_valid && matching_profile(&drive->report.restored, original))
            return (DsSpindleReply){.ok = true, .status = STATUS_SUCCESS};
        if (optical_status_media_removed((uint32_t)status))
            return (DsSpindleReply){.status = (uint32_t)status};
        if (drive->media_changed || !optical_audio_cd_present())
            return (DsSpindleReply){.status = (uint32_t)STATUS_NO_MEDIA_IN_DEVICE};

        drive->report.restore_set_attempted = true;
        status = set_profile(drive, original->maximum);
        drive->report.restore_set_status = (uint32_t)status;
        xsdk_thread_sleep(PROFILE_VERIFY_REST_MS);
        const NTSTATUS verified = read_profile(drive, &drive->report.restored, &drive->report.restored_valid);
        drive->report.restore_check_status = (uint32_t)verified;
        if (drive->report.restored_valid && matching_profile(&drive->report.restored, original))
            return (DsSpindleReply){.ok = true, .status = (uint32_t)status};
        if (status == STATUS_SUCCESS)
            status = verified;
    }
    return (DsSpindleReply){.status = (uint32_t)status};
}

NTSTATUS disc_cd_spindle_open(DiscCdSpindle *drive, DsSpindleBackend *backend)
{
    *backend = (DsSpindleBackend){0};
    *drive = (DiscCdSpindle){0};
    HANDLE module = 0;
    void *address = NULL;
    if (XexGetModuleHandle("xboxkrnl.exe", &module) || !module ||
            XexGetProcedureAddress(module, NT_DEVICE_IO_CONTROL_FILE, &address) || !address)
        return STATUS_NOT_IMPLEMENTED;

    const NTSTATUS opened = (NTSTATUS)optical_audio_open(&drive->device);
    if (opened != STATUS_SUCCESS || !drive->device)
        return opened != STATUS_SUCCESS ? opened : STATUS_NOT_IMPLEMENTED;
    drive->control = (DiscDeviceControl)address;

    const NTSTATUS status = read_profile(drive, &drive->report.before, &drive->report.before_valid);
    const DsCdSpindleSnapshot *original = &drive->report.before;
    // The verified CD rollback uses the original active limit. A pending or unknown profile has no verified rollback.
    if (!drive->report.before_valid || original->maximum < 1 || original->maximum > 2 ||
            original->current != original->maximum || original->fastest < original->maximum || original->desired != 0)
        return status != STATUS_SUCCESS ? status : STATUS_CD_PROFILE_UNAVAILABLE;

    *backend = (DsSpindleBackend){request_cd_profile, restore_cd_profile, drive};
    return STATUS_SUCCESS;
}

void disc_cd_spindle_close(DiscCdSpindle *drive)
{
    optical_close(drive->device);
    *drive = (DiscCdSpindle){0};
}
