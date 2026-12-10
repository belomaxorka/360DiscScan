#ifndef DISCSCAN_OPEN_POLICY_H
#define DISCSCAN_OPEN_POLICY_H

#include "scan.h"

typedef struct {
    uint32_t status;
    uint64_t latency_us;
    DsIoKind kind;
} DsOpenAttempt;

typedef enum {
    DS_OPEN_OK,
    DS_OPEN_FAILED,
    DS_OPEN_BUDGET,
    DS_OPEN_CANCELLED,
    DS_OPEN_MEDIA_CHANGED,
} DsOpenKind;

typedef struct {
    DsOpenKind kind;
    uint32_t last_status;
    uint32_t attempts;
    uint64_t latency_us;
} DsOpenResult;

/* Attempt number starts at one. A successful call can own a handle even if
 * cancellation arrived during the call, so the caller still closes it. */
typedef DsOpenAttempt (*DsOpenFn)(void *context, uint32_t attempt);

/* Per-file budget on completed open I/O, with zero disabling the time limit.
 * The limit can suppress a retry, but it does not interrupt an in-flight call. */
DsOpenResult ds_open_with_budget(uint64_t budget_us, DsOpenFn open, DsCancelFn cancelled, void *context);

#endif
