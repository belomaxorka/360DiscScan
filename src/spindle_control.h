#ifndef DISCSCAN_SPINDLE_CONTROL_H
#define DISCSCAN_SPINDLE_CONTROL_H

#include "spindle_policy.h"
#include "xsdk/kernel.h"

typedef NTSTATUS (*DiscSetSpindleSpeed)(uint32_t profile, uint32_t defer);

typedef struct {
    HANDLE device;
    DiscSetSpindleSpeed set_speed;
} DiscSpindle;

NTSTATUS disc_spindle_open(DiscSpindle *drive, DsSpindleBackend *backend);
void disc_spindle_close(DiscSpindle *drive);

#endif
