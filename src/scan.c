#include "scan.h"

#include <stddef.h>

typedef struct {
    DsReadFn read;
    DsCancelFn cancelled;
    DsGapFn gap;
    void *context;
    uint64_t cursor;
    uint64_t budget_us;
    uint32_t sector_bytes;
    uint32_t min_size;
    DsBlockResult result;
} BlockScan;

static void emit_gap(const BlockScan *scan, uint64_t end, DsBlockState state)
{
    if (!scan->gap)
        return;
    const DsGap gap = {
        .offset = scan->cursor,
        .length = (uint32_t)(end - scan->cursor),
        .state = state,
        .status = scan->result.last_status,
    };
    scan->gap(scan->context, &gap);
}

static void check_cancel(BlockScan *scan)
{
    if (scan->result.stop == DS_STOP_NONE && scan->cancelled && scan->cancelled(scan->context))
        scan->result.stop = DS_STOP_CANCELLED;
}

static void record_read(BlockScan *scan, uint32_t length, DsIoResult io)
{
    DsBlockResult *const result = &scan->result;
    uint32_t bytes = io.bytes <= length ? io.bytes : 0;
    if (scan->sector_bytes)
        bytes -= bytes % scan->sector_bytes;
    result->attempts++;
    result->latency_us += io.latency_us;
    result->last_status = io.status;
    if (!result->had_failure && (io.kind != DS_IO_OK || bytes != length)) {
        result->had_failure = true;
        result->first_failure_status = io.status;
    }

    scan->cursor += bytes;
    result->read_bytes += bytes;
    if (io.kind == DS_IO_MEDIA_CHANGED)
        result->stop = DS_STOP_MEDIA_CHANGED;
    check_cancel(scan);
}

/* Each completed range advances the cursor exactly once across each byte.
 * Smaller ranges start at the remaining suffix after any partial success. */
static void scan_range(BlockScan *scan, uint64_t end, uint32_t part_size,
                       unsigned extra_attempts, unsigned attempts_used)
{
    for (unsigned attempt = attempts_used; attempt <= extra_attempts && scan->cursor < end; attempt++) {
        check_cancel(scan);
        if (scan->result.stop != DS_STOP_NONE)
            return;
        if (scan->budget_us && scan->result.latency_us >= scan->budget_us) {
            scan->result.stop = DS_STOP_RETRY_BUDGET;
            return;
        }
        if (attempt != 0)
            scan->result.retry_calls++;
        const uint32_t length = (uint32_t)(end - scan->cursor);
        record_read(scan, length, scan->read(scan->context, scan->cursor, length));
    }
    if (scan->cursor == end || scan->result.stop != DS_STOP_NONE)
        return;

    /* A refinement must be smaller than the failed remainder. */
    if (part_size > scan->min_size && end - scan->cursor <= part_size)
        part_size = scan->min_size;
    if (end - scan->cursor <= part_size)
        part_size = 0;

    if (part_size == 0) {
        scan->result.unread_bytes += (uint32_t)(end - scan->cursor);
        emit_gap(scan, end, DS_RED);
        scan->cursor = end;
        return;
    }

    const uint32_t next_size = part_size > scan->min_size ? scan->min_size : 0;
    while (scan->cursor < end && scan->result.stop == DS_STOP_NONE) {
        const uint64_t remaining = end - scan->cursor;
        const uint32_t length = remaining < part_size ? (uint32_t)remaining : part_size;
        scan_range(scan, scan->cursor + length, next_size, DS_SUBDIVISION_EXTRA_ATTEMPTS, 0);
    }
}

static DsBlockResult scan_block(uint64_t offset, uint32_t length, uint64_t budget_us, uint32_t sector_bytes,
                                const DsIoResult *initial, DsReadFn read,
                                DsCancelFn cancelled, DsGapFn gap, void *context)
{
    BlockScan scan = {
        .read = read, .cancelled = cancelled, .gap = gap, .context = context,
        .cursor = offset, .budget_us = budget_us,
        .sector_bytes = sector_bytes, .min_size = sector_bytes ? sector_bytes : DS_MIN_SIZE,
    };
    if (!read || length == 0 || length > DS_BLOCK_SIZE || offset > UINT64_MAX - length ||
        (sector_bytes && (offset % sector_bytes || length % sector_bytes))) {
        scan.result.stop = DS_STOP_INVALID_RANGE;
        scan.result.unchecked_bytes = length;
        return scan.result;
    }

    const uint64_t end = offset + length;
    if (initial)
        record_read(&scan, length, *initial);
    scan_range(&scan, end, sector_bytes ? sector_bytes : DS_MIDDLE_SIZE, DS_EXTRA_ATTEMPTS, initial ? 1 : 0);
    if (scan.cursor < end) {
        scan.result.unchecked_bytes = (uint32_t)(end - scan.cursor);
        emit_gap(&scan, end, DS_GRAY);
    }

    if (scan.result.unread_bytes)
        scan.result.state = DS_RED;
    else if (!scan.result.unchecked_bytes)
        scan.result.state = scan.result.had_failure ? DS_YELLOW : DS_GREEN;
    return scan.result;
}

DsBlockResult ds_scan_block(uint64_t offset, uint32_t length, DsReadFn read,
                            DsCancelFn cancelled, DsGapFn gap, void *context)
{
    return scan_block(offset, length, 0, 0, NULL, read, cancelled, gap, context);
}

DsBlockResult ds_scan_block_with_budget(uint64_t offset, uint32_t length, uint64_t budget_us,
                                        DsReadFn read, DsCancelFn cancelled, DsGapFn gap, void *context)
{
    return scan_block(offset, length, budget_us, 0, NULL, read, cancelled, gap, context);
}

DsBlockResult ds_scan_sector_block_with_budget(uint64_t offset, uint32_t length, uint32_t sector_bytes,
                                               uint64_t budget_us, DsReadFn read,
                                               DsCancelFn cancelled, DsGapFn gap, void *context)
{
    if (sector_bytes == 0)
        return (DsBlockResult){.stop = DS_STOP_INVALID_RANGE, .unchecked_bytes = length};
    return scan_block(offset, length, budget_us, sector_bytes, NULL, read, cancelled, gap, context);
}

DsBlockResult ds_scan_block_seeded(uint64_t offset, uint32_t length, const DsIoResult *initial,
                                   DsReadFn read, DsCancelFn cancelled, DsGapFn gap, void *context)
{
    return scan_block(offset, length, 0, 0, initial, read, cancelled, gap, context);
}
