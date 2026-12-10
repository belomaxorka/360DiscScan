#include "xex_id.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

enum {
    TABLE_OFFSET = 0x18,
    ENTRY_BYTES = 8,
    EXECUTION_ID = 0x00040006,
    PAYLOAD_OFFSET = 0x160,
    PAYLOAD_BYTES = 24,
    HEADER_BYTES = PAYLOAD_OFFSET + PAYLOAD_BYTES,
};

typedef struct {
    uint8_t bytes[HEADER_BYTES];
    uint32_t available;
    uint32_t calls;
} Fixture;

static void put_be32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)(value >> 24);
    bytes[1] = (uint8_t)(value >> 16);
    bytes[2] = (uint8_t)(value >> 8);
    bytes[3] = (uint8_t)value;
}

static void put_entry(Fixture *fixture, uint32_t index, uint32_t key, uint32_t value)
{
    uint8_t *entry = fixture->bytes + TABLE_OFFSET + ENTRY_BYTES * index;
    put_be32(entry, key);
    put_be32(entry + 4, value);
}

static Fixture good_header(uint32_t count)
{
    Fixture fixture = {.available = HEADER_BYTES};
    memcpy(fixture.bytes, "XEX2", 4);
    put_be32(fixture.bytes + 0x08, HEADER_BYTES);
    put_be32(fixture.bytes + 0x14, count);
    for (uint32_t i = 0; i < count; ++i)
        put_entry(&fixture, i, 0x10000 + (i << 8), 0);
    uint8_t *payload = fixture.bytes + PAYLOAD_OFFSET;
    put_be32(payload, 0x13579BDF);
    put_be32(payload + 0x0C, 0x545408A7);
    payload[0x12] = 1;
    payload[0x13] = 2;
    return fixture;
}

static bool read_fixture(void *context, uint64_t offset, void *buffer, uint32_t length)
{
    Fixture *fixture = context;
    ++fixture->calls;
    if (offset > fixture->available || length > fixture->available - offset)
        return false;
    memcpy(buffer, fixture->bytes + (size_t)offset, length);
    return true;
}

static void parses_big_endian_fields(void)
{
    Fixture fixture = good_header(33);
    put_entry(&fixture, 32, EXECUTION_ID, PAYLOAD_OFFSET);
    XexExecutionId id;
    CHECK(xex_id_read(read_fixture, &fixture, sizeof(fixture.bytes), &id) == XEX_ID_FOUND);
    CHECK(id.media_id == 0x13579BDF);
    CHECK(id.title_id == 0x545408A7);
    CHECK(id.disc_number == 1);
    CHECK(id.disc_count == 2);
}

static void rejects_missing_wrong_and_unreadable_headers(void)
{
    Fixture fixture = good_header(0);
    XexExecutionId id = {.media_id = 1, .title_id = 2, .disc_number = 3, .disc_count = 4};
    CHECK(xex_id_read(read_fixture, &fixture, sizeof(fixture.bytes), &id) == XEX_ID_ABSENT);
    CHECK(id.media_id == 0 && id.title_id == 0 && id.disc_number == 0 && id.disc_count == 0);

    fixture.bytes[3] = '1';
    CHECK(xex_id_read(read_fixture, &fixture, sizeof(fixture.bytes), &id) == XEX_ID_NOT_XEX2);
    CHECK(xex_id_read(read_fixture, &fixture, TABLE_OFFSET - 1, &id) == XEX_ID_INVALID);

    fixture = good_header(1);
    put_entry(&fixture, 0, EXECUTION_ID, PAYLOAD_OFFSET);
    fixture.available = TABLE_OFFSET + ENTRY_BYTES - 1;
    CHECK(xex_id_read(read_fixture, &fixture, sizeof(fixture.bytes), &id) == XEX_ID_READ_ERROR);
    fixture.available = HEADER_BYTES - 1;
    CHECK(xex_id_read(read_fixture, &fixture, sizeof(fixture.bytes), &id) == XEX_ID_READ_ERROR);
}

static void rejects_malformed_tables(void)
{
    Fixture fixture = good_header(1);
    XexExecutionId id;
    put_be32(fixture.bytes + 0x14, UINT32_MAX);
    CHECK(xex_id_read(read_fixture, &fixture, sizeof(fixture.bytes), &id) == XEX_ID_INVALID);
    CHECK(fixture.calls == 1);

    fixture = good_header(2);
    put_entry(&fixture, 0, EXECUTION_ID, PAYLOAD_OFFSET);
    put_entry(&fixture, 1, EXECUTION_ID, PAYLOAD_OFFSET);
    CHECK(xex_id_read(read_fixture, &fixture, sizeof(fixture.bytes), &id) == XEX_ID_INVALID);

    fixture = good_header(1);
    put_entry(&fixture, 0, EXECUTION_ID, TABLE_OFFSET + 4);
    CHECK(xex_id_read(read_fixture, &fixture, sizeof(fixture.bytes), &id) == XEX_ID_INVALID);
    put_entry(&fixture, 0, EXECUTION_ID, PAYLOAD_OFFSET + 1);
    CHECK(xex_id_read(read_fixture, &fixture, sizeof(fixture.bytes), &id) == XEX_ID_INVALID);
    put_entry(&fixture, 0, EXECUTION_ID, UINT32_MAX);
    CHECK(xex_id_read(read_fixture, &fixture, sizeof(fixture.bytes), &id) == XEX_ID_INVALID);
    CHECK(xex_id_read(read_fixture, &fixture, sizeof(fixture.bytes) - 1, &id) == XEX_ID_INVALID);
}

int main(void)
{
    parses_big_endian_fields();
    rejects_missing_wrong_and_unreadable_headers();
    rejects_malformed_tables();
    puts("XEX2 Execution ID tests passed");
    return EXIT_SUCCESS;
}
