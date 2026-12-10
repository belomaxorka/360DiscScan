#include "open_policy.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

enum { SECOND_US = 1000000, OPEN_BUDGET_US = 30 * SECOND_US };

typedef struct {
    DsOpenAttempt io;
    bool cancel_after;
} OpenStep;

typedef struct {
    const OpenStep *steps;
    size_t count;
    uint32_t calls;
    bool cancel;
} OpenScript;

static const uint32_t device_error = UINT32_C(0xc0000185);
static const uint32_t data_error = UINT32_C(0xc000009c);
static const uint32_t no_media = UINT32_C(0xc0000013);

static DsOpenAttempt scripted_open(void *context, uint32_t attempt)
{
    OpenScript *const script = context;
    CHECK(attempt == script->calls + 1);
    CHECK(script->calls < script->count);
    const OpenStep *const step = &script->steps[script->calls++];
    script->cancel = step->cancel_after;
    return step->io;
}

static bool scripted_cancel(void *context)
{
    return ((OpenScript *)context)->cancel;
}

static DsOpenResult run(OpenScript *script, uint64_t budget_us)
{
    const DsOpenResult result = ds_open_with_budget(budget_us, scripted_open, scripted_cancel, script);
    CHECK(result.attempts == script->calls);
    return result;
}

static void expect(DsOpenResult result, DsOpenKind kind, uint32_t calls, uint32_t status, uint64_t latency_us)
{
    CHECK(result.kind == kind && result.attempts == calls);
    CHECK(result.last_status == status && result.latency_us == latency_us);
}

static void test_slow_success(void)
{
    const OpenStep slow = {.io = {.kind = DS_IO_OK, .latency_us = 36 * SECOND_US}};
    OpenScript script = {.steps = &slow, .count = 1};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_OK, 1, 0, 36 * SECOND_US);

    const OpenStep retry[] = {
        {.io = {.kind = DS_IO_ERROR, .status = device_error, .latency_us = SECOND_US}},
        slow,
    };
    script = (OpenScript){.steps = retry, .count = 2};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_OK, 2, 0, 37 * SECOND_US);
}

static void test_budget_only_blocks_pending_retry(void)
{
    const OpenStep first = {
        .io = {.kind = DS_IO_ERROR, .status = device_error, .latency_us = 35 * SECOND_US},
    };
    OpenScript script = {.steps = &first, .count = 1};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_BUDGET, 1, device_error, 35 * SECOND_US);

    const OpenStep exact[] = {
        {.io = {.kind = DS_IO_ERROR, .status = device_error, .latency_us = 13 * SECOND_US}},
        {.io = {.kind = DS_IO_ERROR, .status = data_error, .latency_us = 17 * SECOND_US}},
    };
    script = (OpenScript){.steps = exact, .count = 2};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_BUDGET, 2, data_error, OPEN_BUDGET_US);

    const OpenStep final[] = {
        {.io = {.kind = DS_IO_ERROR, .status = device_error, .latency_us = 13 * SECOND_US}},
        {.io = {.kind = DS_IO_ERROR, .status = device_error, .latency_us = 13 * SECOND_US}},
        {.io = {.kind = DS_IO_ERROR, .status = data_error, .latency_us = 12 * SECOND_US}},
    };
    script = (OpenScript){.steps = final, .count = 3};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_FAILED, 3, data_error, 38 * SECOND_US);
}

static void test_unlimited_budget(void)
{
    const OpenStep attempt = {
        .io = {.kind = DS_IO_ERROR, .status = device_error, .latency_us = 35 * SECOND_US},
    };
    const OpenStep attempts[] = {attempt, attempt, attempt};
    OpenScript script = {.steps = attempts, .count = 3};
    expect(run(&script, 0), DS_OPEN_FAILED, 3, device_error, 105 * SECOND_US);
}

static void test_latency_does_not_wrap_before_budget_check(void)
{
    const OpenStep steps[] = {
        {.io = {.kind = DS_IO_ERROR, .status = device_error, .latency_us = UINT64_MAX - 8}},
        {.io = {.kind = DS_IO_ERROR, .status = data_error, .latency_us = 16}},
    };
    OpenScript script = {.steps = steps, .count = 2};
    expect(run(&script, UINT64_MAX), DS_OPEN_BUDGET, 2, data_error, UINT64_MAX);
}

static void test_cancel_and_removal(void)
{
    OpenScript script = {.cancel = true};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_CANCELLED, 0, 0, 0);

    OpenStep step = {
        .io = {.kind = DS_IO_ERROR, .status = device_error, .latency_us = OPEN_BUDGET_US},
        .cancel_after = true,
    };
    script = (OpenScript){.steps = &step, .count = 1};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_CANCELLED, 1, device_error, OPEN_BUDGET_US);

    const OpenStep small_failure = {
        .io = {.kind = DS_IO_ERROR, .status = data_error, .latency_us = SECOND_US},
    };
    const OpenStep final[] = {small_failure, small_failure, step};
    script = (OpenScript){.steps = final, .count = 3};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_CANCELLED, 3, device_error, 32 * SECOND_US);

    step.io.kind = DS_IO_MEDIA_CHANGED;
    step.io.status = no_media;
    script = (OpenScript){.steps = &step, .count = 1};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_MEDIA_CHANGED, 1, no_media, OPEN_BUDGET_US);

    step.io.kind = DS_IO_OK;
    step.io.status = 0;
    script = (OpenScript){.steps = &step, .count = 1};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_OK, 1, 0, OPEN_BUDGET_US);
    CHECK(script.cancel);
}

static void test_next_file_gets_new_budget(void)
{
    const OpenStep expensive = {
        .io = {.kind = DS_IO_ERROR, .status = device_error, .latency_us = OPEN_BUDGET_US},
    };
    const OpenStep next[] = {
        {.io = {.kind = DS_IO_ERROR, .status = device_error, .latency_us = SECOND_US}},
        {.io = {.kind = DS_IO_OK, .latency_us = SECOND_US}},
    };
    OpenScript script = {.steps = &expensive, .count = 1};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_BUDGET, 1, device_error, OPEN_BUDGET_US);

    script = (OpenScript){.steps = next, .count = 2};
    expect(run(&script, OPEN_BUDGET_US), DS_OPEN_OK, 2, 0, 2 * SECOND_US);
}

int main(void)
{
    expect(ds_open_with_budget(OPEN_BUDGET_US, NULL, NULL, NULL), DS_OPEN_FAILED, 0, 0, 0);
    test_slow_success();
    test_budget_only_blocks_pending_retry();
    test_unlimited_budget();
    test_latency_does_not_wrap_before_budget_check();
    test_cancel_and_removal();
    test_next_file_gets_new_budget();
    puts("DiscScan file open policy cases passed.");
    return EXIT_SUCCESS;
}
