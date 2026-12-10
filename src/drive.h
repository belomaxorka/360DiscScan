#ifndef DISCSCAN_DRIVE_H
#define DISCSCAN_DRIVE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    DISC_DRIVE_NOT_REQUESTED,
    DISC_DRIVE_RUNNING,
    DISC_DRIVE_OK,
    DISC_DRIVE_UNAVAILABLE,
    DISC_DRIVE_TIMEOUT,
} DiscDriveState;

typedef struct DiscDriveInfo {
    DiscDriveState state;
    bool has_ntstatus;
    uint32_t ntstatus;
    bool has_ata_status;
    uint8_t ata_status;
    uint8_t ata_error;
    char model[41];
    char firmware[9];
    char source[32];
    char detail[128];
} DiscDriveInfo;

// Main-thread functions. Supply monotonic milliseconds to begin and poll.
bool disc_drive_begin(uint64_t now_ms);
DiscDriveInfo disc_drive_poll(uint64_t now_ms);
// A timed-out request retains ownership of its I/O buffer until it completes.
bool disc_drive_busy(void);
const char *disc_drive_state_name(DiscDriveState state);

static inline bool disc_drive_command_allowed(uint8_t command)
{
    return command == 0xA1;
}

#endif
