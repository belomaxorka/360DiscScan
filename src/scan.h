#ifndef DISCSCAN_SCAN_H
#define DISCSCAN_SCAN_H

#include <stdbool.h>
#include <stdint.h>

enum {
    DS_BLOCK_SIZE = 1024 * 1024,
    DS_MIDDLE_SIZE = 64 * 1024,
    DS_MIN_SIZE = 4 * 1024,
    DS_EXTRA_ATTEMPTS = 2,
    DS_SUBDIVISION_EXTRA_ATTEMPTS = 1,
};

typedef enum {
    DS_GRAY,
    DS_GREEN,
    DS_YELLOW,
    DS_RED,
} DsBlockState;

typedef enum {
    DS_STOP_NONE,
    DS_STOP_CANCELLED,
    DS_STOP_MEDIA_CHANGED,
    DS_STOP_INVALID_RANGE,
    DS_STOP_RETRY_BUDGET,
} DsStopReason;

typedef enum {
    DS_IO_OK,
    DS_IO_ERROR,
    DS_IO_MEDIA_CHANGED,
} DsIoKind;

typedef struct {
    uint32_t bytes;
    uint32_t status;
    uint64_t latency_us;
    DsIoKind kind;
} DsIoResult;

typedef struct {
    uint64_t offset;
    uint32_t length;
    DsBlockState state;
    uint32_t status;
} DsGap;

typedef struct {
    DsBlockState state;
    DsStopReason stop;
    uint32_t read_bytes;
    uint32_t unread_bytes;
    uint32_t unchecked_bytes;
    uint32_t attempts;
    uint32_t retry_calls; /* Later attempts at an existing range, including short-read continuation. */
    uint32_t last_status;
    uint32_t first_failure_status;
    uint64_t latency_us;
    bool had_failure;
} DsBlockResult;

/* The reader owns the scratch buffer. bytes counts only a prefix known to be
 * valid for the original medium. status is the backend's unmodified code. */
typedef DsIoResult (*DsReadFn)(void *context, uint64_t offset, uint32_t length);
typedef bool (*DsCancelFn)(void *context);
/* Optional gap callback. Ranges arrive in ascending order, once per interval. */
typedef void (*DsGapFn)(void *context, const DsGap *gap);

DsBlockResult ds_scan_block(uint64_t offset, uint32_t length, DsReadFn read,
                            DsCancelFn cancelled, DsGapFn gap, void *context);

/* Budget is completed I/O time per block. Zero leaves retries unlimited by time.
 * The first request always runs unless cancelled; an in-flight call finishes
 * normally. A budget stop leaves the remainder unchecked. */
DsBlockResult ds_scan_block_with_budget(uint64_t offset, uint32_t length, uint64_t budget_us,
                                        DsReadFn read, DsCancelFn cancelled, DsGapFn gap, void *context);

/* Operates on whole sectors and refines a failed range directly to sectors.
 * A short result advances by the whole-sector portion of its valid prefix. */
DsBlockResult ds_scan_sector_block_with_budget(uint64_t offset, uint32_t length, uint32_t sector_bytes,
                                               uint64_t budget_us, DsReadFn read,
                                               DsCancelFn cancelled, DsGapFn gap, void *context);

/* initial is this tile's portion of an already-issued read. The valid prefix
 * counts even if cancellation has since been requested. Shared request metrics
 * can be tracked by the caller instead of giving each tile the same latency. */
DsBlockResult ds_scan_block_seeded(uint64_t offset, uint32_t length, const DsIoResult *initial,
                                   DsReadFn read, DsCancelFn cancelled, DsGapFn gap, void *context);

#endif
