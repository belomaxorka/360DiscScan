#include "spindle_control.h"

#include <stddef.h>

enum { XAM_SET_SPINDLE_SPEED = 429, CASE_INSENSITIVE = 0x40 };

static DsSpindleReply request_speed(void *context, DsSpindleProfile profile)
{
    const DiscSpindle *drive = context;
    if (!drive->device || !drive->set_speed ||
        profile < DS_SPINDLE_PROFILE_1 || profile > DS_SPINDLE_PROFILE_4)
        return (DsSpindleReply){ .status = (uint32_t)STATUS_INVALID_PARAMETER };

    // Omni360 calls XAM 429 and logs its returned DWORD as NTSTATUS. The
    // community xkelib declaration documents the optional deferral argument.
    const NTSTATUS status = drive->set_speed((uint32_t)profile, 0);
    return (DsSpindleReply){ .ok = status == STATUS_SUCCESS, .status = (uint32_t)status };
}

static DsSpindleReply restore_quiet_speed(void *context)
{
    // The previous setting is unavailable. Omni360 uses profile 1 on exit.
    return request_speed(context, DS_SPINDLE_PROFILE_1);
}

NTSTATUS disc_spindle_open(DiscSpindle *drive, DsSpindleBackend *backend)
{
    *backend = (DsSpindleBackend){ 0 };
    HANDLE xam = 0;
    NTSTATUS status = XexGetModuleHandle("xam.xex", &xam);
    if (status != STATUS_SUCCESS || !xam)
        return status != STATUS_SUCCESS ? status : STATUS_NOT_IMPLEMENTED;

    void *routine = NULL;
    status = XexGetProcedureAddress(xam, XAM_SET_SPINDLE_SPEED, &routine);
    if (status != STATUS_SUCCESS || !routine)
        return status != STATUS_SUCCESS ? status : STATUS_NOT_IMPLEMENTED;

    static const char path[] = "\\Device\\CdRom0";
    const ANSI_STRING name = { sizeof path - 1, sizeof path, path };
    const OBJECT_ATTRIBUTES attributes = { 0, &name, CASE_INSENSITIVE };
    IO_STATUS_BLOCK io = { 0 };
    HANDLE device = 0;
    status = NtCreateFile(&device, (uint32_t)GENERIC_READ | SYNCHRONIZE, &attributes, &io, NULL,
                          0, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT);
    if (status != STATUS_SUCCESS || !device) {
        if (device)
            NtClose(device);
        return status != STATUS_SUCCESS ? status : STATUS_NOT_IMPLEMENTED;
    }

    drive->device = device;
    drive->set_speed = (DiscSetSpindleSpeed)routine;
    *backend = (DsSpindleBackend){ request_speed, restore_quiet_speed, drive };
    return STATUS_SUCCESS;
}

void disc_spindle_close(DiscSpindle *drive)
{
    if (drive->device)
        NtClose(drive->device);
    *drive = (DiscSpindle){ 0 };
}
