#include "scan.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

enum {
    TEST_LATENCY_US = 11,
    SHORT_PREFIX = 37,
    SECOND_US = 1000000,
    RETRY_BUDGET_US = 30 * SECOND_US,
};

static const uint32_t bad_status = UINT32_C(0xc000003f);
static const uint32_t no_media_status = UINT32_C(0xc0000013);
static const uint64_t test_base = UINT64_C(0x100000123);

typedef enum {
    READ_CLEAN,
    READ_SHORT,
    READ_RETRY,
    READ_DAMAGED,
    READ_CANCEL_AFTER_PARTIAL,
    READ_CANCEL_AFTER_FULL,
    READ_CANCEL_AFTER_FIRST_GAP,
    READ_REMOVED,
    READ_ZERO,
} TestScenario;

typedef struct {
    uint32_t offset, length;
    DsIoResult result;
    bool cancel;
} ReplayRead;

typedef struct {
    TestScenario scenario;
    uint32_t length;
    uint32_t seed_prefix;
    unsigned calls;
    bool cancel;
    const ReplayRead *replay;
    size_t replay_count;
    uint64_t latency_us;
    DsGap gaps[3];
    unsigned gap_count;
} TestDisk;

static DsIoResult fake_read(void *context, uint64_t offset, uint32_t length)
{
    TestDisk *const disk = context;
    CHECK(offset >= test_base && offset <= test_base + disk->length);
    CHECK(length > 0 && length <= test_base + disk->length - offset);
    if (!disk->calls) {
        CHECK(offset == test_base + disk->seed_prefix);
        CHECK(length == disk->length - disk->seed_prefix);
    }

    const unsigned call = disk->calls++;
    if (disk->replay) {
        CHECK(call < disk->replay_count);
        const ReplayRead *const read = &disk->replay[call];
        CHECK(offset == test_base + read->offset && length == read->length);
        disk->cancel |= read->cancel;
        disk->latency_us += read->result.latency_us;
        return read->result;
    }

    DsIoResult result = {.kind = DS_IO_OK, .bytes = length, .latency_us = TEST_LATENCY_US};
    switch (disk->scenario) {
    case READ_CLEAN:
        CHECK(call == 0);
        break;
    case READ_SHORT:
        if (call == 0)
            result.bytes = SHORT_PREFIX;
        else {
            CHECK(call == 1);
            CHECK(offset == test_base + SHORT_PREFIX);
            CHECK(length == disk->length - SHORT_PREFIX);
        }
        break;
    case READ_RETRY:
        CHECK(offset == test_base && length == disk->length);
        if (call == 0) {
            result.kind = DS_IO_ERROR;
            result.bytes = 0;
            result.status = bad_status;
        }
        break;
    case READ_DAMAGED:
    case READ_CANCEL_AFTER_FIRST_GAP: {
        const uint64_t bad = test_base + 3 * DS_MIN_SIZE;
        if (offset < bad + DS_MIN_SIZE && bad < offset + length) {
            result.kind = DS_IO_ERROR;
            result.bytes = 0;
            result.status = bad_status;
        }
        break;
    }
    case READ_CANCEL_AFTER_PARTIAL:
    case READ_CANCEL_AFTER_FULL:
        CHECK(call == 0);
        if (disk->scenario == READ_CANCEL_AFTER_PARTIAL)
            result.bytes = SHORT_PREFIX;
        disk->cancel = true;
        break;
    case READ_REMOVED:
        if (call == 0)
            result.bytes = SHORT_PREFIX;
        else {
            CHECK(call == 1);
            CHECK(offset == test_base + SHORT_PREFIX);
            result.kind = DS_IO_MEDIA_CHANGED;
            result.bytes = 0;
            result.status = no_media_status;
        }
        break;
    case READ_ZERO:
        result.bytes = 0;
        break;
    }
    disk->latency_us += result.latency_us;
    return result;
}

static bool fake_cancel(void *context)
{
    return ((TestDisk *)context)->cancel;
}

static void record_gap(void *context, const DsGap *gap)
{
    TestDisk *const disk = context;
    CHECK(disk->gap_count < sizeof disk->gaps / sizeof disk->gaps[0]);
    CHECK(gap->length > 0);
    if (disk->gap_count) {
        const DsGap *const previous = &disk->gaps[disk->gap_count - 1];
        CHECK(previous->offset + previous->length <= gap->offset);
    }
    disk->gaps[disk->gap_count++] = *gap;
    if (disk->scenario == READ_CANCEL_AFTER_FIRST_GAP && gap->state == DS_RED)
        disk->cancel = true;
}

static void check_accounting(const TestDisk *disk, const DsBlockResult *result, const DsIoResult *seed)
{
    CHECK(result->read_bytes + result->unread_bytes + result->unchecked_bytes == disk->length);
    CHECK(result->attempts == disk->calls + (seed != NULL));
    CHECK(result->attempts == 0 ? result->retry_calls == 0 : result->retry_calls < result->attempts);
    CHECK(result->latency_us == disk->latency_us + (seed ? seed->latency_us : 0));
    uint32_t red_bytes = 0;
    uint32_t gray_bytes = 0;
    for (unsigned i = 0; i < disk->gap_count; i++) {
        const DsGap *const gap = &disk->gaps[i];
        CHECK(gap->state == DS_RED || gap->state == DS_GRAY);
        if (gap->state == DS_RED)
            red_bytes += gap->length;
        else
            gray_bytes += gap->length;
    }
    CHECK(red_bytes == result->unread_bytes);
    CHECK(gray_bytes == result->unchecked_bytes);
}

static DsBlockResult run(TestDisk *disk)
{
    const DsBlockResult result = ds_scan_block(test_base, disk->length, fake_read, fake_cancel, record_gap, disk);
    check_accounting(disk, &result, NULL);
    return result;
}

static DsBlockResult run_seeded(TestDisk *disk, const DsIoResult *seed)
{
    disk->seed_prefix = seed->bytes;
    const DsBlockResult result = ds_scan_block_seeded(test_base, disk->length, seed,
                                                      fake_read, fake_cancel, record_gap, disk);
    check_accounting(disk, &result, seed);
    return result;
}

static void test_success(void)
{
    TestDisk disk = {.scenario = READ_CLEAN, .length = DS_BLOCK_SIZE};
    const DsBlockResult result = run(&disk);
    CHECK(result.state == DS_GREEN && result.stop == DS_STOP_NONE);
    CHECK(result.attempts == 1 && result.retry_calls == 0 && !result.had_failure && disk.gap_count == 0);
}

static void test_short_read(void)
{
    TestDisk disk = {.scenario = READ_SHORT, .length = DS_BLOCK_SIZE};
    const DsBlockResult result = run(&disk);
    CHECK(result.state == DS_YELLOW && result.stop == DS_STOP_NONE);
    CHECK(result.read_bytes == DS_BLOCK_SIZE && result.attempts == 2 && result.retry_calls == 1 && result.had_failure);
    CHECK(result.first_failure_status == 0 && disk.gap_count == 0);
}

static void test_retry(void)
{
    TestDisk disk = {.scenario = READ_RETRY, .length = DS_BLOCK_SIZE};
    const DsBlockResult result = run(&disk);
    CHECK(result.state == DS_YELLOW && result.stop == DS_STOP_NONE);
    CHECK(result.attempts == 2 && result.retry_calls == 1 && disk.gap_count == 0);
    CHECK(result.had_failure && result.first_failure_status == bad_status && result.last_status == 0);
}

static void test_damaged_range(void)
{
    TestDisk disk = {.scenario = READ_DAMAGED, .length = DS_BLOCK_SIZE};
    const DsBlockResult result = run(&disk);
    CHECK(result.state == DS_RED && result.stop == DS_STOP_NONE);
    CHECK(result.read_bytes == DS_BLOCK_SIZE - DS_MIN_SIZE && result.unread_bytes == DS_MIN_SIZE);
    CHECK(result.attempts == 37 && result.retry_calls == 4 && disk.gap_count == 1);
    CHECK(disk.gaps[0].offset == test_base + 3 * DS_MIN_SIZE);
    CHECK(disk.gaps[0].length == DS_MIN_SIZE && disk.gaps[0].status == bad_status);
}

static void test_cancellation(void)
{
    TestDisk disk = {.scenario = READ_CANCEL_AFTER_PARTIAL, .length = DS_BLOCK_SIZE};
    const DsBlockResult partial = run(&disk);
    CHECK(partial.state == DS_GRAY && partial.stop == DS_STOP_CANCELLED);
    CHECK(partial.read_bytes == SHORT_PREFIX && partial.attempts == 1 && disk.gap_count == 1);
    CHECK(disk.gaps[0].offset == test_base + SHORT_PREFIX);

    disk = (TestDisk){.scenario = READ_CANCEL_AFTER_FULL, .length = DS_BLOCK_SIZE};
    const DsBlockResult completed = run(&disk);
    CHECK(completed.state == DS_GREEN && completed.stop == DS_STOP_CANCELLED);
    CHECK(completed.read_bytes == DS_BLOCK_SIZE && completed.attempts == 1 && disk.gap_count == 0);

    disk = (TestDisk){.scenario = READ_CLEAN, .length = DS_BLOCK_SIZE, .cancel = true};
    const DsBlockResult before_read = run(&disk);
    CHECK(before_read.state == DS_GRAY && before_read.stop == DS_STOP_CANCELLED);
    CHECK(before_read.attempts == 0 && disk.gap_count == 1 && disk.gaps[0].offset == test_base);

    disk = (TestDisk){.scenario = READ_CANCEL_AFTER_FIRST_GAP, .length = DS_BLOCK_SIZE};
    const DsBlockResult mixed = run(&disk);
    CHECK(mixed.state == DS_RED && mixed.stop == DS_STOP_CANCELLED && disk.gap_count == 2);
    CHECK(mixed.read_bytes == 3 * DS_MIN_SIZE && mixed.unread_bytes == DS_MIN_SIZE);
    CHECK(disk.gaps[0].state == DS_RED && disk.gaps[1].state == DS_GRAY);
    CHECK(disk.gaps[1].offset == test_base + 4 * DS_MIN_SIZE);
}

static void test_removal(void)
{
    TestDisk disk = {.scenario = READ_REMOVED, .length = DS_BLOCK_SIZE};
    const DsBlockResult result = run(&disk);
    CHECK(result.state == DS_GRAY && result.stop == DS_STOP_MEDIA_CHANGED);
    CHECK(result.read_bytes == SHORT_PREFIX && result.attempts == 2 && disk.gap_count == 1);
    CHECK(disk.gaps[0].offset == test_base + SHORT_PREFIX && disk.gaps[0].status == no_media_status);
}

static void test_zero_progress(void)
{
    TestDisk disk = {.scenario = READ_ZERO, .length = DS_MIN_SIZE - 1};
    const DsBlockResult result = run(&disk);
    CHECK(result.state == DS_RED && result.stop == DS_STOP_NONE);
    CHECK(result.attempts == 1 + DS_EXTRA_ATTEMPTS && disk.gap_count == 1);
    CHECK(disk.gaps[0].offset == test_base && disk.gaps[0].length == disk.length);
}

static void test_invalid_range(void)
{
    TestDisk disk = {.scenario = READ_CLEAN, .length = DS_BLOCK_SIZE};
    const DsBlockResult result = ds_scan_block(UINT64_MAX - 5, 6, fake_read, fake_cancel, record_gap, &disk);
    CHECK(result.state == DS_GRAY && result.stop == DS_STOP_INVALID_RANGE);
    CHECK(result.unchecked_bytes == 6 && disk.calls == 0 && disk.gap_count == 0);
}

static void test_seeded_cancellation(void)
{
    TestDisk disk = {.scenario = READ_CLEAN, .length = DS_BLOCK_SIZE, .cancel = true};
    DsIoResult seed = {.kind = DS_IO_OK, .bytes = DS_BLOCK_SIZE};
    const DsBlockResult full = run_seeded(&disk, &seed);
    CHECK(full.state == DS_GREEN && full.stop == DS_STOP_CANCELLED);
    CHECK(full.read_bytes == DS_BLOCK_SIZE && full.attempts == 1 && disk.calls == 0 && disk.gap_count == 0);

    seed.bytes = SHORT_PREFIX;
    const DsBlockResult partial = run_seeded(&disk, &seed);
    CHECK(partial.state == DS_GRAY && partial.stop == DS_STOP_CANCELLED);
    CHECK(partial.read_bytes == SHORT_PREFIX && partial.attempts == 1 && disk.calls == 0 && disk.gap_count == 1);
    CHECK(disk.gaps[0].offset == test_base + SHORT_PREFIX);
}

static void test_seeded_short(void)
{
    TestDisk disk = {.scenario = READ_CLEAN, .length = DS_BLOCK_SIZE};
    const DsIoResult seed = {.kind = DS_IO_OK, .bytes = SHORT_PREFIX, .latency_us = 73};
    const DsBlockResult result = run_seeded(&disk, &seed);
    CHECK(result.state == DS_YELLOW && result.stop == DS_STOP_NONE);
    CHECK(result.read_bytes == DS_BLOCK_SIZE && result.attempts == 2 && result.retry_calls == 1);
    CHECK(result.had_failure && result.first_failure_status == 0 && disk.gap_count == 0);
}

static void test_seeded_retry(void)
{
    TestDisk disk = {.scenario = READ_RETRY, .length = DS_BLOCK_SIZE};
    const uint32_t initial_status = UINT32_C(0xc000009c);
    const DsIoResult seed = {.kind = DS_IO_ERROR, .status = initial_status};
    const DsBlockResult result = run_seeded(&disk, &seed);
    CHECK(result.state == DS_YELLOW && result.stop == DS_STOP_NONE && disk.gap_count == 0);
    CHECK(result.attempts == 1 + DS_EXTRA_ATTEMPTS && result.retry_calls == DS_EXTRA_ATTEMPTS);
    CHECK(result.had_failure && result.first_failure_status == initial_status && result.last_status == 0);

    disk = (TestDisk){.scenario = READ_ZERO, .length = DS_MIN_SIZE};
    const DsBlockResult bad = run_seeded(&disk, &seed);
    CHECK(bad.state == DS_RED && bad.stop == DS_STOP_NONE && disk.gap_count == 1);
    CHECK(bad.attempts == 1 + DS_EXTRA_ATTEMPTS && disk.calls == DS_EXTRA_ATTEMPTS);
}

static void test_seeded_removal(void)
{
    TestDisk disk = {.scenario = READ_CLEAN, .length = DS_BLOCK_SIZE, .cancel = true};
    const DsIoResult seed = {.kind = DS_IO_MEDIA_CHANGED, .status = no_media_status};
    const DsBlockResult removed = run_seeded(&disk, &seed);
    CHECK(removed.state == DS_GRAY && removed.stop == DS_STOP_MEDIA_CHANGED);
    CHECK(removed.read_bytes == 0 && removed.attempts == 1 && disk.calls == 0 && disk.gap_count == 1);
    CHECK(removed.first_failure_status == no_media_status && disk.gaps[0].status == no_media_status);
}

static DsBlockResult replay_with_budget(TestDisk *disk, const ReplayRead *reads, size_t count)
{
    disk->replay = reads;
    disk->replay_count = count;
    const DsBlockResult result = ds_scan_block_with_budget(test_base, disk->length, RETRY_BUDGET_US,
                                                           fake_read, fake_cancel, record_gap, disk);
    check_accounting(disk, &result, NULL);
    CHECK(disk->calls == count);
    return result;
}

static void test_budget_preserves_slow_completed_read(void)
{
    const uint32_t device_error = UINT32_C(0xc0000185);
    const ReplayRead reads[] = {
        { .length = DS_BLOCK_SIZE, .result = { .kind = DS_IO_ERROR, .status = device_error,
                                              .latency_us = 2 * SECOND_US } },
        { .length = DS_BLOCK_SIZE, .result = { .kind = DS_IO_OK, .bytes = DS_BLOCK_SIZE,
                                              .latency_us = 31 * SECOND_US } },
    };
    TestDisk disk = {.length = DS_BLOCK_SIZE};
    const DsBlockResult first = replay_with_budget(&disk, reads + 1, 1);
    CHECK(first.state == DS_GREEN && first.stop == DS_STOP_NONE && first.read_bytes == DS_BLOCK_SIZE);
    CHECK(first.latency_us == 31 * SECOND_US && first.retry_calls == 0 && disk.gap_count == 0);

    disk = (TestDisk){.length = DS_BLOCK_SIZE};
    const DsBlockResult recovered = replay_with_budget(&disk, reads, 2);
    CHECK(recovered.state == DS_YELLOW && recovered.stop == DS_STOP_NONE && recovered.read_bytes == DS_BLOCK_SIZE);
    CHECK(recovered.first_failure_status == device_error && recovered.last_status == 0);
    CHECK(recovered.latency_us == 33 * SECOND_US && recovered.retry_calls == 1 && disk.gap_count == 0);
}

static void test_budget_preserves_short_prefix(void)
{
    const ReplayRead read = {
        .length = DS_BLOCK_SIZE,
        .result = {.kind = DS_IO_OK, .bytes = SHORT_PREFIX, .latency_us = 31 * SECOND_US},
    };
    TestDisk disk = {.length = DS_BLOCK_SIZE};
    const DsBlockResult result = replay_with_budget(&disk, &read, 1);
    CHECK(result.state == DS_GRAY && result.stop == DS_STOP_RETRY_BUDGET && result.read_bytes == SHORT_PREFIX);
    CHECK(result.unread_bytes == 0 && result.retry_calls == 0 && disk.gap_count == 1);
    CHECK(disk.gaps[0].offset == test_base + SHORT_PREFIX && disk.gaps[0].length == DS_BLOCK_SIZE - SHORT_PREFIX);
}

static void test_budget_stops_before_refinement(void)
{
    const uint32_t device_error = UINT32_C(0xc0000185), data_error = UINT32_C(0xc000009c);
    const ReplayRead reads[] = {
        { .length = DS_BLOCK_SIZE, .result = { .kind = DS_IO_ERROR, .status = device_error,
                                              .latency_us = 7 * SECOND_US } },
        { .length = DS_BLOCK_SIZE, .result = { .kind = DS_IO_ERROR, .status = device_error,
                                              .latency_us = 11 * SECOND_US } },
        { .length = DS_BLOCK_SIZE, .result = { .kind = DS_IO_ERROR, .status = data_error,
                                              .latency_us = 12 * SECOND_US } },
    };
    TestDisk disk = {.length = DS_BLOCK_SIZE};
    const DsBlockResult result = replay_with_budget(&disk, reads, 3);
    CHECK(result.state == DS_GRAY && result.stop == DS_STOP_RETRY_BUDGET);
    CHECK(result.read_bytes == 0 && result.unread_bytes == 0 && result.unchecked_bytes == DS_BLOCK_SIZE);
    CHECK(result.first_failure_status == device_error && result.last_status == data_error && result.retry_calls == 2);
    CHECK(disk.gap_count == 1 && disk.gaps[0].offset == test_base && disk.gaps[0].status == data_error);
}

static void test_budget_preserves_confirmed_terminal_gap(void)
{
    const uint32_t device_error = UINT32_C(0xc0000185), data_error = UINT32_C(0xc000009c);
    const DsIoResult failure = {.kind = DS_IO_ERROR, .status = device_error, .latency_us = SECOND_US};
    const DsIoResult expensive_failure = {.kind = DS_IO_ERROR, .status = data_error, .latency_us = 24 * SECOND_US};
    const ReplayRead reads[] = {
        { .length = DS_BLOCK_SIZE, .result = failure },
        { .length = DS_BLOCK_SIZE, .result = failure },
        { .length = DS_BLOCK_SIZE, .result = failure },
        { .length = DS_MIDDLE_SIZE, .result = failure },
        { .length = DS_MIDDLE_SIZE, .result = failure },
        { .length = DS_MIN_SIZE, .result = {.kind = DS_IO_OK, .bytes = DS_MIN_SIZE, .latency_us = SECOND_US} },
        { .offset = DS_MIN_SIZE, .length = DS_MIN_SIZE, .result = failure },
        { .offset = DS_MIN_SIZE, .length = DS_MIN_SIZE, .result = expensive_failure },
    };
    TestDisk disk = {.length = DS_BLOCK_SIZE};
    const DsBlockResult result = replay_with_budget(&disk, reads, 8);
    CHECK(result.state == DS_RED && result.stop == DS_STOP_RETRY_BUDGET && result.retry_calls == 4);
    CHECK(result.read_bytes == DS_MIN_SIZE && result.unread_bytes == DS_MIN_SIZE);
    CHECK(disk.gap_count == 2 && disk.gaps[0].state == DS_RED && disk.gaps[1].state == DS_GRAY);
    CHECK(disk.gaps[0].offset == test_base + DS_MIN_SIZE && disk.gaps[0].status == data_error);
    CHECK(disk.gaps[1].offset == test_base + 2 * DS_MIN_SIZE &&
          disk.gaps[1].length == DS_BLOCK_SIZE - 2 * DS_MIN_SIZE);

    const ReplayRead smallest[] = {
        { .length = DS_MIN_SIZE, .result = failure },
        { .length = DS_MIN_SIZE, .result = failure },
        { .length = DS_MIN_SIZE, .result = {.kind = DS_IO_ERROR, .status = data_error,
                                            .latency_us = RETRY_BUDGET_US} },
    };
    disk = (TestDisk){.length = DS_MIN_SIZE};
    const DsBlockResult terminal = replay_with_budget(&disk, smallest, 3);
    CHECK(terminal.state == DS_RED && terminal.stop == DS_STOP_NONE && terminal.unread_bytes == DS_MIN_SIZE);
    CHECK(terminal.unchecked_bytes == 0 && disk.gap_count == 1 && disk.gaps[0].status == data_error);
}

static void test_budget_cancel_and_removal_precedence(void)
{
    ReplayRead read = {
        .length = DS_BLOCK_SIZE, .cancel = true,
        .result = {.kind = DS_IO_ERROR, .status = bad_status, .latency_us = RETRY_BUDGET_US},
    };
    TestDisk disk = {.length = DS_BLOCK_SIZE};
    const DsBlockResult cancelled = replay_with_budget(&disk, &read, 1);
    CHECK(cancelled.state == DS_GRAY && cancelled.stop == DS_STOP_CANCELLED && cancelled.unread_bytes == 0);
    CHECK(disk.gap_count == 1 && disk.gaps[0].status == bad_status);

    disk = (TestDisk){.length = DS_BLOCK_SIZE};
    read.result.kind = DS_IO_MEDIA_CHANGED;
    read.result.status = no_media_status;
    const DsBlockResult removed = replay_with_budget(&disk, &read, 1);
    CHECK(removed.state == DS_GRAY && removed.stop == DS_STOP_MEDIA_CHANGED && removed.unread_bytes == 0);
    CHECK(disk.gap_count == 1 && disk.gaps[0].status == no_media_status);
}

static DsIoResult read_audio_fixture(void *context, uint64_t offset, uint32_t length)
{
    enum { SECTOR = 2352 };
    TestDisk *disk = context;
    CHECK(offset % SECTOR == 0 && length % SECTOR == 0);
    CHECK(offset < 3 * SECTOR && length <= 3 * SECTOR - offset);
    if (disk->calls++ == 0)
        return (DsIoResult){.kind = DS_IO_OK, .bytes = SECTOR + 1};
    if (offset == SECTOR)
        return (DsIoResult){.kind = DS_IO_ERROR, .status = bad_status};
    return (DsIoResult){.kind = DS_IO_OK, .bytes = length};
}

static void test_audio_sector_refinement(void)
{
    enum { SECTOR = 2352 };
    TestDisk disk = {0};
    const DsBlockResult result = ds_scan_sector_block_with_budget(0, 3 * SECTOR, SECTOR,
        RETRY_BUDGET_US, read_audio_fixture, fake_cancel, record_gap, &disk);
    CHECK(result.state == DS_RED && result.stop == DS_STOP_NONE);
    CHECK(result.read_bytes == 2 * SECTOR && result.unread_bytes == SECTOR && result.unchecked_bytes == 0);
    CHECK(disk.gap_count == 1 && disk.gaps[0].offset == SECTOR && disk.gaps[0].length == SECTOR);
    CHECK(result.attempts == 6);
    const DsBlockResult invalid = ds_scan_sector_block_with_budget(1, SECTOR, SECTOR,
        RETRY_BUDGET_US, read_audio_fixture, fake_cancel, record_gap, &disk);
    CHECK(invalid.stop == DS_STOP_INVALID_RANGE && invalid.unchecked_bytes == SECTOR);
    CHECK(disk.calls == 6);
}

int main(void)
{
    test_success();
    test_short_read();
    test_retry();
    test_damaged_range();
    test_cancellation();
    test_removal();
    test_zero_progress();
    test_invalid_range();
    test_seeded_cancellation();
    test_seeded_short();
    test_seeded_retry();
    test_seeded_removal();
    test_budget_preserves_slow_completed_read();
    test_budget_preserves_short_prefix();
    test_budget_stops_before_refinement();
    test_budget_preserves_confirmed_terminal_gap();
    test_budget_cancel_and_removal_precedence();
    test_audio_sector_refinement();
    puts("DiscScan core cases passed (including offsets above 4 GiB).");
    return EXIT_SUCCESS;
}
