#include "xex_id.h"

#include <string.h>

enum {
    FIXED_HEADER_BYTES = 0x18,
    HEADER_SIZE_OFFSET = 0x08,
    OPTIONAL_COUNT_OFFSET = 0x14,
    OPTIONAL_ENTRY_BYTES = 8,
    EXECUTION_ID_KEY = 0x00040006,
    EXECUTION_ID_BYTES = 24,
    MEDIA_ID_OFFSET = 0x00,
    TITLE_ID_OFFSET = 0x0C,
    DISC_NUMBER_OFFSET = 0x12,
    DISC_COUNT_OFFSET = 0x13,
    OPTIONAL_MAX_ENTRIES = 4096,
    OPTIONAL_READ_ENTRIES = 32,
};

static uint32_t read_be32(const uint8_t bytes[4])
{
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
}

XexIdStatus xex_id_read(XexIdRead read_exact, void *context, uint64_t file_size, XexExecutionId *id)
{
    *id = (XexExecutionId){0};
    uint8_t header[FIXED_HEADER_BYTES];
    if (file_size < sizeof(header))
        return XEX_ID_INVALID;
    if (!read_exact(context, 0, header, sizeof(header)))
        return XEX_ID_READ_ERROR;
    if (memcmp(header, "XEX2", 4) != 0)
        return XEX_ID_NOT_XEX2;

    const uint32_t header_bytes = read_be32(header + HEADER_SIZE_OFFSET);
    const uint32_t optional_count = read_be32(header + OPTIONAL_COUNT_OFFSET);
    const uint64_t table_end = sizeof(header) + (uint64_t)optional_count * OPTIONAL_ENTRY_BYTES;
    if (header_bytes > file_size || table_end > header_bytes || optional_count > OPTIONAL_MAX_ENTRIES)
        return XEX_ID_INVALID;

    uint32_t execution_offset = 0;
    bool found = false;
    uint8_t table[OPTIONAL_READ_ENTRIES * OPTIONAL_ENTRY_BYTES];
    for (uint32_t first = 0; first < optional_count;) {
        uint32_t count = optional_count - first;
        if (count > OPTIONAL_READ_ENTRIES)
            count = OPTIONAL_READ_ENTRIES;
        const uint64_t offset = sizeof(header) + (uint64_t)first * OPTIONAL_ENTRY_BYTES;
        if (!read_exact(context, offset, table, count * OPTIONAL_ENTRY_BYTES))
            return XEX_ID_READ_ERROR;

        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t *entry = table + i * OPTIONAL_ENTRY_BYTES;
            if (read_be32(entry) != EXECUTION_ID_KEY)
                continue;
            if (found)
                return XEX_ID_INVALID;
            execution_offset = read_be32(entry + 4);
            found = true;
        }
        first += count;
    }

    if (!found)
        return XEX_ID_ABSENT;
    if (execution_offset < table_end || (uint64_t)execution_offset + EXECUTION_ID_BYTES > header_bytes)
        return XEX_ID_INVALID;

    uint8_t execution[EXECUTION_ID_BYTES];
    if (!read_exact(context, execution_offset, execution, sizeof(execution)))
        return XEX_ID_READ_ERROR;
    id->media_id = read_be32(execution + MEDIA_ID_OFFSET);
    id->title_id = read_be32(execution + TITLE_ID_OFFSET);
    id->disc_number = execution[DISC_NUMBER_OFFSET];
    id->disc_count = execution[DISC_COUNT_OFFSET];
    return XEX_ID_FOUND;
}

const char *xex_id_status_name(XexIdStatus status)
{
    switch (status) {
    case XEX_ID_FOUND: return "found";
    case XEX_ID_ABSENT: return "absent";
    case XEX_ID_NOT_XEX2: return "not_xex2";
    case XEX_ID_INVALID: return "invalid";
    case XEX_ID_READ_ERROR: return "read_error";
    case XEX_ID_CANCELLED: return "cancelled";
    }
    return "unknown";
}
