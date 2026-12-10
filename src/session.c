#include "session.h"

#include "open_policy.h"
#include "optical.h"
#include "report.h"
#include "spindle_control.h"
#include "xsdk/kernel.h"
#include "xsdk/thread.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

enum {
    QUICK_BYTES = DS_MIDDLE_SIZE, CHECKPOINT_US = 5000000, SAMPLE_US = 1000000,
    BENCH_WINDOW_TILES = 32, BENCH_AUDIO_WINDOW_TILES = 128, SPINDLE_SETTLE_MS = 3000, SPINDLE_POLL_MS = 50,
    AUDIO_BLOCK_BYTES = OPTICAL_AUDIO_REQUEST_SECTORS * OPTICAL_AUDIO_SECTOR_BYTES,
    AUDIO_BUFFER_ALIGNMENT = 4096,
};

typedef struct {
    DsTile tile;
    uint32_t file;
} Cell;

typedef struct {
    RTL_CRITICAL_SECTION lock;
    HANDLE worker;
    atomic_bool cancel;
    DsPhase phase;
    DsOutcome outcome;
    DsMode mode;
    DiscDriveInfo drive;
    bool drive_request_busy;
    OpticalInventory inventory;
    Cell *cells;
    uint32_t cell_count, current_cell, shown_files;
    DsSpindleProfile dvd_profile, cd_profile;
    DsSpindleReport spindle;
    uint64_t inventory_bytes, planned_bytes, read_bytes, unread_bytes;
    uint64_t started_us, finished_us, speed_sample_us, speed_sample_bytes, pending_read_start_us;
    uint64_t pending_open_start_us;
    uint32_t open_attempt, open_failed_files, open_failure_streak;
    uint32_t speed[DS_SPEED_POINTS], peak_bps, worker_status;
    size_t speed_count, next_speed;
    int report_errno;
    char report_path[DS_REPORT_PATH];
} DiscSession;

static DiscSession session;
static DsSpindlePolicy dvd_spindle_policy, cd_spindle_policy;
static DiscSpindle spindle_device;
static DiscCdSpindle cd_spindle_device;

uint64_t ds_now_us(void)
{
    struct timespec now = { 0 };
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000 + (uint64_t)now.tv_nsec / 1000;
}

static void lock(void)
{
    RtlEnterCriticalSection(&session.lock);
}

static void unlock(void)
{
    RtlLeaveCriticalSection(&session.lock);
}

static bool cancelled(void *context)
{
    (void)context;
    return atomic_load_explicit(&session.cancel, memory_order_acquire);
}

const char *ds_outcome_name(DsOutcome outcome)
{
    static const char *const labels[] = {
        "running", "complete", "cancelled", "media_removed", "inventory_incomplete",
        "no_files", "resource_error", "report_error", "spindle_error", "retry_budget_exhausted",
        "file_access_incomplete"
    };
    return labels[outcome];
}

const char *ds_spindle_profile_name(DsSpindleProfile profile)
{
    static const char *const labels[] = {
        "Auto", "Quiet", "Slow", "Fast", "Full", "CD Profile 1", "CD Profile 2",
    };
    return (unsigned)profile <= DS_SPINDLE_CD_PROFILE_2 ? labels[profile] : "Unknown";
}

static void sample_speed_locked(uint64_t now, bool final)
{
    if (!session.started_us || now <= session.speed_sample_us)
        return;
    const uint64_t duration = now - session.speed_sample_us;
    if (duration < SAMPLE_US && !final)
        return;
    const uint64_t bytes = session.read_bytes - session.speed_sample_bytes;
    if (duration < SAMPLE_US / 4 && (!bytes || session.speed_count))
        return;
    const double bps = (double)bytes * 1e6 / duration;
    const uint32_t clipped = bps >= UINT32_MAX ? UINT32_MAX : (uint32_t)bps;
    session.speed[session.next_speed] = clipped;
    if (session.speed_count < DS_SPEED_POINTS)
        ++session.speed_count;
    session.next_speed = (session.next_speed + 1) % DS_SPEED_POINTS;
    if (clipped > session.peak_bps)
        session.peak_bps = clipped;
    session.speed_sample_us = now;
    session.speed_sample_bytes = session.read_bytes;
}

static void make_cell(Cell *cell, size_t file, uint64_t offset, uint32_t length, DsSpindleProfile profile)
{
    cell->file = (uint32_t)file;
    cell->tile.offset = offset;
    cell->tile.length = length;
    cell->tile.profile = profile;
    cell->tile.result.unchecked_bytes = length;
}

static uint32_t make_samples(Cell *cells, const OpticalInventory *inventory, DsSummary *summary)
{
    const uint32_t request_bytes = summary->max_request_bytes;
    size_t first = SIZE_MAX, largest = SIZE_MAX, executable = SIZE_MAX;
    for (size_t i = 0; i < inventory->count; ++i) {
        const OpticalFile *file = &inventory->files[i];
        if (!file->size)
            continue;
        if (first == SIZE_MAX)
            first = i;
        if (largest == SIZE_MAX || file->size > inventory->files[largest].size)
            largest = i;
        if (strcasecmp(file->path, OPTICAL_ROOT "default.xex") == 0)
            executable = i;
    }
    if (first == largest || first == executable) {
        for (size_t i = 0; i < inventory->count; ++i) {
            if (i != largest && i != executable && inventory->files[i].size) {
                first = i;
                break;
            }
        }
    }
    uint32_t count = 0;
    for (size_t i = 0; i < inventory->count; ++i) {
        if (i != first && i != largest && i != executable)
            continue;
        const uint64_t bytes = inventory->files[i].size;
        const uint32_t length = bytes < request_bytes ? (uint32_t)bytes : request_bytes;
        make_cell(&cells[count++], i, 0, length, summary->spindle.profile);
        summary->planned_bytes += length;
        if (i == largest && bytes >= 3 * (uint64_t)request_bytes) {
            uint64_t middle = (bytes - length) / 2;
            if (inventory->audio_cd)
                middle -= middle % OPTICAL_AUDIO_SECTOR_BYTES;
            make_cell(&cells[count++], i, middle, length, summary->spindle.profile);
            make_cell(&cells[count++], i, bytes - length, length, summary->spindle.profile);
            summary->planned_bytes += length * 2;
        }
    }
    return count;
}

static bool make_benchmark(const OpticalInventory *inventory, Cell **cells, DsSummary *summary)
{
    const uint32_t windows = inventory->audio_cd && summary->profiles[1].profile == DS_SPINDLE_AUTO
        ? 1 : DS_PROFILE_COUNT;
    if (!inventory->count)
        return true;
    size_t largest = 0;
    for (size_t i = 1; i < inventory->count; ++i) {
        if (inventory->files[i].size > inventory->files[largest].size)
            largest = i;
    }
    const uint64_t file_size = inventory->files[largest].size;
    const uint32_t distinct_ranges = inventory->audio_cd ? 1 : windows;
    uint32_t block_bytes = summary->max_request_bytes;
    if (inventory->audio_cd && file_size < block_bytes) {
        block_bytes = (uint32_t)file_size;
        block_bytes -= block_bytes % OPTICAL_AUDIO_SECTOR_BYTES;
    }
    if (!block_bytes)
        return true;
    const uint64_t available = file_size / block_bytes / distinct_ranges;
    const uint32_t tile_limit = inventory->audio_cd ? BENCH_AUDIO_WINDOW_TILES : BENCH_WINDOW_TILES;
    const uint32_t tiles = available < tile_limit ? (uint32_t)available : tile_limit;
    if (!tiles)
        return true;
    *cells = calloc(windows * tiles, sizeof **cells);
    if (!*cells)
        return false;
    const uint64_t window_bytes = (uint64_t)tiles * block_bytes;
    summary->planned_bytes = windows * window_bytes;
    const uint64_t center = (file_size - distinct_ranges * window_bytes) / 2;
    uint64_t offset = center - center % block_bytes;
    for (uint32_t window = 0; window < windows; ++window) {
        if (inventory->audio_cd)
            offset = center - center % block_bytes;
        const DsSpindleProfile profile = summary->profiles[window].profile;
        summary->profiles[window].planned_bytes = window_bytes;
        for (uint32_t i = 0; i < tiles; ++i) {
            make_cell(&(*cells)[summary->total_cells++], largest, offset, block_bytes, profile);
            offset += block_bytes;
        }
    }
    return true;
}

static bool make_plan(const OpticalInventory *inventory, Cell **cells, DsSummary *summary)
{
    uint32_t *count = &summary->total_cells;
    if (inventory->count > UINT32_MAX)
        return false;
    if (summary->mode == DS_BENCHMARK)
        return make_benchmark(inventory, cells, summary);
    if (summary->mode == DS_QUICK) {
        *cells = calloc(5, sizeof **cells);
        if (!*cells)
            return false;
        *count = make_samples(*cells, inventory, summary);
        return true;
    }

    const uint32_t block_bytes = summary->max_request_bytes;
    uint64_t number = 0;
    for (size_t i = 0; i < inventory->count; ++i) {
        const uint64_t size = inventory->files[i].size;
        number += size / block_bytes + (size % block_bytes != 0);
    }
    if (number > UINT32_MAX || number > SIZE_MAX / sizeof **cells)
        return false;
    if (number) {
        *cells = calloc((size_t)number, sizeof **cells);
        if (!*cells)
            return false;
    }
    for (size_t i = 0; i < inventory->count; ++i) {
        const uint64_t size = inventory->files[i].size;
        for (uint64_t offset = 0; offset < size;) {
            const uint32_t length = size - offset < block_bytes ? (uint32_t)(size - offset) : block_bytes;
            make_cell(&(*cells)[(*count)++], i, offset, length, summary->spindle.profile);
            offset += length;
        }
    }
    summary->planned_bytes = inventory->total_bytes;
    return true;
}

typedef struct {
    OpticalHandle handle;
    const char *path;
    DsReport *report;
    unsigned char *buffer;
    bool checksum, audio_cd;
    uint32_t audio_lba;
    uint32_t crc;
} Reader;

static DsOpenAttempt try_open_file(void *opaque, uint32_t attempt)
{
    Reader *reader = opaque;
    lock();
    const uint64_t start = ds_now_us();
    session.pending_open_start_us = start;
    session.open_attempt = attempt;
    unlock();
    const uint32_t status = reader->audio_cd ? optical_audio_open(&reader->handle) :
        optical_open(reader->path, &reader->handle);
    const uint64_t elapsed = ds_now_us() - start;
    lock();
    session.open_attempt = 0;
    unlock();
    ds_report_open_attempt(reader->report, reader->path, attempt, elapsed, status);
    DsIoKind kind = DS_IO_ERROR;
    if (optical_status_ok(status))
        kind = DS_IO_OK;
    else if (optical_status_media_removed(status))
        kind = DS_IO_MEDIA_CHANGED;
    return (DsOpenAttempt){.status = status, .latency_us = elapsed, .kind = kind};
}

static uint32_t crc32_update(uint32_t crc, const unsigned char *data, uint32_t bytes)
{
    while (bytes--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? UINT32_C(0xedb88320) : 0);
    }
    return crc;
}

static OpticalRead read_audio(Reader *reader, uint64_t offset, uint32_t length)
{
    const uint64_t lba = reader->audio_lba + offset / OPTICAL_AUDIO_SECTOR_BYTES;
    const uint32_t sectors = length / OPTICAL_AUDIO_SECTOR_BYTES;
    if (offset % OPTICAL_AUDIO_SECTOR_BYTES || length % OPTICAL_AUDIO_SECTOR_BYTES ||
        !sectors || sectors > OPTICAL_AUDIO_REQUEST_SECTORS || lba + sectors - 1 > UINT32_MAX)
        return (OpticalRead){.status = (uint32_t)STATUS_INVALID_PARAMETER};

    OpticalRead read = optical_audio_read(reader->handle, (uint32_t)lba, sectors, reader->buffer);
    if (read.bytes <= length)
        read.bytes -= read.bytes % OPTICAL_AUDIO_SECTOR_BYTES;
    return read;
}

static DsIoResult read_optical(void *opaque, uint64_t offset, uint32_t length)
{
    Reader *reader = opaque;
    const uint64_t start = ds_now_us();
    lock();
    session.pending_read_start_us = start;
    unlock();
    const OpticalRead read = reader->audio_cd ? read_audio(reader, offset, length) :
        optical_read(reader->handle, offset, reader->buffer, length);
    const uint64_t elapsed = ds_now_us() - start;
    lock();
    session.pending_read_start_us = 0;
    unlock();
    const bool media_changed = read.media_changed || optical_status_media_removed(read.status);
    const bool success = !media_changed && optical_status_ok(read.status);
    const DsIoKind kind = media_changed ? DS_IO_MEDIA_CHANGED : success ? DS_IO_OK : DS_IO_ERROR;
    const uint32_t bytes = media_changed ? 0 : read.bytes;
    if (success && bytes <= length && reader->checksum)
        reader->crc = crc32_update(reader->crc, reader->buffer, bytes);
    return (DsIoResult){ .bytes = bytes, .status = read.status, .latency_us = elapsed, .kind = kind };
}

static void report_gap(void *opaque, const DsGap *gap)
{
    Reader *reader = opaque;
    ds_report_gap(reader->report, reader->path, gap->offset, gap->length, gap->state,
                  gap->state == DS_RED ? &gap->status : NULL);
}

static void record_tile(Cell *cell, const DsTile *tile, DsSummary *summary)
{
    const DsBlockResult *result = &tile->result;
    summary->read_bytes += result->read_bytes;
    summary->unread_bytes += result->unread_bytes;
    summary->attempts += result->attempts;
    summary->retries += result->retry_calls;
    summary->io_us += result->latency_us;
    if (result->stop == DS_STOP_RETRY_BUDGET) {
        ++summary->limited_blocks;
        summary->limited_bytes += result->unchecked_bytes;
    }
    if (result->read_bytes == tile->length && result->latency_us >= DS_RETRY_BUDGET_US)
        ++summary->slow_read_blocks;
    if (summary->mode == DS_BENCHMARK) {
        DsProfileStats *profile = &summary->profiles[tile->profile == DS_SPINDLE_AUTO ? 0 : 1];
        profile->read_bytes += result->read_bytes;
        profile->requests += result->attempts;
        profile->io_us += result->latency_us;
    }
    switch (result->state) {
    case DS_GREEN: ++summary->green; --summary->gray; break;
    case DS_YELLOW: ++summary->yellow; --summary->gray; break;
    case DS_RED: ++summary->red; --summary->gray; break;
    case DS_GRAY: break;
    }
    lock();
    cell->tile = *tile;
    session.read_bytes = summary->read_bytes;
    session.unread_bytes = summary->unread_bytes;
    sample_speed_locked(ds_now_us(), false);
    unlock();
}

static void report_remainder(DsReport *report, const Cell *cells, uint32_t cursor, uint32_t count)
{
    while (cursor < count) {
        const Cell *first = &cells[cursor++];
        const uint64_t offset = first->tile.offset;
        uint64_t end = offset + first->tile.length;
        while (cursor < count && cells[cursor].file == first->file && cells[cursor].tile.offset == end)
            end += cells[cursor++].tile.length;
        ds_report_gap(report, session.inventory.files[first->file].path, offset, end - offset, DS_GRAY, NULL);
    }
}

static void update_summary_time(DsSummary *summary, bool final)
{
    const uint64_t now = ds_now_us();
    lock();
    sample_speed_locked(now, final);
    summary->elapsed_us = session.started_us ? now - session.started_us : 0;
    summary->peak_bps = session.peak_bps;
    if (final)
        session.finished_us = now;
    unlock();
}

static DsOutcome stopped(DsStopReason stop)
{
    switch (stop) {
    case DS_STOP_CANCELLED: return DS_CANCELLED;
    case DS_STOP_MEDIA_CHANGED: return DS_MEDIA_REMOVED;
    case DS_STOP_INVALID_RANGE: return DS_RESOURCE_ERROR;
    case DS_STOP_NONE:
    case DS_STOP_RETRY_BUDGET: return DS_RUNNING;
    }
    return DS_RESOURCE_ERROR;
}

static void publish_spindle(const DsSpindleReport *spindle, DsPhase phase)
{
    lock();
    session.spindle = *spindle;
    session.phase = phase;
    unlock();
}

static bool prepare_spindle(DsSummary *summary, DsSpindleProfile profile, bool audio_cd)
{
    DsSpindleReport state = { .profile = profile };
    DsSpindleBackend backend = { 0 };
    DsSpindlePolicy *const policy = audio_cd ? &cd_spindle_policy : &dvd_spindle_policy;
    const DsSpindlePolicy *const other = audio_cd ? &dvd_spindle_policy : &cd_spindle_policy;
    const bool other_restore_failed = other->restore_attempted && !other->restore.ok;
    const bool fixed = profile != DS_SPINDLE_AUTO;
    if (fixed && !other_restore_failed) {
        publish_spindle(&state, DS_SPINDLE);
        if (!policy->restore_attempted || policy->restore.ok) {
            state.backend_busy = session.drive_request_busy;
            if (!state.backend_busy) {
                const NTSTATUS status = audio_cd ? disc_cd_spindle_open(&cd_spindle_device, &backend) :
                    disc_spindle_open(&spindle_device, &backend);
                state.backend_failed = status != STATUS_SUCCESS;
                state.backend_status = (uint32_t)status;
            }
        }
    }

    state.start = other_restore_failed ? DS_SPINDLE_START_RESTORE_BLOCKED :
        ds_spindle_prepare(policy, profile, &backend);
    state.prepared = true;
    if (audio_cd)
        state.cd = cd_spindle_device.report;
    if (other_restore_failed) {
        state.prior_restore_blocked = true;
        state.prior_restore_status = other->restore.status;
    } else if (state.start == DS_SPINDLE_START_RESTORE_BLOCKED) {
        state.restore_attempted = policy->restore_attempted;
        state.restore_ok = policy->restore.ok;
        state.restore_status = policy->restore.status;
    } else {
        state.apply_attempted = policy->apply_attempted;
        state.apply_status = policy->apply.status;
    }
    const bool ready = state.start == DS_SPINDLE_START_AUTO || state.start == DS_SPINDLE_START_APPLIED;
    if (summary->mode != DS_BENCHMARK || summary->profiles[1].profile == DS_SPINDLE_AUTO || fixed || !ready)
        summary->spindle = state;
    publish_spindle(&state, fixed ? DS_SPINDLE : DS_READING);
    if (!ready) {
        const uint32_t status = state.backend_failed ? state.backend_status : state.apply_status;
        if (optical_status_media_removed(status))
            summary->outcome = DS_MEDIA_REMOVED;
        else
            summary->outcome = cancelled(NULL) ? DS_CANCELLED : DS_SPINDLE_ERROR;
        return false;
    }

    if (fixed) {
        // The motor needs time to respond. Cancellation can skip this wait
        // before any further data request. Cleanup can still restore the profile.
        for (unsigned waited = 0; waited < SPINDLE_SETTLE_MS && !cancelled(NULL); waited += SPINDLE_POLL_MS)
            xsdk_thread_sleep(SPINDLE_POLL_MS);
    }
    if (cancelled(NULL)) {
        summary->outcome = DS_CANCELLED;
        return false;
    }
    publish_spindle(&state, DS_READING);
    return true;
}

static void finish_spindle(DsSummary *summary, bool audio_cd)
{
    DsSpindlePolicy *const policy = audio_cd ? &cd_spindle_policy : &dvd_spindle_policy;
    if (policy->restore_pending) {
        if (audio_cd)
            cd_spindle_device.media_changed = summary->outcome == DS_MEDIA_REMOVED;
        const bool restored = ds_spindle_finish(policy);
        summary->spindle.restore_attempted = policy->restore_attempted;
        summary->spindle.restore_ok = restored;
        summary->spindle.restore_status = policy->restore.status;
        if (audio_cd)
            summary->spindle.cd = cd_spindle_device.report;
        if (audio_cd && !restored && summary->outcome == DS_COMPLETE)
            summary->outcome = DS_SPINDLE_ERROR;
        publish_spindle(&summary->spindle, DS_SAVING);
        if (restored)
            xsdk_thread_sleep(SPINDLE_SETTLE_MS);
    }
    if (audio_cd)
        disc_cd_spindle_close(&cd_spindle_device);
    else
        disc_spindle_close(&spindle_device);
}

static void read_tile(DsReport *report, DsSummary *summary, Reader *reader, Cell *cell)
{
    DsTile tile = cell->tile;
    reader->crc = UINT32_MAX;
    if (reader->audio_cd)
        tile.result = ds_scan_sector_block_with_budget(tile.offset, tile.length, OPTICAL_AUDIO_SECTOR_BYTES,
                                                       DS_RETRY_BUDGET_US, read_optical, cancelled, report_gap, reader);
    else
        tile.result = ds_scan_block_with_budget(tile.offset, tile.length, DS_RETRY_BUDGET_US,
                                               read_optical, cancelled, report_gap, reader);
    summary->outcome = stopped(tile.result.stop);
    const uint32_t crc = reader->crc ^ UINT32_MAX;
    ds_report_tile(report, reader->path, &tile,
                   reader->checksum && tile.result.read_bytes == tile.length ? &crc : NULL);
    record_tile(cell, &tile, summary);
}

static void run_plan(DsReport *report, DsSummary *summary, Reader *reader, Cell *cells, uint32_t count)
{
    uint32_t cursor = 0, opened_file = UINT32_MAX;
    DsOpenResult open = {0};
    bool handle_open = false;
    bool prepared = false;
    DsSpindleProfile active = DS_SPINDLE_AUTO;
    uint64_t checkpoint = ds_now_us() + CHECKPOINT_US;
    while (cursor < count && summary->outcome == DS_RUNNING) {
        if (cancelled(NULL)) {
            summary->outcome = DS_CANCELLED;
            break;
        }
        lock();
        session.current_cell = cursor;
        unlock();
        Cell *cell = &cells[cursor];
        DsTile tile = cell->tile;
        const OpticalFile *const file = &session.inventory.files[cell->file];
        reader->path = file->path;
        reader->audio_lba = file->audio_lba;
        if (cell->file != opened_file) {
            if (handle_open)
                optical_close(reader->handle);
            open = ds_open_with_budget(DS_OPEN_BUDGET_US, try_open_file, cancelled, reader);
            handle_open = open.kind == DS_OPEN_OK;
            opened_file = cell->file;
            summary->open_attempts += open.attempts;
            summary->open_latency_us += open.latency_us;
            if (open.kind == DS_OPEN_CANCELLED && !open.attempts) {
                summary->outcome = DS_CANCELLED;
                break;
            }
            lock();
            if (handle_open) {
                session.open_failure_streak = 0;
            } else if (open.kind == DS_OPEN_FAILED || open.kind == DS_OPEN_BUDGET) {
                ++summary->open_failed_files;
                if (open.kind == DS_OPEN_BUDGET)
                    ++summary->open_limited_files;
                session.open_failed_files = summary->open_failed_files;
                if (++session.open_failure_streak > summary->open_longest_failure_streak)
                    summary->open_longest_failure_streak = session.open_failure_streak;
            }
            unlock();
        }
        if (handle_open) {
            if (cancelled(NULL)) {
                summary->outcome = DS_CANCELLED;
                break;
            }
            if (!prepared || active != tile.profile) {
                if (!prepare_spindle(summary, tile.profile, reader->audio_cd))
                    break;
                active = tile.profile;
                prepared = true;
            }
            read_tile(report, summary, reader, cell);
            ++cursor;
        } else {
            tile.open_failed = true;
            tile.open_limited = open.kind == DS_OPEN_BUDGET;
            tile.open_status = open.last_status;
            if (open.kind == DS_OPEN_MEDIA_CHANGED) {
                tile.result.stop = DS_STOP_MEDIA_CHANGED;
                summary->outcome = DS_MEDIA_REMOVED;
            } else if (open.kind == DS_OPEN_CANCELLED) {
                tile.result.stop = DS_STOP_CANCELLED;
                summary->outcome = DS_CANCELLED;
            } else {
                ++summary->open_failed_blocks;
                summary->open_failed_bytes += tile.length;
            }
            ds_report_gap(report, reader->path, tile.offset, tile.length, tile.result.state, &open.last_status);
            ds_report_tile(report, reader->path, &tile, NULL);
            record_tile(cell, &tile, summary);
            ++cursor;
        }

        const uint64_t now = ds_now_us();
        if (summary->outcome == DS_RUNNING && now >= checkpoint) {
            update_summary_time(summary, false);
            if (!ds_report_checkpoint(report, summary))
                summary->outcome = DS_REPORT_ERROR;
            checkpoint = now + CHECKPOINT_US;
        }
    }
    if (handle_open)
        optical_close(reader->handle);
    if (summary->outcome == DS_RUNNING) {
        if (cancelled(NULL))
            summary->outcome = DS_CANCELLED;
        else if (!session.inventory.complete)
            summary->outcome = DS_INCOMPLETE_INVENTORY;
        else if (summary->open_failed_blocks)
            summary->outcome = DS_PARTIAL_FILE_ACCESS;
        else if (summary->limited_blocks)
            summary->outcome = DS_PARTIAL_RETRY_BUDGET;
        else
            summary->outcome = DS_COMPLETE;
    }
    report_remainder(report, cells, cursor, count);
}

static uint32_t scan_worker(void *context)
{
    (void)context;
    DsReport report = { 0 };
    DsSummary summary = {
        .mode = session.mode, .drive = session.drive,
        .max_request_bytes = session.mode == DS_QUICK ? QUICK_BYTES : DS_BLOCK_SIZE,
        .spindle = { .profile = session.dvd_profile },
    };
    if (summary.mode == DS_BENCHMARK)
        summary.profiles[1].profile = session.dvd_profile;
    Cell *cells = NULL;
    Reader reader = { .report = &report, .checksum = summary.mode == DS_QUICK };
    if (!ds_report_begin(&report)) {
        summary.outcome = DS_REPORT_ERROR;
        goto finish;
    }
    lock();
    snprintf(session.report_path, sizeof session.report_path, "%s", report.directory);
    unlock();
    if (!ds_report_checkpoint(&report, &summary)) {
        summary.outcome = DS_REPORT_ERROR;
        goto finish;
    }

    reader.audio_cd = !cancelled(NULL) && optical_audio_cd_present();
    if (reader.audio_cd) {
        summary.max_request_bytes = AUDIO_BLOCK_BYTES;
        summary.spindle = (DsSpindleReport){ .profile = session.cd_profile };
        if (summary.mode == DS_BENCHMARK)
            summary.profiles[1].profile = session.cd_profile;
        lock();
        session.inventory.audio_cd = true;
        session.spindle = (DsSpindleReport){
            .profile = summary.mode == DS_BENCHMARK ? DS_SPINDLE_AUTO : session.cd_profile,
        };
        unlock();
    }
    OpticalInventory inventory = reader.audio_cd ? optical_audio_inventory(cancelled, NULL) :
        optical_inventory(cancelled, NULL);
    inventory.audio_cd = reader.audio_cd;
    lock();
    session.inventory = inventory;
    session.shown_files = (uint32_t)inventory.count;
    session.inventory_bytes = inventory.total_bytes;
    unlock();
    summary.inventory = &session.inventory;
    for (size_t i = 0; i < inventory.count; ++i)
        ds_report_file(&report, &inventory.files[i]);
    if (!make_plan(&inventory, &cells, &summary)) {
        summary.outcome = DS_RESOURCE_ERROR;
        goto finish;
    }
    summary.gray = summary.total_cells;
    lock();
    session.cells = cells;
    session.cell_count = summary.total_cells;
    session.planned_bytes = summary.planned_bytes;
    unlock();
    if (inventory.cancelled || cancelled(NULL))
        summary.outcome = DS_CANCELLED;
    else if (inventory.media_changed)
        summary.outcome = DS_MEDIA_REMOVED;
    else if (!summary.total_cells)
        summary.outcome = inventory.complete ? DS_NO_FILES : DS_INCOMPLETE_INVENTORY;

    if (summary.outcome == DS_RUNNING && !reader.audio_cd) {
        summary.execution_status = optical_execution_id(&summary.execution_id, &summary.execution_io_status,
                                                        cancelled, NULL);
        summary.execution_attempted = true;
        if (optical_status_media_removed(summary.execution_io_status))
            summary.outcome = DS_MEDIA_REMOVED;
        else if (cancelled(NULL))
            summary.outcome = DS_CANCELLED;
    }
    if (summary.outcome == DS_RUNNING) {
        reader.buffer = reader.audio_cd ?
            MmAllocatePhysicalMemoryEx(0, summary.max_request_bytes, PAGE_READWRITE, 0, UINT32_MAX,
                                       AUDIO_BUFFER_ALIGNMENT) : malloc(summary.max_request_bytes);
        if (!reader.buffer)
            summary.outcome = DS_RESOURCE_ERROR;
    }
    if (summary.outcome == DS_RUNNING && !ds_report_checkpoint(&report, &summary))
        summary.outcome = DS_REPORT_ERROR;
    if (summary.outcome == DS_RUNNING) {
        lock();
        session.phase = DS_READING;
        session.started_us = ds_now_us();
        session.speed_sample_us = session.started_us;
        unlock();
        run_plan(&report, &summary, &reader, cells, summary.total_cells);
    } else {
        report_remainder(&report, cells, 0, summary.total_cells);
    }

finish:
    update_summary_time(&summary, true);
    lock();
    session.phase = DS_SAVING;
    unlock();
    finish_spindle(&summary, reader.audio_cd);
    if (reader.audio_cd && reader.buffer)
        MmFreePhysicalMemory(0, reader.buffer);
    else
        free(reader.buffer);
    if (report.csv && !ds_report_checkpoint(&report, &summary))
        summary.outcome = DS_REPORT_ERROR;
    if (!ds_report_close(&report))
        summary.outcome = DS_REPORT_ERROR;
    lock();
    session.outcome = summary.outcome;
    session.report_errno = report.error;
    session.phase = DS_FINISHED;
    unlock();
    return 0;
}

void ds_session_init(void)
{
    RtlInitializeCriticalSection(&session.lock);
}

void ds_session_dispose(void)
{
    if (session.worker) {
        NtWaitForSingleObjectEx(session.worker, 0, 0, NULL);
        NtClose(session.worker);
        session.worker = 0;
    }
    optical_inventory_free(&session.inventory);
    free(session.cells);
    session.cells = NULL;
}

bool ds_session_start(DsMode mode, const DiscDriveInfo *drive, DsSpindleProfile dvd_profile,
                      DsSpindleProfile cd_profile)
{
    if (ds_session_running())
        return false;
    ds_session_dispose();
    lock();
    session.phase = DS_INVENTORY;
    session.outcome = DS_RUNNING;
    session.mode = mode;
    session.dvd_profile = mode == DS_BENCHMARK && dvd_profile == DS_SPINDLE_AUTO ? DS_SPINDLE_PROFILE_4 : dvd_profile;
    session.cd_profile = cd_profile;
    session.spindle = (DsSpindleReport){
        .profile = mode == DS_BENCHMARK ? DS_SPINDLE_AUTO : session.dvd_profile,
    };
    session.drive = *drive;
    session.drive_request_busy = disc_drive_busy();
    session.report_path[0] = 0;
    session.report_errno = 0;
    session.cell_count = 0;
    session.current_cell = 0;
    session.shown_files = 0;
    session.inventory_bytes = 0;
    session.planned_bytes = 0;
    session.read_bytes = 0;
    session.unread_bytes = 0;
    session.started_us = 0;
    session.finished_us = 0;
    session.pending_read_start_us = 0;
    session.pending_open_start_us = 0;
    session.open_attempt = 0;
    session.open_failed_files = 0;
    session.open_failure_streak = 0;
    session.speed_count = 0;
    session.next_speed = 0;
    session.speed_sample_us = 0;
    session.speed_sample_bytes = 0;
    session.peak_bps = 0;
    session.worker_status = 0;
    atomic_store_explicit(&session.cancel, false, memory_order_release);
    unlock();
    const NTSTATUS status = xsdk_thread_create_on(&session.worker, 192 * 1024, scan_worker, NULL, 2);
    if (NT_SUCCESS(status))
        return true;
    lock();
    session.worker = 0;
    session.worker_status = (uint32_t)status;
    session.phase = DS_FINISHED;
    session.outcome = DS_RESOURCE_ERROR;
    unlock();
    return false;
}

bool ds_session_running(void)
{
    lock();
    const bool running = session.phase != DS_IDLE && session.phase != DS_FINISHED;
    unlock();
    return running;
}

void ds_session_cancel(void)
{
    atomic_store_explicit(&session.cancel, true, memory_order_release);
}

void ds_session_view(DsView *view, uint32_t selected, uint32_t page_size, bool follow)
{
    memset(view, 0, sizeof *view);
    const uint64_t now = ds_now_us();
    lock();
    view->mode = session.mode;
    view->phase = session.phase;
    view->outcome = session.outcome;
    view->cancelling = cancelled(NULL);
    view->audio_cd = session.inventory.audio_cd;
    view->cells = session.cell_count;
    view->spindle = session.spindle;
    view->files = session.shown_files;
    view->inventory_bytes = session.inventory_bytes;
    view->planned_bytes = session.planned_bytes;
    view->read_bytes = session.read_bytes;
    view->unread_bytes = session.unread_bytes;
    view->worker_status = session.worker_status;
    view->report_errno = session.report_errno;
    snprintf(view->report_path, sizeof view->report_path, "%s", session.report_path);
    if (session.started_us && now >= session.started_us) {
        view->elapsed_us = (session.finished_us ? session.finished_us : now) - session.started_us;
        if (session.phase == DS_READING)
            sample_speed_locked(now, false);
    }
    if (session.pending_read_start_us && now >= session.pending_read_start_us)
        view->pending_read_us = now - session.pending_read_start_us;
    view->open_failed_files = session.open_failed_files;
    view->open_failure_streak = session.open_failure_streak;
    view->open_attempt = session.open_attempt;
    if (view->open_attempt && session.current_cell < session.cell_count) {
        const Cell *cell = &session.cells[session.current_cell];
        snprintf(view->open_file, sizeof view->open_file, "%s", session.inventory.files[cell->file].path);
        if (now >= session.pending_open_start_us)
            view->pending_open_us = now - session.pending_open_start_us;
    }
    view->speed_count = session.speed_count;
    const size_t oldest = (session.next_speed + DS_SPEED_POINTS - session.speed_count) % DS_SPEED_POINTS;
    for (size_t i = 0; i < session.speed_count; ++i)
        view->speed[i] = session.speed[(oldest + i) % DS_SPEED_POINTS];
    if (session.speed_count)
        view->recent_bps = view->speed[session.speed_count - 1];
    if (page_size > DS_PAGE_CELLS)
        page_size = DS_PAGE_CELLS;
    if (page_size && session.cell_count) {
        if (follow)
            selected = session.current_cell;
        if (selected >= session.cell_count)
            selected = session.cell_count - 1;
        view->selected = selected;
        const Cell *cell = &session.cells[selected];
        view->tile = cell->tile;
        snprintf(view->file, sizeof view->file, "%s", session.inventory.files[cell->file].path);
        view->page_start = selected / page_size * page_size;
        const uint32_t remaining = session.cell_count - view->page_start;
        view->page_cells = remaining < page_size ? remaining : page_size;
        for (uint32_t i = 0; i < view->page_cells; ++i) {
            const DsBlockState state = session.cells[view->page_start + i].tile.result.state;
            view->states[i] = state;
            view->page_checked += state != DS_GRAY;
        }
    }
    unlock();
}
