#ifndef DISCSCAN_XEX_ID_H
#define DISCSCAN_XEX_ID_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t media_id;
    uint32_t title_id;
    uint8_t disc_number;
    uint8_t disc_count;
} XexExecutionId;

typedef enum {
    XEX_ID_FOUND,
    XEX_ID_ABSENT,
    XEX_ID_NOT_XEX2,
    XEX_ID_INVALID,
    XEX_ID_READ_ERROR,
    XEX_ID_CANCELLED,
} XexIdStatus;

// Reads exactly length bytes at offset, returning false if the data is incomplete or unavailable.
typedef bool (*XexIdRead)(void *context, uint64_t offset, void *buffer, uint32_t length);

XexIdStatus xex_id_read(XexIdRead read_exact, void *context, uint64_t file_size, XexExecutionId *id);
const char *xex_id_status_name(XexIdStatus status);

#endif
