#ifndef DISCSCAN_SPINDLE_CONTROL_H
#define DISCSCAN_SPINDLE_CONTROL_H

#include "spindle_policy.h"
#include "xsdk/kernel.h"

typedef NTSTATUS (*DiscSetSpindleSpeed)(uint32_t profile, uint32_t defer);

typedef struct {
    HANDLE device;
    DiscSetSpindleSpeed set_speed;
} DiscSpindle;

typedef NTSTATUS (*DiscDeviceControl)(HANDLE file, HANDLE event, void *apc, void *context,
    IO_STATUS_BLOCK *io_status, uint32_t code, void *input, uint32_t input_size,
    void *output, uint32_t output_size);

typedef struct {
    HANDLE device;
    DiscDeviceControl control;
    DsCdSpindleReport report;
    bool media_changed;
} DiscCdSpindle;

NTSTATUS disc_spindle_open(DiscSpindle *drive, DsSpindleBackend *backend);
void disc_spindle_close(DiscSpindle *drive);
NTSTATUS disc_cd_spindle_open(DiscCdSpindle *drive, DsSpindleBackend *backend);
void disc_cd_spindle_close(DiscCdSpindle *drive);

#endif
