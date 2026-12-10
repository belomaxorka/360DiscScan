#include "report.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

const char *ds_spindle_profile_name(DsSpindleProfile profile)
{
    CHECK(profile == DS_SPINDLE_AUTO);
    return "Auto";
}

const char *ds_outcome_name(DsOutcome outcome)
{
    CHECK(outcome == DS_PARTIAL_RETRY_BUDGET);
    return "retry_budget_exhausted";
}

const char *disc_drive_state_name(DiscDriveState state)
{
    CHECK(state == DISC_DRIVE_NOT_REQUESTED);
    return "not_requested";
}

static void check_csv_line(FILE *file, const char *expected)
{
    char row[512];
    CHECK(fgets(row, sizeof row, file));
    CHECK(strcmp(row, expected) == 0);
    /* None of the fixture's quoted paths contains a field separator. */
    unsigned columns = 1;
    for (const char *p = row; *p; ++p)
        columns += *p == ',';
    CHECK(columns == 17);
}

static void write_fixture(DsReport *report)
{
    char disc_path[] = "Dvd:\\data\\fixture.sds";
    OpticalFile entry = {.path = disc_path, .size = 2 * DS_BLOCK_SIZE};
    const OpticalInventory inventory = {
        .files = &entry, .count = 1, .total_bytes = entry.size, .complete = true,
    };
    const uint32_t data_error = UINT32_C(0xc000009c), device_error = UINT32_C(0xc0000185);
    const DsTile limited = {
        .offset = 0, .length = DS_BLOCK_SIZE,
        .result = {
            .state = DS_RED, .stop = DS_STOP_RETRY_BUDGET, .read_bytes = DS_MIN_SIZE,
            .unread_bytes = DS_MIN_SIZE, .unchecked_bytes = DS_BLOCK_SIZE - 2 * DS_MIN_SIZE,
            .attempts = 8, .retry_calls = 4, .last_status = data_error,
            .first_failure_status = device_error, .latency_us = 31000000, .had_failure = true,
        },
    };
    const DsTile slow = {
        .offset = DS_BLOCK_SIZE, .length = DS_BLOCK_SIZE,
        .result = {.state = DS_GREEN, .read_bytes = DS_BLOCK_SIZE, .attempts = 1, .latency_us = 31107000},
    };
    const DsSummary summary = {
        .mode = DS_FULL, .outcome = DS_PARTIAL_RETRY_BUDGET, .inventory = &inventory,
        .planned_bytes = entry.size, .read_bytes = limited.result.read_bytes + slow.result.read_bytes,
        .unread_bytes = limited.result.unread_bytes, .attempts = limited.result.attempts + slow.result.attempts,
        .retries = limited.result.retry_calls, .io_us = limited.result.latency_us + slow.result.latency_us,
        .elapsed_us = 62500000, .limited_bytes = limited.result.unchecked_bytes, .limited_blocks = 1,
        .slow_read_blocks = 1, .green = 1, .red = 1, .total_cells = 2, .max_request_bytes = DS_BLOCK_SIZE,
    };

    ds_report_file(report, &entry);
    ds_report_gap(report, disc_path, DS_MIN_SIZE, DS_MIN_SIZE, DS_RED, &data_error);
    ds_report_gap(report, disc_path, 2 * DS_MIN_SIZE, limited.result.unchecked_bytes, DS_GRAY, NULL);
    ds_report_tile(report, disc_path, &limited, NULL);
    ds_report_tile(report, disc_path, &slow, NULL);
    CHECK(ds_report_checkpoint(report, &summary));
    CHECK(report->rows == 5 && ds_report_close(report));
}

static void check_csv(const char *path)
{
    FILE *const csv = fopen(path, "rb");
    CHECK(csv);
    check_csv_line(csv, "kind,path,offset,length,state,bytes_read,unread_bytes,unchecked_bytes,attempts,retries,"
                        "latency_us,ntstatus,first_failure_ntstatus,open_ntstatus,crc32,spindle_profile,stop_reason\r\n");
    check_csv_line(csv, "file,\"Dvd:\\data\\fixture.sds\",,2097152,,,,,,,,,,,,,\r\n");
    check_csv_line(csv, "gap,\"Dvd:\\data\\fixture.sds\",4096,4096,red,0,4096,0,,,,0xC000009C,,,,,\r\n");
    check_csv_line(csv, "gap,\"Dvd:\\data\\fixture.sds\",8192,1040384,gray,0,0,1040384,,,,,,,,,\r\n");
    check_csv_line(csv, "block,\"Dvd:\\data\\fixture.sds\",0,1048576,red,4096,4096,1040384,8,4,31000000,"
                        "0xC000009C,0xC0000185,,,Auto,retry_budget\r\n");
    check_csv_line(csv, "block,\"Dvd:\\data\\fixture.sds\",1048576,1048576,green,1048576,0,0,1,0,31107000,"
                        "0x00000000,,,,Auto,\r\n");
    CHECK(fgetc(csv) == EOF && !ferror(csv));
    CHECK(fclose(csv) == 0);
}

static void check_summary(const char *path)
{
    FILE *const file = fopen(path, "rb");
    CHECK(file);
    char json[8192];
    const size_t bytes = fread(json, 1, sizeof json - 1, file);
    CHECK(feof(file) && !ferror(file));
    json[bytes] = 0;
    CHECK(fclose(file) == 0);
    CHECK(strstr(json, "\"status\": \"retry_budget_exhausted\""));
    CHECK(strstr(json, "\"coverage\": {\"planned_bytes\":2097152,\"read_bytes\":1052672,"
                       "\"unread_bytes\":4096,\"unchecked_bytes\":1040384}"));
    CHECK(strstr(json, "\"blocks\": {\"green\":1,\"yellow\":0,\"red\":1,\"gray\":0}"));
    CHECK(strstr(json, "\"reads\": {\"requests\":9,\"application_retries\":4,\"total_latency_us\":62107000}"));
    char budget[256];
    CHECK(snprintf(budget, sizeof budget, "\"retry_budget\": {\"limit_us\":%u,\"limited_blocks\":1,"
                   "\"unchecked_bytes\":1040384,\"slow_completed_blocks\":1}", (unsigned)DS_RETRY_BUDGET_US) > 0);
    CHECK(strstr(json, budget));
    CHECK(strstr(json, "\"file_open\": {\"unavailable_blocks\":0,\"unchecked_bytes\":0}"));
    CHECK(strstr(json, "\"blocks_csv_rows\": 5"));
}

int main(void)
{
    /* Keep the Xbox-style relative path private to this host test. */
    char scratch[] = "discscan-report-XXXXXX";
    CHECK(mkdtemp(scratch));
    CHECK(chdir(scratch) == 0);
    CHECK(mkdir("game:", 0700) == 0);

    DsReport report = {0};
    CHECK(ds_report_begin(&report));
    write_fixture(&report);
    char csv_path[DS_REPORT_PATH + 16], summary_path[DS_REPORT_PATH + 16];
    CHECK(snprintf(csv_path, sizeof csv_path, "%s/blocks.csv", report.directory) > 0);
    CHECK(snprintf(summary_path, sizeof summary_path, "%s/summary.json", report.directory) > 0);
    check_csv(csv_path);
    check_summary(summary_path);
    CHECK(unlink(csv_path) == 0 && unlink(summary_path) == 0);
    CHECK(rmdir(report.directory) == 0 && rmdir("game:/Reports") == 0 && rmdir("game:") == 0);
    CHECK(chdir("..") == 0 && rmdir(scratch) == 0);
    puts("DiscScan report cases passed (retry budget, red/gray coverage, slow green).");
    return EXIT_SUCCESS;
}
