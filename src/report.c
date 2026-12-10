#include "report.h"

#include <errno.h>
#include <inttypes.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef DS_BUILD_ID
#define DS_BUILD_ID "local"
#endif

#define REPORTS "game:/Reports"

static void json_string(FILE *file, const char *text)
{
    fputc('"', file);
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if (*p == '"' || *p == '\\')
            fputc('\\', file);
        if (*p < 0x20 || *p >= 0x7f)
            fprintf(file, "\\u%04x", (unsigned)*p);
        else
            fputc(*p, file);
    }
    fputc('"', file);
}

static void json_nonempty(FILE *file, const char *text)
{
    if (*text)
        json_string(file, text);
    else
        fputs("null", file);
}

static void status_hex(FILE *file, const uint32_t *status, bool json)
{
    if (status)
        fprintf(file, json ? "\"0x%08" PRIX32 "\"" : "0x%08" PRIX32, *status);
    else if (json)
        fputs("null", file);
}

static const char *tile_name(DsBlockState state)
{
    static const char *const names[] = { "gray", "green", "yellow", "red" };
    return names[state];
}

static const char *stop_name(DsStopReason stop)
{
    switch (stop) {
    case DS_STOP_NONE: return "";
    case DS_STOP_CANCELLED: return "cancelled";
    case DS_STOP_MEDIA_CHANGED: return "media_changed";
    case DS_STOP_INVALID_RANGE: return "invalid_range";
    case DS_STOP_RETRY_BUDGET: return "retry_budget";
    }
    return "";
}

static void csv_quoted(FILE *file, const char *value)
{
    fputc('"', file);
    for (const char *p = value; *p; ++p) {
        if (*p == '"')
            fputc('"', file);
        fputc((unsigned char)*p, file);
    }
    fputc('"', file);
}

static FILE *csv_row(DsReport *report, const char *kind, const char *path)
{
    FILE *file = report->csv;
    if (!file || report->error)
        return NULL;
    fprintf(file, "%s,", kind);
    csv_quoted(file, path);
    fputc(',', file);
    report->rows++;
    return file;
}

static bool flush_file(FILE *file)
{
    return !ferror(file) && fflush(file) == 0 && fsync(fileno(file)) == 0;
}

bool ds_report_begin(DsReport *report)
{
    if (mkdir(REPORTS, 0777) != 0 && errno != EEXIST) {
        report->error = errno;
        return false;
    }
    const uint32_t stamp = (uint32_t)time(NULL);
    for (unsigned index = 0; index < 1000; ++index) {
        snprintf(report->directory, sizeof report->directory, REPORTS "/R%08" PRIX32 "%03u", stamp, index);
        if (mkdir(report->directory, 0777) == 0) {
            char path[DS_REPORT_PATH + 16];
            snprintf(path, sizeof path, "%s/blocks.csv", report->directory);
            report->csv = fopen(path, "wb");
            if (!report->csv) {
                report->error = errno;
                return false;
            }
            snprintf(path, sizeof path, "%s/opens.csv", report->directory);
            report->opens_csv = fopen(path, "wb");
            if (!report->opens_csv) {
                report->error = errno;
                ds_report_close(report);
                return false;
            }
            fputs("kind,path,offset,length,state,bytes_read,unread_bytes,unchecked_bytes,attempts,retries,latency_us,"
                  "ntstatus,first_failure_ntstatus,open_ntstatus,crc32,spindle_profile,stop_reason\r\n", report->csv);
            fputs("path,attempt,latency_us,ntstatus\r\n", report->opens_csv);
            return true;
        }
        if (errno != EEXIST)
            break;
    }
    report->error = errno;
    report->directory[0] = 0;
    return false;
}

void ds_report_file(DsReport *report, const OpticalFile *entry)
{
    FILE *file = csv_row(report, "file", entry->path);
    if (file)
        fprintf(file, ",%" PRIu64 ",,,,,,,,,,,,,\r\n", entry->size);
}

void ds_report_open_attempt(DsReport *report, const char *path, uint32_t attempt,
                            uint64_t latency_us, uint32_t status)
{
    FILE *file = report->opens_csv;
    if (!file || report->error)
        return;
    csv_quoted(file, path);
    fprintf(file, ",%" PRIu32 ",%" PRIu64 ",", attempt, latency_us);
    status_hex(file, &status, false);
    fputs("\r\n", file);
    report->open_rows++;
}

void ds_report_tile(DsReport *report, const char *path, const DsTile *tile, const uint32_t *crc32)
{
    FILE *file = csv_row(report, "block", path);
    if (!file)
        return;
    const DsBlockResult *result = &tile->result;
    fprintf(file, "%" PRIu64 ",%" PRIu32 ",%s,%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32
            ",%" PRIu64 ",", tile->offset, tile->length, tile_name(result->state), result->read_bytes,
            result->unread_bytes, result->unchecked_bytes, result->attempts, result->retry_calls, result->latency_us);
    status_hex(file, result->attempts ? &result->last_status : NULL, false);
    fputc(',', file);
    status_hex(file, result->had_failure ? &result->first_failure_status : NULL, false);
    fputc(',', file);
    status_hex(file, tile->open_failed ? &tile->open_status : NULL, false);
    fputc(',', file);
    if (crc32)
        fprintf(file, "%08" PRIX32, *crc32);
    const char *reason = stop_name(result->stop);
    if (result->stop == DS_STOP_NONE && tile->open_failed)
        reason = tile->open_limited ? "open_budget" : "open_failed";
    fprintf(file, ",%s,%s\r\n", ds_spindle_profile_name(tile->profile), reason);
}

void ds_report_gap(DsReport *report, const char *path, uint64_t offset, uint64_t length,
                   DsBlockState state, const uint32_t *status)
{
    FILE *file = csv_row(report, "gap", path);
    if (!file)
        return;
    fprintf(file, "%" PRIu64 ",%" PRIu64 ",%s,0,%" PRIu64 ",%" PRIu64 ",,,,", offset, length,
            tile_name(state), state == DS_RED ? length : 0, state == DS_GRAY ? length : 0);
    status_hex(file, status, false);
    fputs(",,,,,\r\n", file);
}

static void write_inventory(FILE *file, const OpticalInventory *inventory)
{
    const bool audio_cd = inventory && inventory->audio_cd;
    fputs("  \"inventory\": {\"scope\":", file);
    json_string(file, audio_cd ? "audio_cd_tracks" : "accessible files under " OPTICAL_ROOT);
    fprintf(file, ",\"complete\":%s,\"files\":%zu", inventory && inventory->complete ? "true" : "false",
            inventory && !audio_cd ? inventory->count : 0);
    if (audio_cd)
        fprintf(file, ",\"tracks\":%zu", inventory->count);
    fprintf(file, ",\"bytes\":%" PRIu64 ",\"errors\":%zu,\"status\":",
            inventory ? inventory->total_bytes : 0, inventory ? inventory->errors : 0);
    status_hex(file, inventory && inventory->has_status ? &inventory->status : NULL, true);
    fputs(",\"error_path\":", file);
    json_nonempty(file, inventory ? inventory->error_path : "");
    fputs(",\"error\":", file);
    json_nonempty(file, inventory && inventory->error ? inventory->error : "");
    fputs("},\n", file);
}

static void write_disc(FILE *file, const DsSummary *summary, bool audio_cd)
{
    const bool execution_attempted = !audio_cd && summary->execution_attempted;
    fputs("  \"disc\": {\"xex_path\":", file);
    json_nonempty(file, audio_cd ? "" : OPTICAL_XEX_PATH);
    fputs(",\"execution_id_status\":", file);
    const char *status = audio_cd ? "not_applicable" : "not_attempted";
    if (execution_attempted)
        status = xex_id_status_name(summary->execution_status);
    json_string(file, status);
    fputs(",\"execution_id_io_status\":", file);
    status_hex(file, execution_attempted ? &summary->execution_io_status : NULL, true);
    const XexExecutionId *id = &summary->execution_id;
    if (execution_attempted && summary->execution_status == XEX_ID_FOUND) {
        fprintf(file, ",\"title_id\":\"%08" PRIX32 "\",\"media_id\":\"%08" PRIX32 "\","
                "\"disc_number\":%u,\"disc_count\":%u", id->title_id, id->media_id,
                (unsigned)id->disc_number, (unsigned)id->disc_count);
    } else {
        fputs(",\"title_id\":null,\"media_id\":null,\"disc_number\":null,\"disc_count\":null", file);
    }
    fputs(",\"physical_layers\":null,\"layer_break\":null},\n", file);
}

static void write_audio_cd(FILE *file, const OpticalInventory *inventory)
{
    fprintf(file, "  \"audio_cd\": {\"sector_bytes\":%u,\"lba_basis\":\"toc\",\"tracks\":[",
            (unsigned)OPTICAL_AUDIO_SECTOR_BYTES);
    for (size_t i = 0; i < inventory->count; ++i) {
        const OpticalFile *track = &inventory->files[i];
        fputs(i ? ",{\"path\":" : "{\"path\":", file);
        json_string(file, track->path);
        fprintf(file, ",\"start_lba\":%" PRIu32 ",\"sectors\":%" PRIu64 "}",
                track->audio_lba, track->size / OPTICAL_AUDIO_SECTOR_BYTES);
    }
    fputs("]},\n", file);
}

static void write_drive(FILE *file, const DsSummary *summary)
{
    const DiscDriveInfo *drive = &summary->drive;
    fputs("  \"drive\": {\"query\":\"ATA IDENTIFY PACKET DEVICE\",\"state\":", file);
    json_string(file, disc_drive_state_name(drive->state));
    fputs(",\"source\":", file);
    json_nonempty(file, drive->source);
    fputs(",\"detail\":", file);
    json_nonempty(file, drive->detail);
    fputs(",\"model\":", file);
    json_nonempty(file, drive->model);
    fputs(",\"reported_firmware\":", file);
    json_nonempty(file, drive->firmware);
    fputs(",\"ntstatus\":", file);
    status_hex(file, drive->has_ntstatus ? &drive->ntstatus : NULL, true);
    if (drive->has_ata_status)
        fprintf(file, ",\"ata_status\":\"0x%02X\",\"ata_error\":\"0x%02X\"", drive->ata_status, drive->ata_error);
    fputs("},\n", file);
}

static unsigned spindle_profile_code(DsSpindleProfile profile)
{
    switch (profile) {
    case DS_SPINDLE_CD_PROFILE_1: return 1;
    case DS_SPINDLE_CD_PROFILE_2: return 2;
    default: return (unsigned)profile;
    }
}

static void write_cd_snapshot(FILE *file, const DsCdSpindleSnapshot *snapshot, bool valid)
{
    if (valid)
        fprintf(file, "{\"current\":%" PRIu32 ",\"maximum\":%" PRIu32 ",\"fastest\":%" PRIu32 ",\"desired\":%" PRIu32 "}",
                snapshot->current, snapshot->maximum, snapshot->fastest, snapshot->desired);
    else
        fputs("null", file);
}

static void write_spindle(FILE *file, const DsSpindleReport *spindle, bool audio_cd)
{
    static const char *const preparation[] = {
        "auto", "accepted", "unavailable", "set_failed", "restore_blocked", "invalid"
    };
    fprintf(file, "  \"spindle\": {\"requested_profile\":%u,\"name\":", spindle_profile_code(spindle->profile));
    json_string(file, ds_spindle_profile_name(spindle->profile));
    fputs(",\"preparation\":", file);
    json_string(file, spindle->prepared ? preparation[spindle->start] : "not_attempted");
    fprintf(file, ",\"backend_busy\":%s", spindle->backend_busy ? "true" : "false");
    fputs(",\"backend_status\":", file);
    status_hex(file, spindle->backend_failed ? &spindle->backend_status : NULL, true);
    fputs(",\"command_status\":", file);
    if (audio_cd)
        status_hex(file, spindle->cd.set_attempted ? &spindle->cd.set_status : NULL, true);
    else
        status_hex(file, spindle->apply_attempted ? &spindle->apply_status : NULL, true);
    fputs(",\"actual_spindle_rpm\":null,\"restore_profile\":", file);
    if (spindle->restore_attempted && audio_cd && spindle->cd.before_valid)
        fprintf(file, "%" PRIu32, spindle->cd.before.maximum);
    else
        fputs(spindle->restore_attempted && !audio_cd ? "1" : "null", file);
    fputs(",\"restore_ok\":", file);
    fputs(spindle->restore_attempted ? (spindle->restore_ok ? "true" : "false") : "null", file);
    fputs(",\"restore_status\":", file);
    status_hex(file, spindle->restore_attempted ? &spindle->restore_status : NULL, true);
    if (spindle->prior_restore_blocked) {
        fputs(",\"prior_restore_blocked\":true,\"prior_restore_status\":", file);
        status_hex(file, &spindle->prior_restore_status, true);
    }
    if (audio_cd) {
        fputs(",\"profile_kind\":\"audio_cd\",\"cd\":{\"before\":", file);
        write_cd_snapshot(file, &spindle->cd.before, spindle->cd.before_valid);
        fputs(",\"applied\":", file);
        write_cd_snapshot(file, &spindle->cd.applied, spindle->cd.applied_valid);
        fputs(",\"restored\":", file);
        write_cd_snapshot(file, &spindle->cd.restored, spindle->cd.restored_valid);
        fputs(",\"apply_readback_status\":", file);
        status_hex(file, spindle->cd.apply_check_attempted ? &spindle->cd.apply_check_status : NULL, true);
        fputs(",\"restore_command_status\":", file);
        status_hex(file, spindle->cd.restore_set_attempted ? &spindle->cd.restore_set_status : NULL, true);
        fputs(",\"restore_readback_status\":", file);
        status_hex(file, spindle->cd.restore_check_attempted ? &spindle->cd.restore_check_status : NULL, true);
        fputc('}', file);
    }
    fputs("},\n", file);
}

bool ds_report_checkpoint(DsReport *report, const DsSummary *summary)
{
    if (report->error)
        return false;
    if (!flush_file(report->csv) || !flush_file(report->opens_csv)) {
        report->error = errno ? errno : EIO;
        return false;
    }
    char temporary[DS_REPORT_PATH + 16], path[DS_REPORT_PATH + 16];
    snprintf(temporary, sizeof temporary, "%s/summary.tmp", report->directory);
    snprintf(path, sizeof path, "%s/summary.json", report->directory);
    FILE *file = fopen(temporary, "wb");
    if (!file) {
        report->error = errno;
        return false;
    }
    static const char *const modes[] = { "quick", "full", "benchmark" };
    const bool audio_cd = summary->inventory && summary->inventory->audio_cd;
    fprintf(file, "{\n  \"schema\": 1,\n  \"app\": \"DiscScan\",\n  \"version\": \"%s\",\n  \"build\": \"%s\",\n  \"mode\": \"%s\",\n"
            "  \"status\": \"%s\",\n  \"offset_basis\": \"%s\",\n", DS_VERSION, DS_BUILD_ID,
            modes[summary->mode], ds_outcome_name(summary->outcome), audio_cd ? "track_bytes" : "file_bytes");
    write_inventory(file, summary->inventory);
    write_disc(file, summary, audio_cd);
    if (audio_cd)
        write_audio_cd(file, summary->inventory);
    write_drive(file, summary);
    write_spindle(file, &summary->spindle, audio_cd);
    fprintf(file, "  \"coverage\": {\"planned_bytes\":%" PRIu64 ",\"read_bytes\":%" PRIu64
            ",\"unread_bytes\":%" PRIu64 ",\"unchecked_bytes\":%" PRIu64 "},\n",
            summary->planned_bytes, summary->read_bytes, summary->unread_bytes,
            summary->planned_bytes - summary->read_bytes - summary->unread_bytes);
    fprintf(file, "  \"blocks\": {\"green\":%" PRIu32 ",\"yellow\":%" PRIu32 ",\"red\":%" PRIu32
            ",\"gray\":%" PRIu32 "},\n", summary->green, summary->yellow, summary->red, summary->gray);
    fprintf(file, "  \"reads\": {\"requests\":%" PRIu64 ",\"application_retries\":%" PRIu64
            ",\"total_latency_us\":%" PRIu64 "},\n", summary->attempts, summary->retries, summary->io_us);
    fprintf(file, "  \"retry_budget\": {\"limit_us\":%u,\"limited_blocks\":%" PRIu32
            ",\"unchecked_bytes\":%" PRIu64 ",\"slow_completed_blocks\":%" PRIu32 "},\n",
            (unsigned)DS_RETRY_BUDGET_US, summary->limited_blocks, summary->limited_bytes,
            summary->slow_read_blocks);
    fprintf(file, "  \"file_open\": {\"unavailable_blocks\":%" PRIu32 ",\"unchecked_bytes\":%" PRIu64
            ",\"attempts\":%" PRIu64 ",\"total_latency_us\":%" PRIu64 ",\"files_failed\":%" PRIu32
            ",\"files_limited\":%" PRIu32 ",\"longest_failure_streak\":%" PRIu32 ",\"limit_us\":%u},\n",
            summary->open_failed_blocks, summary->open_failed_bytes, summary->open_attempts, summary->open_latency_us,
            summary->open_failed_files, summary->open_limited_files, summary->open_longest_failure_streak,
            (unsigned)DS_OPEN_BUDGET_US);
    const double average_bps = summary->elapsed_us ? (double)summary->read_bytes * 1e6 / summary->elapsed_us : 0;
    fprintf(file, "  \"speed\": {\"elapsed_us\":%" PRIu64 ",\"average_bytes_per_second\":%.0f,"
            "\"peak_sample_bytes_per_second\":%" PRIu32 "},\n", summary->elapsed_us, average_bps, summary->peak_bps);
    const unsigned block_bytes = audio_cd ? OPTICAL_AUDIO_REQUEST_SECTORS * OPTICAL_AUDIO_SECTOR_BYTES : DS_BLOCK_SIZE;
    fprintf(file, "  \"policy\": {\"block_bytes\":%u,\"max_request_bytes\":%" PRIu32 ",\"refine_bytes\":[",
            block_bytes, summary->max_request_bytes);
    if (audio_cd)
        fprintf(file, "%u", (unsigned)OPTICAL_AUDIO_SECTOR_BYTES);
    else
        fprintf(file, "%u,%u", (unsigned)DS_MIDDLE_SIZE, (unsigned)DS_MIN_SIZE);
    fprintf(file, "],\"extra_attempts\":%u,\"refinement_extra_attempts\":%u},\n",
            (unsigned)DS_EXTRA_ATTEMPTS, (unsigned)DS_SUBDIVISION_EXTRA_ATTEMPTS);
    if (summary->mode == DS_BENCHMARK) {
        fputs("  \"benchmark_profiles\": [\n", file);
        const size_t profile_count = audio_cd && summary->profiles[1].profile == DS_SPINDLE_AUTO ? 1 : DS_PROFILE_COUNT;
        for (size_t i = 0; i < profile_count; ++i) {
            const DsProfileStats *profile = &summary->profiles[i];
            const double bps = profile->io_us ? (double)profile->read_bytes * 1e6 / profile->io_us : 0;
            fprintf(file, "    {\"spindle_profile\":%u,\"max_request_bytes\":%" PRIu32 ",\"planned_bytes\":%" PRIu64
                    ",\"read_bytes\":%" PRIu64 ",\"native_requests\":%" PRIu64
                    ",\"total_io_us\":%" PRIu64 ",\"read_bytes_per_io_second\":%.0f}%s\n",
                    spindle_profile_code(profile->profile), summary->max_request_bytes,
                    profile->planned_bytes, profile->read_bytes, profile->requests,
                    profile->io_us, bps, i + 1 == profile_count ? "" : ",");
        }
        fputs("  ],\n", file);
    }
    fprintf(file, "  \"blocks_csv_rows\": %" PRIu64 ",\n  \"opens_csv_rows\": %" PRIu64 "\n}\n",
            report->rows, report->open_rows);
    if (!flush_file(file))
        report->error = errno ? errno : EIO;
    if (fclose(file) != 0 && !report->error)
        report->error = errno;
    if (!report->error && rename(temporary, path) != 0)
        report->error = errno;
    return report->error == 0;
}

bool ds_report_close(DsReport *report)
{
    if (report->csv && fclose(report->csv) != 0 && !report->error)
        report->error = errno;
    if (report->opens_csv && fclose(report->opens_csv) != 0 && !report->error)
        report->error = errno;
    report->csv = NULL;
    report->opens_csv = NULL;
    return report->error == 0;
}
