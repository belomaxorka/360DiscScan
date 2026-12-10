#ifndef DISCSCAN_SESSION_H
#define DISCSCAN_SESSION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drive.h"
#include "optical.h"
#include "scan.h"
#include "spindle_policy.h"

enum {
    DS_REPORT_PATH = 96, DS_SPEED_POINTS = 60, DS_PAGE_CELLS = 750, DS_DISPLAY_PATH = 256,
    DS_PROFILE_COUNT = 2, DS_RETRY_BUDGET_US = 30000000, DS_OPEN_BUDGET_US = 30000000
};

typedef enum { DS_QUICK, DS_FULL, DS_BENCHMARK } DsMode;
typedef enum { DS_IDLE, DS_INVENTORY, DS_SPINDLE, DS_READING, DS_SAVING, DS_FINISHED } DsPhase;
typedef enum {
    DS_RUNNING, DS_COMPLETE, DS_CANCELLED, DS_MEDIA_REMOVED, DS_INCOMPLETE_INVENTORY,
    DS_NO_FILES, DS_RESOURCE_ERROR, DS_REPORT_ERROR, DS_SPINDLE_ERROR, DS_PARTIAL_RETRY_BUDGET,
    DS_PARTIAL_FILE_ACCESS
} DsOutcome;

typedef struct {
    DsSpindleProfile profile;
    DsSpindleStart start;
    bool prepared, apply_attempted, restore_attempted, restore_ok;
    uint32_t apply_status, restore_status;
    bool backend_busy, backend_failed;
    uint32_t backend_status;
    bool prior_restore_blocked;
    uint32_t prior_restore_status;
    DsCdSpindleReport cd;
} DsSpindleReport;

typedef struct {
    uint64_t offset;
    uint32_t length;
    DsBlockResult result;
    uint32_t open_status;
    bool open_failed, open_limited;
    DsSpindleProfile profile;
} DsTile;

typedef struct {
    DsMode mode;
    DsPhase phase;
    DsOutcome outcome;
    bool cancelling, audio_cd;
    uint32_t cells, files;
    uint32_t selected, page_start, page_cells, page_checked;
    DsSpindleReport spindle;
    uint64_t inventory_bytes, planned_bytes, read_bytes, unread_bytes;
    uint64_t elapsed_us, pending_read_us, pending_open_us;
    uint32_t open_attempt, open_failed_files, open_failure_streak;
    uint32_t recent_bps, speed[DS_SPEED_POINTS];
    size_t speed_count;
    uint32_t worker_status;
    int report_errno;
    char report_path[DS_REPORT_PATH];
    char file[DS_DISPLAY_PATH];
    char open_file[OPTICAL_PATH_CAPACITY];
    DsTile tile;
    DsBlockState states[DS_PAGE_CELLS];
} DsView;

uint64_t ds_now_us(void);
void ds_session_init(void);
bool ds_session_start(DsMode mode, const DiscDriveInfo *drive, DsSpindleProfile dvd_profile, DsSpindleProfile cd_profile);
void ds_session_cancel(void);
void ds_session_view(DsView *view, uint32_t selected, uint32_t page_size, bool follow);
bool ds_session_running(void);
void ds_session_dispose(void);
const char *ds_outcome_name(DsOutcome outcome);
const char *ds_spindle_profile_name(DsSpindleProfile profile);

#endif
