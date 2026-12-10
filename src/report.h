#ifndef DISCSCAN_REPORT_H
#define DISCSCAN_REPORT_H

#include <stdio.h>

#include "optical.h"
#include "session.h"

typedef struct {
    uint64_t planned_bytes, read_bytes, requests, io_us;
    DsSpindleProfile profile;
} DsProfileStats;

typedef struct {
    FILE *csv, *opens_csv;
    char directory[DS_REPORT_PATH];
    uint64_t rows, open_rows;
    int error;
} DsReport;

typedef struct {
    DsMode mode;
    DsOutcome outcome;
    const OpticalInventory *inventory;
    DiscDriveInfo drive;
    DsSpindleReport spindle;
    XexExecutionId execution_id;
    XexIdStatus execution_status;
    uint32_t execution_io_status;
    bool execution_attempted;
    uint64_t planned_bytes, read_bytes, unread_bytes, attempts, retries, io_us, elapsed_us, limited_bytes;
    uint64_t open_failed_bytes;
    uint64_t open_attempts, open_latency_us;
    uint32_t peak_bps, green, yellow, red, gray, total_cells, max_request_bytes;
    uint32_t limited_blocks, slow_read_blocks, open_failed_blocks;
    uint32_t open_failed_files, open_limited_files, open_longest_failure_streak;
    DsProfileStats profiles[DS_PROFILE_COUNT];
} DsSummary;

bool ds_report_begin(DsReport *report);
void ds_report_file(DsReport *report, const OpticalFile *file);
void ds_report_open_attempt(DsReport *report, const char *path, uint32_t attempt,
                            uint64_t latency_us, uint32_t status);
void ds_report_tile(DsReport *report, const char *path, const DsTile *tile, const uint32_t *crc32);
void ds_report_gap(DsReport *report, const char *path, uint64_t offset, uint64_t length,
                   DsBlockState state, const uint32_t *status);
bool ds_report_checkpoint(DsReport *report, const DsSummary *summary);
bool ds_report_close(DsReport *report);

#endif
