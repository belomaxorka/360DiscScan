#include "session.h"
#include "report_path.h"
#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include "xsdk/text.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifndef DS_BUILD_ID
#define DS_BUILD_ID "local"
#endif

#define APP_TITLE "360DiscScan"

#define INK UINT32_C(0xffe6edf3)
#define MUTED UINT32_C(0xff9aabc0)
#define ACCENT UINT32_C(0xff63c5ef)
#define BACKGROUND UINT32_C(0xff101923)
#define BLOCK "█"
#define LEGEND_MARK "■"

enum { MAP_ROW_PITCH = 24, MAP_LEGEND_GAP = MAP_ROW_PITCH - XSDK_TEXT_CELL_HEIGHT, MEDIA_POLL_MS = 750 };

static const uint32_t tile_colors[] = { 0xff627182, 0xff68da8f, 0xffffce66, 0xffff6875 };

typedef struct {
    uint32_t width, height, columns, rows, selected;
    int32_t left, right, top, bottom, grid_y, detail_y, page_status_x;
    DsSpindleProfile dvd_profile, cd_profile;
    bool graph, compact, follow, audio_cd_present;
} Screen;

typedef struct {
    uint16_t buttons;
    bool left_trigger, right_trigger;
} Pad;

static Screen make_screen(uint32_t width, uint32_t height)
{
    const bool compact = height < 600;
    Screen screen = {
        .width = width, .height = height, .compact = compact, .follow = true,
        .left = (int32_t)(width / 12), .right = (int32_t)(width - width / 12),
        .top = (int32_t)(height / 12), .bottom = (int32_t)(height - height / 12)
    };
    screen.grid_y = screen.top + (compact ? 132 : 152);
    screen.page_status_x = screen.left;
    if (screen.right - screen.left >= 900)
        screen.page_status_x += 450;
    else
        screen.grid_y += 20;
    screen.detail_y = screen.bottom - 128;
    screen.columns = (uint32_t)(screen.right - screen.left) / 30;
    if (screen.detail_y > screen.grid_y)
        screen.rows = (uint32_t)(screen.detail_y - screen.grid_y) / MAP_ROW_PITCH;
    if (screen.columns > 45)
        screen.columns = 45;
    if (screen.rows > 16)
        screen.rows = 16;
    return screen;
}

static void line(const Screen *screen, int32_t x, int32_t y, uint32_t scale, uint32_t color,
                 const char *format, ...) __attribute__((format(printf, 6, 7)));

static void line(const Screen *screen, int32_t x, int32_t y, uint32_t scale, uint32_t color,
                 const char *format, ...)
{
    char text[1024];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(text, sizeof text, format, arguments);
    va_end(arguments);
    const int32_t limit = (screen->right - x) / (int32_t)(XSDK_TEXT_CELL_WIDTH * scale);
    if (limit <= 0)
        return;
    int32_t columns = 0;
    for (char *p = text; *p; ++p) {
        const unsigned char byte = (unsigned char)*p;
        if ((byte & 0xc0) != 0x80 && columns++ == limit) {
            *p = 0;
            break;
        }
        if (byte < 0x20 || byte == 0x7f)
            *p = '?';
    }
    xsdk_text_draw(x, y, scale, color, text);
}

static Pad input(void)
{
    Pad pad = { 0 };
    for (uint32_t i = 0; i < 4; ++i) {
        INPUT_STATE state = { 0 };
        if (XamInputGetState(i, 0, &state) == ERROR_SUCCESS) {
            pad.buttons |= state.gamepad.buttons;
            pad.left_trigger |= state.gamepad.left_trigger > 100;
            pad.right_trigger |= state.gamepad.right_trigger > 100;
        }
    }
    return pad;
}

static const char *phase_name(const DsView *view)
{
    if (view->cancelling && (view->phase == DS_SPINDLE ||
                            view->phase == DS_READING || view->phase == DS_INVENTORY))
        return "Cancel requested. Waiting for the current disc request.";
    switch (view->phase) {
    case DS_IDLE: return "Ready";
    case DS_SPINDLE: return "Preparing the requested drive profile";
    case DS_INVENTORY: return "Detecting disc and listing readable ranges";
    case DS_READING:
        if (view->mode == DS_BENCHMARK)
            return view->audio_cd ? "Measuring Audio CD throughput" : "Measuring DVD throughput";
        if (view->audio_cd)
            return view->mode == DS_QUICK ? "Reading Audio CD samples" : "Scanning audio tracks";
        return view->mode == DS_QUICK ? "Reading sample ranges" : "Scanning accessible files";
    case DS_SAVING: return "Saving reports";
    case DS_FINISHED:
        switch (view->outcome) {
        case DS_COMPLETE: return "Pass completed";
        case DS_CANCELLED: return "Cancelled";
        case DS_MEDIA_REMOVED: return "Disc removed, changed or absent";
        case DS_INCOMPLETE_INVENTORY:
            return view->audio_cd ? "Audio track list incomplete. See summary.json." : "File listing incomplete. See summary.json.";
        case DS_NO_FILES: return view->audio_cd ? "No readable audio track ranges found" : "No readable file ranges found";
        case DS_RESOURCE_ERROR: return "Could not start or allocate the scan";
        case DS_REPORT_ERROR: return "Could not save report";
        case DS_SPINDLE_ERROR: return "Drive profile unavailable or unverified. See summary.json.";
        case DS_PARTIAL_RETRY_BUDGET: return "Partial pass: retry time limit";
        case DS_PARTIAL_FILE_ACCESS: return view->audio_cd ? "Partial pass: CD access errors" : "Partial pass: file open errors";
        case DS_RUNNING: break;
        }
        break;
    }
    return "";
}

static void draw_phase(const Screen *screen, const DsView *view, int32_t y)
{
    const int32_t x = screen->left;
    if (view->open_attempt) {
        const char *status = "";
        char streak[32];
        if (view->cancelling)
            status = " | Cancel pending";
        else if (view->open_failure_streak) {
            snprintf(streak, sizeof streak, " | %" PRIu32 " failed in a row", view->open_failure_streak);
            status = streak;
        } else if (view->pending_open_us >= DS_OPEN_BUDGET_US)
            status = " | Still pending";
        line(screen, x, y, 1, ACCENT, "Opening %s %" PRIu32 "/%u | %.1f s%s",
             view->audio_cd ? "CD drive" : "file", view->open_attempt,
             (unsigned)(DS_EXTRA_ATTEMPTS + 1), (double)view->pending_open_us / 1000000, status);
    } else if (view->pending_read_us >= DS_RETRY_BUDGET_US) {
        line(screen, x, y, 1, ACCENT, "%s: %" PRIu64 " s",
             view->cancelling ? "Cancel pending" : "Disc request pending", view->pending_read_us / 1000000);
    } else if (!view->audio_cd && view->phase == DS_FINISHED && view->open_failed_files &&
               (view->outcome == DS_PARTIAL_FILE_ACCESS || view->outcome == DS_INCOMPLETE_INVENTORY ||
                view->outcome == DS_CANCELLED)) {
        const char *status = phase_name(view);
        if (view->outcome == DS_PARTIAL_FILE_ACCESS)
            status = "Partial pass";
        else if (view->outcome == DS_INCOMPLETE_INVENTORY)
            status = "Incomplete file list";
        line(screen, x, y, 1, ACCENT, "%s | %" PRIu32 " file%s failed to open",
             status, view->open_failed_files, view->open_failed_files == 1 ? "" : "s");
    } else if (view->phase == DS_READING && view->open_failure_streak && !view->cancelling) {
        line(screen, x, y, 1, ACCENT, "Scanning | Open failures in a row %" PRIu32, view->open_failure_streak);
    } else {
        line(screen, x, y, 1, ACCENT, "%s", phase_name(view));
    }
}

static void draw_map(const Screen *screen, const DsView *view)
{
    if (!view->page_cells)
        return;
    const uint32_t count = view->page_cells;
    for (uint32_t row = 0; row * screen->columns < count; ++row) {
        const uint32_t begin = row * screen->columns;
        const uint32_t cells = count - begin < screen->columns ? count - begin : screen->columns;
        const int32_t y = screen->grid_y + MAP_LEGEND_GAP + (int32_t)row * MAP_ROW_PITCH;
        for (unsigned state = DS_GRAY; state <= DS_RED; ++state) {
            char glyphs[45 * 7 + 1], *out = glyphs;
            bool used = false;
            for (uint32_t column = 0; column < cells; ++column) {
                if (view->states[begin + column] == (DsBlockState)state) {
                    memcpy(out, BLOCK BLOCK " ", 7);
                    out += 7;
                    used = true;
                } else {
                    memcpy(out, "   ", 3);
                    out += 3;
                }
            }
            *out = 0;
            if (used)
                xsdk_text_draw(screen->left, y, 1, tile_colors[state], glyphs);
        }
    }
    const uint32_t position = view->selected - view->page_start;
    xsdk_text_draw(screen->left + (int32_t)(position % screen->columns) * 30 + 20,
                   screen->grid_y + MAP_LEGEND_GAP + (int32_t)(position / screen->columns) * MAP_ROW_PITCH,
                   1, INK, "<");
}

static void draw_speed(const Screen *screen, const DsView *view)
{
    if (!view->speed_count)
        return;
    const uint32_t capacity = (uint32_t)(screen->right - screen->left) / 20;
    const size_t points = view->speed_count < capacity ? view->speed_count : capacity;
    const size_t first = view->speed_count - points;
    uint32_t peak = 1;
    for (size_t i = first; i < view->speed_count; ++i) {
        if (view->speed[i] > peak)
            peak = view->speed[i];
    }
    line(screen, screen->left, screen->grid_y, 1, MUTED, "Peak %.2f %s/s",
         (double)peak / (view->audio_cd ? 1024 : 1048576), view->audio_cd ? "KiB" : "MiB");
    const uint32_t rows = (uint32_t)(screen->detail_y - screen->grid_y - 23) / 20;
    for (uint32_t row = 0; row < rows; ++row) {
        char glyphs[DS_SPEED_POINTS * 4 + 1], *out = glyphs;
        for (size_t i = first; i < view->speed_count; ++i) {
            const uint32_t value = view->speed[i];
            if (value && (uint64_t)value * rows > (uint64_t)(rows - 1 - row) * peak) {
                memcpy(out, BLOCK " ", 4);
                out += 4;
            } else {
                memcpy(out, "  ", 2);
                out += 2;
            }
        }
        *out = 0;
        xsdk_text_draw(screen->left, screen->grid_y + 22 + (int32_t)row * 20, 1, ACCENT, glyphs);
    }
}

static void format_bytes(char *buffer, size_t capacity, uint64_t bytes)
{
    if (bytes < 1024)
        snprintf(buffer, capacity, "%" PRIu64 " B", bytes);
    else if (bytes < 1048576)
        snprintf(buffer, capacity, "%.1f KiB", (double)bytes / 1024);
    else
        snprintf(buffer, capacity, "%.1f MiB", (double)bytes / 1048576);
}

static void draw_path(const Screen *screen, int32_t y, uint32_t color, const char *path)
{
    const size_t columns = (size_t)(screen->right - screen->left) / XSDK_TEXT_CELL_WIDTH;
    if (strlen(path) > columns && columns > 3) {
        path += strlen(path) - columns + 3;
        while (((unsigned char)*path & 0xc0) == 0x80)
            ++path;
        line(screen, screen->left, y, 1, color, "...%s", path);
    } else {
        line(screen, screen->left, y, 1, color, "%s", path);
    }
}

static void draw_detail(const Screen *screen, const DsView *view)
{
    const int32_t x = screen->left, y = screen->detail_y;
    if (screen->graph) {
        const double elapsed = (double)view->elapsed_us / 1e6;
        const unsigned scale = view->audio_cd ? 1024 : 1048576;
        const char *unit = view->audio_cd ? "KiB" : "MiB";
        const double average = elapsed > 0 ? (double)view->read_bytes / elapsed / scale : 0;
        line(screen, x, y, 1, INK, "Latest %.2f %s/s  Avg %.2f %s/s", (double)view->recent_bps / scale, unit, average, unit);
        line(screen, x, y + 20, 1, MUTED, "Read bytes per elapsed second");
    } else if (view->cells) {
        draw_path(screen, y, INK, view->file);
        const DsBlockResult *result = &view->tile.result;
        if (view->audio_cd)
            line(screen, x, y + 20, 1, MUTED, "Track offset %" PRIu64 " B | Length %" PRIu32 " B",
                 view->tile.offset, view->tile.length);
        else
            line(screen, x, y + 20, 1, MUTED, "#%" PRIu32 "  Offset %" PRIu64 "  Length %" PRIu32,
                 view->selected + 1, view->tile.offset, view->tile.length);
        if (view->tile.open_failed) {
            const char *reason = view->tile.open_limited ? "Open time limit" : "Open failed";
            line(screen, x, y + 40, 1, MUTED, "%s | NTSTATUS 0x%08" PRIX32,
                 reason, view->tile.open_status);
        } else if (result->stop == DS_STOP_RETRY_BUDGET) {
            char unchecked[32];
            format_bytes(unchecked, sizeof unchecked, result->unchecked_bytes);
            line(screen, x, y + 40, 1, MUTED, "Retry limit | %s unchecked | 0x%08" PRIX32,
                 unchecked, result->last_status);
        } else if (result->attempts) {
            const uint32_t status = result->had_failure ? result->first_failure_status : result->last_status;
            line(screen, x, y + 40, 1, MUTED, "Calls %" PRIu32 " | %" PRIu64 "ms | %s0x%08" PRIX32, result->attempts,
                 result->latency_us / 1000, result->had_failure ? "First " : "", status);
        }
    }
    if (view->report_errno)
        line(screen, x, y + 60, 1, tile_colors[DS_RED], "Report error %d", view->report_errno);
    else if (view->worker_status)
        line(screen, x, y + 60, 1, tile_colors[DS_RED], "Worker NTSTATUS 0x%08" PRIX32, view->worker_status);
    else if (view->report_path[0]) {
        char path[DS_DISPLAY_PATH];
        (void)ds_report_display_path(path, sizeof path, ExLoadedImageName, view->report_path);
        draw_path(screen, y + 60, MUTED, path);
    }
}

static void draw_drive(const Screen *screen, const DiscDriveInfo *drive)
{
    const int32_t x = screen->left, y = screen->grid_y;
    line(screen, x, y, 1, INK, "ATA IDENTIFY PACKET DEVICE");
    line(screen, x, y + 21, 1, MUTED, "%s", disc_drive_state_name(drive->state));
    if (drive->model[0])
        line(screen, x, y + 42, 1, INK, "%s", drive->model);
    if (drive->firmware[0])
        line(screen, x, y + 63, 1, MUTED, "Reported revision %s", drive->firmware);
    if (drive->source[0])
        line(screen, x, y + 84, 1, MUTED, "Source %s", drive->source);
    if (drive->has_ntstatus)
        line(screen, x, y + 105, 1, MUTED, "NTSTATUS 0x%08" PRIX32, drive->ntstatus);
    if (drive->detail[0])
        line(screen, x, y + 126, 1, MUTED, "%s", drive->detail);
}

static void draw_progress(const Screen *screen, const DsView *view, int32_t y)
{
    const int32_t x = screen->left;
    const char *entries = view->audio_cd ? "tracks" : "files";
    if (!view->planned_bytes) {
        line(screen, x, y, 1, MUTED, "%" PRIu32 " %s", view->files, entries);
        return;
    }

    const uint64_t checked = view->read_bytes + view->unread_bytes;
    unsigned tenths = 1000;
    if (checked < view->planned_bytes) {
        tenths = (unsigned)((double)checked / (double)view->planned_bytes * 1000.0);
        if (tenths >= 1000)
            tenths = 999;
    }
    if (view->mode == DS_FULL && !view->audio_cd)
        line(screen, x, y, 1, INK, "Checked %u.%u%% | %" PRIu32 " files | Max %u MiB/read",
             tenths / 10, tenths % 10, view->files, (unsigned)(DS_BLOCK_SIZE / (1024 * 1024)));
    else
        line(screen, x, y, 1, INK, "Checked %u.%u%% | %" PRIu32 " %s", tenths / 10, tenths % 10, view->files, entries);
    char read[32], planned[32], unread_amount[32];
    format_bytes(read, sizeof read, view->read_bytes);
    format_bytes(planned, sizeof planned, view->planned_bytes);
    format_bytes(unread_amount, sizeof unread_amount, view->unread_bytes);

    const double percent = 100.0 * (double)view->unread_bytes / (double)view->planned_bytes;
    char unread_percent[16];
    if (view->unread_bytes && percent < 0.01)
        snprintf(unread_percent, sizeof unread_percent, "<0.01%%");
    else
        snprintf(unread_percent, sizeof unread_percent, "%.2f%%", percent);
    line(screen, x, y + 20, 1, MUTED, "Read %s/%s%sUnread %s (%s)",
         read, planned, screen->compact ? " " : " | ", unread_amount, unread_percent);
}

static void draw_spindle(const Screen *screen, const DsSpindleReport *spindle, bool audio_cd, int32_t y)
{
    const int32_t x = screen->left;
    const char *name = ds_spindle_profile_name(spindle->profile);
    const char *apply_label = audio_cd ? "Apply" : "Set";
    if (spindle->apply_attempted && spindle->restore_attempted) {
        const uint32_t color = spindle->start == DS_SPINDLE_START_APPLIED && spindle->restore_ok
            ? MUTED : tile_colors[DS_RED];
        line(screen, x, y, 1, color, "%s | %s 0x%08" PRIX32 " | Restore 0x%08" PRIX32,
             name, apply_label, spindle->apply_status, spindle->restore_status);
    } else if (spindle->restore_attempted) {
        line(screen, x, y, 1, spindle->restore_ok ? MUTED : tile_colors[DS_RED],
             "%s | Restore 0x%08" PRIX32, name, spindle->restore_status);
    } else if (spindle->apply_attempted) {
        line(screen, x, y, 1, spindle->start == DS_SPINDLE_START_APPLIED ? MUTED : tile_colors[DS_RED],
             "Requested %s | %s 0x%08" PRIX32, name, apply_label, spindle->apply_status);
    } else if (spindle->prior_restore_blocked) {
        line(screen, x, y, 1, tile_colors[DS_RED], "Prior drive restore failed | 0x%08" PRIX32,
             spindle->prior_restore_status);
    } else if (spindle->backend_busy) {
        line(screen, x, y, 1, tile_colors[DS_RED], "%s: drive identification still pending", name);
    } else if (spindle->backend_failed) {
        line(screen, x, y, 1, tile_colors[DS_RED], "%s | Drive open 0x%08" PRIX32,
             name, spindle->backend_status);
    } else if (!spindle->prepared) {
        line(screen, x, y, 1, MUTED, "Requested %s | Pending", name);
    } else if (spindle->start == DS_SPINDLE_START_AUTO) {
        line(screen, x, y, 1, MUTED, audio_cd ? "CD Auto" : "Drive profile Auto");
    } else {
        line(screen, x, y, 1, tile_colors[DS_RED], "Requested %s | Profile unavailable", name);
    }
}

static void draw(const Screen *screen, const DsView *view, const DiscDriveInfo *drive, bool drive_page)
{
    const int32_t x = screen->left, y = screen->top;
    const int32_t body = y + (screen->compact ? 24 : 43);
    const uint32_t scale = screen->compact ? 1 : 2;
    line(screen, x, y, scale, INK, APP_TITLE);
    const int32_t version_x = x + (int32_t)((sizeof APP_TITLE - 1) * XSDK_TEXT_CELL_WIDTH * scale) + 10;
    line(screen, version_x, y + (screen->compact ? 0 : 10), 1, MUTED, "v" DS_VERSION);
    draw_phase(screen, view, body);
    if (!drive_page && view->phase != DS_IDLE) {
        draw_progress(screen, view, body + 20);
        if (view->open_attempt)
            draw_path(screen, body + 60, MUTED, view->open_file);
        else
            draw_spindle(screen, &view->spindle, view->audio_cd, body + 60);
    }

    if (drive_page) {
        draw_drive(screen, drive);
    } else if (screen->graph) {
        draw_speed(screen, view);
        draw_detail(screen, view);
    } else {
        if (view->page_cells) {
            const uint32_t page_size = screen->columns * screen->rows;
            const int32_t status_y = screen->grid_y - (screen->page_status_x == x ? 40 : 20);
            line(screen, screen->page_status_x, status_y, 1, INK,
                 "Page %" PRIu32 "/%" PRIu32 " | Checked %" PRIu32 "/%" PRIu32 " | %s",
                 view->page_start / page_size + 1, (view->cells - 1) / page_size + 1,
                 view->page_checked, view->page_cells, screen->follow ? "Follow" : "Manual");
            const int32_t legend_y = screen->grid_y - XSDK_TEXT_CELL_HEIGHT;
            line(screen, x, legend_y, 1, tile_colors[DS_GREEN], LEGEND_MARK " First");
            line(screen, x + 90, legend_y, 1, tile_colors[DS_YELLOW], LEGEND_MARK " Recovered");
            line(screen, x + 220, legend_y, 1, tile_colors[DS_RED], LEGEND_MARK " Unread");
            line(screen, x + 330, legend_y, 1, tile_colors[DS_GRAY], LEGEND_MARK " Pending");
        }
        draw_map(screen, view);
        draw_detail(screen, view);
    }
    if (view->phase == DS_SPINDLE || view->phase == DS_INVENTORY ||
        view->phase == DS_READING || view->phase == DS_SAVING) {
        line(screen, x, screen->bottom - 31, 1, MUTED, "%s",
             screen->graph ? "B Cancel   RB Map" : "B Cancel   RB Speed   D-pad Select   LT/RT Page");
    } else {
        line(screen, x, screen->bottom - 44, 1, MUTED, "A Quick  X Full  Start Speed  Y Drive  B Exit");
        const char *profile = screen->audio_cd_present
            ? (screen->cd_profile == DS_SPINDLE_AUTO ? "CD Auto" : ds_spindle_profile_name(screen->cd_profile))
            : ds_spindle_profile_name(screen->dvd_profile);
        line(screen, x, screen->bottom - 23, 1, MUTED, "LB %s%s  RB %s  D-pad  LT/RT Page",
             screen->audio_cd_present ? "" : "DVD Profile ", profile, screen->graph ? "Map" : "Speed");
    }
}

static void move_selection(Screen *screen, const DsView *view, uint16_t pressed, bool back, bool ahead)
{
    int64_t selected = screen->selected;
    const uint32_t page = screen->columns * screen->rows;
    if (pressed & INPUT_GAMEPAD_DPAD_LEFT)
        --selected;
    if (pressed & INPUT_GAMEPAD_DPAD_RIGHT)
        ++selected;
    if (pressed & INPUT_GAMEPAD_DPAD_UP)
        selected -= screen->columns;
    if (pressed & INPUT_GAMEPAD_DPAD_DOWN)
        selected += screen->columns;
    if (back)
        selected -= page;
    if (ahead)
        selected += page;
    if (selected < 0 || !view->cells)
        selected = 0;
    else if (selected >= view->cells)
        selected = view->cells - 1;
    screen->selected = (uint32_t)selected;
}

static void run_screen(Screen screen)
{
    bool drive_page = false;
    uint64_t next_media_poll = 0;
    Pad held = { 0 };
    const uint32_t visible = screen.columns * screen.rows;
    for (;;) {
        DsView view;
        const uint64_t now_ms = ds_now_us() / 1000;
        DiscDriveInfo drive = disc_drive_poll(now_ms);
        const Pad pad = input();
        const uint16_t pressed = (uint16_t)(pad.buttons & ~held.buttons);
        const bool running = ds_session_running();
        if (pressed & (INPUT_GAMEPAD_B | INPUT_GAMEPAD_BACK)) {
            if (running)
                ds_session_cancel();
            else if (drive_page)
                drive_page = false;
            else
                break;
        }
        if (!running && drive.state != DISC_DRIVE_RUNNING && now_ms >= next_media_poll) {
            screen.audio_cd_present = optical_audio_cd_present();
            next_media_poll = now_ms + MEDIA_POLL_MS;
        }
        if (!running && (pressed & INPUT_GAMEPAD_Y)) {
            if (drive_page || drive.state == DISC_DRIVE_NOT_REQUESTED)
                (void)disc_drive_begin(now_ms);
            drive_page = true;
            drive = disc_drive_poll(now_ms);
        }
        if (!running && (pressed & INPUT_GAMEPAD_LEFT_SHOULDER)) {
            if (screen.audio_cd_present) {
                if (screen.cd_profile == DS_SPINDLE_AUTO)
                    screen.cd_profile = DS_SPINDLE_CD_PROFILE_1;
                else if (screen.cd_profile == DS_SPINDLE_CD_PROFILE_1)
                    screen.cd_profile = DS_SPINDLE_CD_PROFILE_2;
                else
                    screen.cd_profile = DS_SPINDLE_AUTO;
            } else {
                screen.dvd_profile = screen.dvd_profile == DS_SPINDLE_PROFILE_4 ? DS_SPINDLE_AUTO :
                    (DsSpindleProfile)(screen.dvd_profile + 1);
            }
        }
        const uint16_t start_buttons = INPUT_GAMEPAD_A | INPUT_GAMEPAD_X | INPUT_GAMEPAD_START;
        if (!running && drive.state != DISC_DRIVE_RUNNING && (pressed & start_buttons)) {
            const DsMode mode = pressed & INPUT_GAMEPAD_START ? DS_BENCHMARK :
                (pressed & INPUT_GAMEPAD_X ? DS_FULL : DS_QUICK);
            (void)ds_session_start(mode, &drive, screen.dvd_profile, screen.cd_profile);
            if (mode == DS_BENCHMARK)
                screen.graph = true;
            drive_page = false;
            screen.selected = 0;
            screen.follow = true;
        }
        if (pressed & INPUT_GAMEPAD_RIGHT_SHOULDER) {
            if (!drive_page)
                screen.graph = !screen.graph;
            drive_page = false;
        }
        const uint16_t arrows = INPUT_GAMEPAD_DPAD_LEFT | INPUT_GAMEPAD_DPAD_RIGHT |
                                INPUT_GAMEPAD_DPAD_UP | INPUT_GAMEPAD_DPAD_DOWN;
        const bool back = pad.left_trigger && !held.left_trigger;
        const bool ahead = pad.right_trigger && !held.right_trigger;
        const bool navigate = !drive_page && !screen.graph && ((pressed & arrows) || back || ahead);
        if (navigate)
            screen.follow = false;
        ds_session_view(&view, screen.selected, visible, screen.follow);
        screen.selected = view.selected;
        if (navigate) {
            move_selection(&screen, &view, pressed, back, ahead);
            if (screen.selected != view.selected)
                ds_session_view(&view, screen.selected, visible, false);
        }
        held = pad;
        uint32_t address;
        const NTSTATUS status = xsdk_present_begin(&address, 1000);
        if (!NT_SUCCESS(status)) {
            xsdk_log_write("display begin NTSTATUS 0x%08X", (unsigned)status);
            break;
        }
        // The resolve clears eDRAM after copying. Refresh it before drawing
        // because VdSwap may have used it since the last frame. Both resolves
        // target the same off-screen buffer and only the finished frame is queued.
        xsdk_gpu_set_target(screen.width, screen.height);
        xsdk_gpu_set_resolve_clears(true, false);
        xsdk_gpu_resolve(address, screen.width, screen.height, BACKGROUND);
        xsdk_gpu_set_target(screen.width, screen.height);
        draw(&screen, &view, &drive, drive_page);
        xsdk_gpu_set_resolve_clears(false, false);
        xsdk_gpu_resolve(address, screen.width, screen.height, BACKGROUND);
        xsdk_present_end();
    }
}

int main(void)
{
    xsdk_log_write(APP_TITLE " v" DS_VERSION " build " DS_BUILD_ID);
    ds_session_init();
    const NTSTATUS gpu = xsdk_gpu_open();
    if (NT_SUCCESS(gpu)) {
        uint32_t width = 0, height = 0;
        const NTSTATUS present = xsdk_present_open(XSDK_DISPLAY_720P, 2, 1, &width, &height);
        if (NT_SUCCESS(present)) {
            const NTSTATUS text = xsdk_text_open();
            if (NT_SUCCESS(text)) {
                Screen screen = make_screen(width, height);
                if (screen.rows && screen.columns)
                    run_screen(screen);
                xsdk_text_close();
            } else {
                xsdk_log_write("text open NTSTATUS 0x%08X", (unsigned)text);
            }
            xsdk_present_close();
        } else {
            xsdk_log_write("display open NTSTATUS 0x%08X", (unsigned)present);
        }
        xsdk_gpu_close();
    } else {
        xsdk_log_write("GPU open NTSTATUS 0x%08X", (unsigned)gpu);
    }
    if (ds_session_running())
        ds_session_cancel();
    ds_session_dispose();
    return 0;
}
