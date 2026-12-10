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
    if (profile == DS_SPINDLE_CD_PROFILE_2)
        return "CD Profile 2";
    CHECK(profile == DS_SPINDLE_AUTO);
    return "Auto";
}

const char *ds_outcome_name(DsOutcome outcome)
{
    if (outcome == DS_COMPLETE)
        return "complete";
    if (outcome == DS_SPINDLE_ERROR)
        return "spindle_error";
    CHECK(outcome == DS_PARTIAL_RETRY_BUDGET);
    return "retry_budget_exhausted";
}

const char *disc_drive_state_name(DiscDriveState state)
{
    CHECK(state == DISC_DRIVE_NOT_REQUESTED);
    return "not_requested";
}

static void check_csv_line(FILE *file, const char *expected, unsigned expected_columns)
{
    char row[512];
    CHECK(fgets(row, sizeof row, file));
    CHECK(strcmp(row, expected) == 0);
    /* None of the fixture's quoted paths contains a field separator. */
    unsigned columns = 1;
    for (const char *p = row; *p; ++p)
        columns += *p == ',';
    CHECK(columns == expected_columns);
}

static void write_fixture(DsReport *report)
{
    char disc_path[] = "Dvd:\\data\\fixture.sds";
    char budget_path[] = "Dvd:\\data\\budget.sds";
    char unavailable_path[] = "Dvd:\\data\\unavailable.sds";
    OpticalFile entries[] = {
        {.path = disc_path, .size = 2 * DS_BLOCK_SIZE},
        {.path = budget_path, .size = 2 * DS_BLOCK_SIZE},
        {.path = unavailable_path, .size = DS_MIN_SIZE},
    };
    const OpticalInventory inventory = {
        .files = entries, .count = 3, .total_bytes = 4 * DS_BLOCK_SIZE + DS_MIN_SIZE, .complete = true,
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
    DsTile open_limited = {
        .length = DS_BLOCK_SIZE, .result = {.state = DS_GRAY, .unchecked_bytes = DS_BLOCK_SIZE},
        .open_failed = true, .open_limited = true, .open_status = device_error,
    };
    const DsTile open_failed = {
        .length = DS_MIN_SIZE, .result = {.state = DS_GRAY, .unchecked_bytes = DS_MIN_SIZE},
        .open_failed = true, .open_status = data_error,
    };
    const DsSummary summary = {
        .mode = DS_FULL, .outcome = DS_PARTIAL_RETRY_BUDGET, .inventory = &inventory,
        .planned_bytes = inventory.total_bytes, .read_bytes = limited.result.read_bytes + slow.result.read_bytes,
        .unread_bytes = limited.result.unread_bytes, .attempts = limited.result.attempts + slow.result.attempts,
        .retries = limited.result.retry_calls, .io_us = limited.result.latency_us + slow.result.latency_us,
        .elapsed_us = 92500000, .limited_bytes = limited.result.unchecked_bytes, .limited_blocks = 1,
        .slow_read_blocks = 1, .green = 1, .red = 1, .gray = 3, .total_cells = 5, .max_request_bytes = DS_BLOCK_SIZE,
        .open_failed_bytes = entries[1].size + entries[2].size, .open_failed_blocks = 3,
        .open_attempts = 5, .open_latency_us = 30053500,
        .open_failed_files = 2, .open_limited_files = 1, .open_longest_failure_streak = 2,
    };

    for (size_t i = 0; i < inventory.count; ++i)
        ds_report_file(report, &entries[i]);
    ds_report_open_attempt(report, disc_path, 1, 400, device_error);
    ds_report_open_attempt(report, disc_path, 2, 100, 0);
    ds_report_gap(report, disc_path, DS_MIN_SIZE, DS_MIN_SIZE, DS_RED, &data_error);
    ds_report_gap(report, disc_path, 2 * DS_MIN_SIZE, limited.result.unchecked_bytes, DS_GRAY, NULL);
    ds_report_tile(report, disc_path, &limited, NULL);
    ds_report_tile(report, disc_path, &slow, NULL);
    ds_report_open_attempt(report, budget_path, 1, 30050000, device_error);
    ds_report_tile(report, budget_path, &open_limited, NULL);
    open_limited.offset = DS_BLOCK_SIZE;
    ds_report_tile(report, budget_path, &open_limited, NULL);
    ds_report_open_attempt(report, unavailable_path, 1, 1000, data_error);
    ds_report_open_attempt(report, unavailable_path, 2, 2000, data_error);
    ds_report_tile(report, unavailable_path, &open_failed, NULL);
    CHECK(ds_report_checkpoint(report, &summary));
}

static void check_csv(const char *path)
{
    FILE *const csv = fopen(path, "rb");
    CHECK(csv);
    check_csv_line(csv, "kind,path,offset,length,state,bytes_read,unread_bytes,unchecked_bytes,attempts,retries,"
                        "latency_us,ntstatus,first_failure_ntstatus,open_ntstatus,crc32,spindle_profile,stop_reason\r\n", 17);
    check_csv_line(csv, "file,\"Dvd:\\data\\fixture.sds\",,2097152,,,,,,,,,,,,,\r\n", 17);
    check_csv_line(csv, "file,\"Dvd:\\data\\budget.sds\",,2097152,,,,,,,,,,,,,\r\n", 17);
    check_csv_line(csv, "file,\"Dvd:\\data\\unavailable.sds\",,4096,,,,,,,,,,,,,\r\n", 17);
    check_csv_line(csv, "gap,\"Dvd:\\data\\fixture.sds\",4096,4096,red,0,4096,0,,,,0xC000009C,,,,,\r\n", 17);
    check_csv_line(csv, "gap,\"Dvd:\\data\\fixture.sds\",8192,1040384,gray,0,0,1040384,,,,,,,,,\r\n", 17);
    check_csv_line(csv, "block,\"Dvd:\\data\\fixture.sds\",0,1048576,red,4096,4096,1040384,8,4,31000000,"
                        "0xC000009C,0xC0000185,,,Auto,retry_budget\r\n", 17);
    check_csv_line(csv, "block,\"Dvd:\\data\\fixture.sds\",1048576,1048576,green,1048576,0,0,1,0,31107000,"
                        "0x00000000,,,,Auto,\r\n", 17);
    check_csv_line(csv, "block,\"Dvd:\\data\\budget.sds\",0,1048576,gray,0,0,1048576,0,0,0,,,"
                        "0xC0000185,,Auto,open_budget\r\n", 17);
    check_csv_line(csv, "block,\"Dvd:\\data\\budget.sds\",1048576,1048576,gray,0,0,1048576,0,0,0,,,"
                        "0xC0000185,,Auto,open_budget\r\n", 17);
    check_csv_line(csv, "block,\"Dvd:\\data\\unavailable.sds\",0,4096,gray,0,0,4096,0,0,0,,,"
                        "0xC000009C,,Auto,open_failed\r\n", 17);
    CHECK(fgetc(csv) == EOF && !ferror(csv));
    CHECK(fclose(csv) == 0);
}

static void check_opens_csv(const char *path)
{
    FILE *const csv = fopen(path, "rb");
    CHECK(csv);
    check_csv_line(csv, "path,attempt,latency_us,ntstatus\r\n", 4);
    check_csv_line(csv, "\"Dvd:\\data\\fixture.sds\",1,400,0xC0000185\r\n", 4);
    check_csv_line(csv, "\"Dvd:\\data\\fixture.sds\",2,100,0x00000000\r\n", 4);
    check_csv_line(csv, "\"Dvd:\\data\\budget.sds\",1,30050000,0xC0000185\r\n", 4);
    check_csv_line(csv, "\"Dvd:\\data\\unavailable.sds\",1,1000,0xC000009C\r\n", 4);
    check_csv_line(csv, "\"Dvd:\\data\\unavailable.sds\",2,2000,0xC000009C\r\n", 4);
    CHECK(fgetc(csv) == EOF && !ferror(csv));
    CHECK(fclose(csv) == 0);
}

static void read_summary(const char *path, char *json, size_t capacity)
{
    FILE *const file = fopen(path, "rb");
    CHECK(file);
    const size_t bytes = fread(json, 1, capacity - 1, file);
    CHECK(feof(file) && !ferror(file));
    json[bytes] = 0;
    CHECK(fclose(file) == 0);
}

static void check_summary(const char *path)
{
    char json[8192];
    read_summary(path, json, sizeof json);
    CHECK(strstr(json, "\"status\": \"retry_budget_exhausted\""));
    CHECK(strstr(json, "\"coverage\": {\"planned_bytes\":4198400,\"read_bytes\":1052672,"
                       "\"unread_bytes\":4096,\"unchecked_bytes\":3141632}"));
    CHECK(strstr(json, "\"blocks\": {\"green\":1,\"yellow\":0,\"red\":1,\"gray\":3}"));
    CHECK(strstr(json, "\"reads\": {\"requests\":9,\"application_retries\":4,\"total_latency_us\":62107000}"));
    char budget[256];
    CHECK(snprintf(budget, sizeof budget, "\"retry_budget\": {\"limit_us\":%u,\"limited_blocks\":1,"
                   "\"unchecked_bytes\":1040384,\"slow_completed_blocks\":1}", (unsigned)DS_RETRY_BUDGET_US) > 0);
    CHECK(strstr(json, budget));
    char file_open[256];
    CHECK(snprintf(file_open, sizeof file_open, "\"file_open\": {\"unavailable_blocks\":3,\"unchecked_bytes\":2101248,"
                   "\"attempts\":5,\"total_latency_us\":30053500,\"files_failed\":2,\"files_limited\":1,"
                   "\"longest_failure_streak\":2,\"limit_us\":%u}", (unsigned)DS_OPEN_BUDGET_US) > 0);
    CHECK(strstr(json, file_open));
    CHECK(strstr(json, "\"blocks_csv_rows\": 10"));
    CHECK(strstr(json, "\"opens_csv_rows\": 5"));
}

static void check_cd_profiles(void)
{
    char track_name[] = "Track 01";
    OpticalFile track = {.path = track_name, .size = 64 * OPTICAL_AUDIO_SECTOR_BYTES};
    const OpticalInventory inventory = {
        .audio_cd = true, .complete = true, .files = &track, .count = 1, .total_bytes = track.size,
    };
    const uint32_t bytes = 32 * OPTICAL_AUDIO_SECTOR_BYTES;
    DsSummary summary = {
        .mode = DS_BENCHMARK, .outcome = DS_COMPLETE, .inventory = &inventory,
        .max_request_bytes = bytes, .planned_bytes = 2 * bytes, .read_bytes = 2 * bytes,
        .profiles = {
            {.profile = DS_SPINDLE_AUTO, .planned_bytes = bytes, .read_bytes = bytes, .requests = 1, .io_us = 80000},
            {.profile = DS_SPINDLE_CD_PROFILE_2, .planned_bytes = bytes, .read_bytes = bytes, .requests = 1, .io_us = 40000},
        },
        .spindle = {
            .profile = DS_SPINDLE_CD_PROFILE_2, .start = DS_SPINDLE_START_APPLIED, .prepared = true,
            .apply_attempted = true, .restore_attempted = true, .restore_ok = true,
            .cd = {
                .before_valid = true, .applied_valid = true, .restored_valid = true,
                .set_attempted = true, .apply_check_attempted = true,
                .restore_set_attempted = true, .restore_check_attempted = true,
                .before = {.current = 1, .maximum = 1, .fastest = 2},
                .applied = {.current = 2, .maximum = 2, .fastest = 2},
                .restored = {.current = 1, .maximum = 1, .fastest = 2},
            },
        },
    };
    DsReport report = {0};
    CHECK(ds_report_begin(&report));
    char json[8192], path[DS_REPORT_PATH + 16];
    CHECK(snprintf(path, sizeof path, "%s/summary.json", report.directory) > 0);
    CHECK(ds_report_checkpoint(&report, &summary));
    read_summary(path, json, sizeof json);
    CHECK(strstr(json, "\"offset_basis\": \"track_bytes\""));
    CHECK(strstr(json, "\"requested_profile\":2,\"name\":\"CD Profile 2\",\"preparation\":\"accepted\""));
    CHECK(strstr(json, "\"restore_profile\":1,\"restore_ok\":true"));
    CHECK(strstr(json, "\"profile_kind\":\"audio_cd\",\"cd\":{\"before\":{\"current\":1,\"maximum\":1,\"fastest\":2,\"desired\":0},"
                       "\"applied\":{\"current\":2,\"maximum\":2,\"fastest\":2,\"desired\":0},"
                       "\"restored\":{\"current\":1,\"maximum\":1,\"fastest\":2,\"desired\":0},"
                       "\"apply_readback_status\":\"0x00000000\",\"restore_command_status\":\"0x00000000\","
                       "\"restore_readback_status\":\"0x00000000\"}"));
    CHECK(strstr(json, "\"spindle_profile\":0") && strstr(json, "\"spindle_profile\":2"));

    summary.profiles[0] = (DsProfileStats){.planned_bytes = bytes};
    summary.profiles[1] = (DsProfileStats){0};
    summary.planned_bytes = bytes;
    summary.read_bytes = 0;
    summary.outcome = DS_SPINDLE_ERROR;
    summary.spindle = (DsSpindleReport){
        .start = DS_SPINDLE_START_RESTORE_BLOCKED, .prepared = true,
        .prior_restore_blocked = true, .prior_restore_status = UINT32_C(0xc0000185),
    };
    CHECK(ds_report_checkpoint(&report, &summary));
    read_summary(path, json, sizeof json);
    CHECK(strstr(json, "\"preparation\":\"restore_blocked\""));
    CHECK(strstr(json, "\"prior_restore_blocked\":true,\"prior_restore_status\":\"0xC0000185\""));
    CHECK(strstr(json, "\"command_status\":null") && strstr(json, "\"restore_profile\":null"));
    CHECK(strstr(json, "\"cd\":{\"before\":null,\"applied\":null,\"restored\":null,"
                       "\"apply_readback_status\":null,\"restore_command_status\":null,\"restore_readback_status\":null}"));
    CHECK(strstr(json, "\"spindle_profile\":0") && !strstr(json, "\"spindle_profile\":2"));

    CHECK(ds_report_close(&report) && unlink(path) == 0);
    CHECK(snprintf(path, sizeof path, "%s/blocks.csv", report.directory) > 0 && unlink(path) == 0);
    CHECK(snprintf(path, sizeof path, "%s/opens.csv", report.directory) > 0 && unlink(path) == 0);
    CHECK(rmdir(report.directory) == 0);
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
    char csv_path[DS_REPORT_PATH + 16], opens_path[DS_REPORT_PATH + 16], summary_path[DS_REPORT_PATH + 16];
    CHECK(snprintf(csv_path, sizeof csv_path, "%s/blocks.csv", report.directory) > 0);
    CHECK(snprintf(opens_path, sizeof opens_path, "%s/opens.csv", report.directory) > 0);
    CHECK(snprintf(summary_path, sizeof summary_path, "%s/summary.json", report.directory) > 0);
    check_csv(csv_path);
    check_opens_csv(opens_path);
    check_summary(summary_path);
    CHECK(report.rows == 10 && report.open_rows == 5 && ds_report_close(&report));
    CHECK(!report.csv && !report.opens_csv);
    CHECK(unlink(csv_path) == 0 && unlink(opens_path) == 0 && unlink(summary_path) == 0);
    CHECK(rmdir(report.directory) == 0);
    check_cd_profiles();
    CHECK(rmdir("game:/Reports") == 0 && rmdir("game:") == 0);
    CHECK(chdir("..") == 0 && rmdir(scratch) == 0);
    puts("DiscScan report cases passed (retry budget, red/gray coverage, slow green, file-open telemetry, CD profiles).");
    return EXIT_SUCCESS;
}
