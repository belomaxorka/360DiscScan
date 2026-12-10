#include "open_policy.h"

DsOpenResult ds_open_with_budget(uint64_t budget_us, DsOpenFn open, DsCancelFn cancelled, void *context)
{
    DsOpenResult result = {.kind = DS_OPEN_FAILED};
    if (!open)
        return result;

    for (uint32_t attempt = 1; attempt <= 1 + DS_EXTRA_ATTEMPTS; ++attempt) {
        if (cancelled && cancelled(context)) {
            result.kind = DS_OPEN_CANCELLED;
            return result;
        }
        if (budget_us && result.latency_us >= budget_us) {
            result.kind = DS_OPEN_BUDGET;
            return result;
        }

        const DsOpenAttempt io = open(context, attempt);
        result.attempts++;
        result.last_status = io.status;
        result.latency_us = io.latency_us > UINT64_MAX - result.latency_us
            ? UINT64_MAX : result.latency_us + io.latency_us;
        if (io.kind == DS_IO_OK) {
            result.kind = DS_OPEN_OK;
            return result;
        }
        if (io.kind == DS_IO_MEDIA_CHANGED) {
            result.kind = DS_OPEN_MEDIA_CHANGED;
            return result;
        }
    }

    if (cancelled && cancelled(context))
        result.kind = DS_OPEN_CANCELLED;
    return result;
}
