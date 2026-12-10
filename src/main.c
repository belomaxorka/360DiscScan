#include "session.h"
#include "xsdk/gpu.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include "xsdk/text.h"
#include "xsdk/thread.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifndef DS_BUILD_ID
#define DS_BUILD_ID "local"
#endif

#define INK UINT32_C(0xffe6edf3)
#define MUTED UINT32_C(0xff9aabc0)
#define ACCENT UINT32_C(0xff63c5ef)
#define BACKGROUND UINT32_C(0xff101923)
#define BLOCK "█"

static const uint32_t tile_colors[] = { 0xff627182, 0xff68da8f, 0xffffce66, 0xffff6875 };

typedef struct {
    uint32_t width, height, columns, rows, selected;
    int32_t left, right, top, bottom, grid_y, detail_y, page_status_x;
    DsSpindleProfile spindle_profile;
    bool graph, compact, follow;
} Screen;

typedef struct {
    uint16_t buttons;
    bool left_trigger, right_trigger;
} Pad;

typedef enum { AUTO_NONE, AUTO_QUICK, AUTO_FULL, AUTO_CANCEL, AUTO_BENCHMARK } AutoTest;

static Screen make_screen(uint32_t width, uint32_t height)
{
    const bool compact = height < 600;
    Screen screen = {
        .width = width, .height = height, .compact = compact, .follow = true, .spindle_profile = DS_SPINDLE_AUTO,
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
        screen.rows = (uint32_t)(screen.detail_y - screen.grid_y) / 24;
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
        return "Cancel requested. Waiting for the current DVD request.";
    switch (view->phase) {
    case DS_IDLE: return "Ready";
    case DS_SPINDLE: return "Preparing the requested drive profile";
    case DS_INVENTORY: return "Listing Dvd:\\ and checking the disc header";
    case DS_READING:
        if (view->mode == DS_BENCHMARK)
            return "Measuring DVD throughput";
        return view->mode == DS_QUICK ? "Reading sample ranges" : "Scanning accessible files";
    case DS_SAVING: return "Saving reports";
    case DS_FINISHED:
        switch (view->outcome) {
        case DS_COMPLETE: return "Pass completed";
        case DS_CANCELLED: return "Cancelled";
        case DS_MEDIA_REMOVED: return "Disc removed, changed or absent";
        case DS_INCOMPLETE_INVENTORY: return "File listing incomplete. See summary.json.";
        case DS_NO_FILES: return "No readable file ranges found";
        case DS_RESOURCE_ERROR: return "Could not start or allocate the scan";
        case DS_REPORT_ERROR: return "Could not save report";
        case DS_SPINDLE_ERROR: return "Drive profile command failed. See summary.json.";
        case DS_RUNNING: break;
        }
        break;
    }
    return "";
}

static void draw_map(const Screen *screen, const DsView *view)
{
    if (!view->page_cells)
        return;
    const uint32_t count = view->page_cells;
    for (uint32_t row = 0; row * screen->columns < count; ++row) {
        const uint32_t begin = row * screen->columns;
        const uint32_t cells = count - begin < screen->columns ? count - begin : screen->columns;
        const int32_t y = screen->grid_y + (int32_t)row * 24;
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
                   screen->grid_y + (int32_t)(position / screen->columns) * 24, 1, INK, "<");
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
    line(screen, screen->left, screen->grid_y, 1, MUTED, "Peak %.2f MiB/s", (double)peak / 1048576);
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

static void draw_detail(const Screen *screen, const DsView *view)
{
    const int32_t x = screen->left, y = screen->detail_y;
    if (screen->graph) {
        const double elapsed = (double)view->elapsed_us / 1e6;
        const double average = elapsed > 0 ? (double)view->read_bytes / elapsed / 1048576 : 0;
        line(screen, x, y, 1, INK, "Latest %.2f MiB/s   Average %.2f MiB/s", (double)view->recent_bps / 1048576, average);
        line(screen, x, y + 20, 1, MUTED, "Unique bytes per elapsed second");
    } else if (view->cells) {
        const char *path = view->file;
        const size_t columns = (size_t)(screen->right - screen->left) / XSDK_TEXT_CELL_WIDTH;
        if (strlen(path) > columns && columns > 3) {
            path += strlen(path) - columns + 3;
            while (((unsigned char)*path & 0xc0) == 0x80)
                ++path;
            line(screen, x, y, 1, INK, "...%s", path);
        } else {
            line(screen, x, y, 1, INK, "%s", path);
        }
        const DsBlockResult *result = &view->tile.result;
        line(screen, x, y + 20, 1, MUTED, "#%" PRIu32 "  Offset %" PRIu64 "  Length %" PRIu32,
             view->selected + 1, view->tile.offset, view->tile.length);
        if (view->tile.open_failed)
            line(screen, x, y + 40, 1, tile_colors[DS_RED], "Open NTSTATUS 0x%08" PRIX32, view->tile.open_status);
        else if (result->attempts) {
            const uint32_t status = result->had_failure ? result->first_failure_status : result->last_status;
            line(screen, x, y + 40, 1, MUTED, "Calls %" PRIu32 " | %" PRIu64 "ms | %s0x%08" PRIX32, result->attempts,
                 result->latency_us / 1000, result->had_failure ? "First " : "", status);
        }
    }
    if (view->report_errno)
        line(screen, x, y + 60, 1, tile_colors[DS_RED], "Report error %d", view->report_errno);
    else if (view->worker_status)
        line(screen, x, y + 60, 1, tile_colors[DS_RED], "Worker NTSTATUS 0x%08" PRIX32, view->worker_status);
    else if (view->report_path[0])
        line(screen, x, y + 60, 1, MUTED, "%s", view->report_path);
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
    if (!view->planned_bytes) {
        line(screen, x, y, 1, MUTED, "%" PRIu32 " files", view->files);
        return;
    }

    const uint64_t checked = view->read_bytes + view->unread_bytes;
    unsigned tenths = 1000;
    if (checked < view->planned_bytes) {
        tenths = (unsigned)((double)checked / (double)view->planned_bytes * 1000.0);
        if (tenths >= 1000)
            tenths = 999;
    }
    if (view->mode == DS_FULL)
        line(screen, x, y, 1, INK, "Checked %u.%u%% | %" PRIu32 " files | Max %u MiB/read",
             tenths / 10, tenths % 10, view->files, (unsigned)(DS_BLOCK_SIZE / (1024 * 1024)));
    else
        line(screen, x, y, 1, INK, "Checked %u.%u%% | %" PRIu32 " files", tenths / 10, tenths % 10, view->files);
    line(screen, x, y + 20, 1, MUTED, "Read %.1f / %.1f MiB | Unread %.1f MiB",
         (double)view->read_bytes / 1048576, (double)view->planned_bytes / 1048576, (double)view->unread_bytes / 1048576);
}

static void draw_spindle(const Screen *screen, const DsSpindleReport *spindle, int32_t y)
{
    const int32_t x = screen->left;
    const char *name = ds_spindle_profile_name(spindle->profile);
    if (spindle->apply_attempted && spindle->restore_attempted) {
        const uint32_t color = spindle->start == DS_SPINDLE_START_APPLIED && spindle->restore_ok
            ? MUTED : tile_colors[DS_RED];
        line(screen, x, y, 1, color, "%s | Set 0x%08" PRIX32 " | Restore 0x%08" PRIX32,
             name, spindle->apply_status, spindle->restore_status);
    } else if (spindle->restore_attempted) {
        line(screen, x, y, 1, spindle->restore_ok ? MUTED : tile_colors[DS_RED],
             "%s | Restore 0x%08" PRIX32, name, spindle->restore_status);
    } else if (spindle->apply_attempted) {
        line(screen, x, y, 1, spindle->start == DS_SPINDLE_START_APPLIED ? MUTED : tile_colors[DS_RED],
             "Requested %s | Set 0x%08" PRIX32, name, spindle->apply_status);
    } else if (spindle->backend_busy) {
        line(screen, x, y, 1, tile_colors[DS_RED], "%s: drive identification still pending", name);
    } else if (spindle->backend_failed) {
        line(screen, x, y, 1, tile_colors[DS_RED], "%s | Drive open 0x%08" PRIX32,
             name, spindle->backend_status);
    } else if (!spindle->prepared) {
        line(screen, x, y, 1, MUTED, "Requested %s | Pending", name);
    } else if (spindle->start == DS_SPINDLE_START_AUTO) {
        line(screen, x, y, 1, MUTED, "Drive profile Auto");
    } else {
        line(screen, x, y, 1, tile_colors[DS_RED], "Requested %s | Profile unavailable", name);
    }
}

static void draw(const Screen *screen, const DsView *view, const DiscDriveInfo *drive, bool drive_page)
{
    const int32_t x = screen->left, y = screen->top;
    const int32_t body = y + (screen->compact ? 24 : 43);
    line(screen, x, y, screen->compact ? 1 : 2, INK, "DiscScan");
    line(screen, x, body, 1, ACCENT, "%s", phase_name(view));
    if (!drive_page && view->phase != DS_IDLE) {
        draw_progress(screen, view, body + 20);
        draw_spindle(screen, &view->spindle, body + 60);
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
            line(screen, x, screen->grid_y - 20, 1, tile_colors[DS_GREEN], BLOCK " First");
            line(screen, x + 90, screen->grid_y - 20, 1, tile_colors[DS_YELLOW], BLOCK " Recovered");
            line(screen, x + 220, screen->grid_y - 20, 1, tile_colors[DS_RED], BLOCK " Unread");
            line(screen, x + 330, screen->grid_y - 20, 1, tile_colors[DS_GRAY], BLOCK " Pending");
        }
        draw_map(screen, view);
        draw_detail(screen, view);
    }
    if (view->phase == DS_SPINDLE || view->phase == DS_INVENTORY ||
        view->phase == DS_READING || view->phase == DS_SAVING) {
        line(screen, x, screen->bottom - 31, 1, MUTED, "%s",
             screen->graph ? "B Cancel   RB Map" : "B Cancel   RB Speed   D-pad Select   LT/RT Page");
    } else {
        line(screen, x, screen->bottom - 44, 1, MUTED, "A Quick  X Full  Start Compare  Y Drive  B Exit");
        line(screen, x, screen->bottom - 23, 1, MUTED, "LB Profile %s  RB %s  D-pad  LT/RT Page",
             ds_spindle_profile_name(screen->spindle_profile), screen->graph ? "Map" : "Speed");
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

static void check_auto_cancel(AutoTest test, const DsView *view)
{
    if (test == AUTO_CANCEL && view->phase == DS_READING && view->elapsed_us >= UINT64_C(5000000))
        ds_session_cancel();
}

static void run_screen(Screen screen, AutoTest test)
{
    bool drive_page = false;
    screen.graph = test == AUTO_BENCHMARK;
    Pad held = { 0 };
    const uint32_t visible = screen.columns * screen.rows;
    for (;;) {
        DsView view;
        const uint64_t now_ms = ds_now_us() / 1000;
        DiscDriveInfo drive = disc_drive_poll(now_ms);
        const Pad pad = input();
        const uint16_t pressed = (uint16_t)(pad.buttons & ~held.buttons);
        const bool running = ds_session_running();
        if (!running && test != AUTO_NONE)
            break;
        if (pressed & (INPUT_GAMEPAD_B | INPUT_GAMEPAD_BACK)) {
            if (running)
                ds_session_cancel();
            else if (drive_page)
                drive_page = false;
            else
                break;
        }
        if (!running && (pressed & INPUT_GAMEPAD_Y)) {
            if (drive_page || drive.state == DISC_DRIVE_NOT_REQUESTED)
                (void)disc_drive_begin(now_ms);
            drive_page = true;
            drive = disc_drive_poll(now_ms);
        }
        if (!running && (pressed & INPUT_GAMEPAD_LEFT_SHOULDER)) {
            screen.spindle_profile = screen.spindle_profile == DS_SPINDLE_PROFILE_4 ? DS_SPINDLE_AUTO :
                (DsSpindleProfile)(screen.spindle_profile + 1);
        }
        const uint16_t start_buttons = INPUT_GAMEPAD_A | INPUT_GAMEPAD_X | INPUT_GAMEPAD_START;
        if (!running && drive.state != DISC_DRIVE_RUNNING && (pressed & start_buttons)) {
            const DsMode mode = pressed & INPUT_GAMEPAD_START ? DS_BENCHMARK :
                (pressed & INPUT_GAMEPAD_X ? DS_FULL : DS_QUICK);
            const DsSpindleProfile profile = mode == DS_BENCHMARK && screen.spindle_profile == DS_SPINDLE_AUTO
                ? DS_SPINDLE_PROFILE_4 : screen.spindle_profile;
            (void)ds_session_start(mode, &drive, profile);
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
        check_auto_cancel(test, &view);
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

static AutoTest automatic_test(void)
{
    if (unlink("game:/smoke.once") == 0)
        return AUTO_QUICK;
    if (unlink("game:/full.once") == 0)
        return AUTO_FULL;
    if (unlink("game:/cancel.once") == 0)
        return AUTO_CANCEL;
    if (unlink("game:/bench.once") == 0)
        return AUTO_BENCHMARK;
    return AUTO_NONE;
}

static void start_automatic_test(AutoTest test)
{
    DiscDriveInfo drive = { 0 };
    if (test == AUTO_FULL) {
        (void)disc_drive_begin(ds_now_us() / 1000);
        drive = disc_drive_poll(ds_now_us() / 1000);
        while (drive.state == DISC_DRIVE_RUNNING) {
            xsdk_thread_sleep(33);
            drive = disc_drive_poll(ds_now_us() / 1000);
        }
    }
    const DsMode mode = test == AUTO_BENCHMARK ? DS_BENCHMARK : (test == AUTO_QUICK ? DS_QUICK : DS_FULL);
    const DsSpindleProfile profile = test == AUTO_BENCHMARK || test == AUTO_CANCEL
        ? DS_SPINDLE_PROFILE_4 : DS_SPINDLE_AUTO;
    (void)ds_session_start(mode, &drive, profile);
}

int main(void)
{
    xsdk_log_write("DiscScan build " DS_BUILD_ID);
    ds_session_init();
    const AutoTest test = automatic_test();
    if (test != AUTO_NONE)
        start_automatic_test(test);
    const NTSTATUS gpu = xsdk_gpu_open();
    if (NT_SUCCESS(gpu)) {
        uint32_t width = 0, height = 0;
        const NTSTATUS present = xsdk_present_open(XSDK_DISPLAY_720P, 2, 1, &width, &height);
        if (NT_SUCCESS(present)) {
            const NTSTATUS text = xsdk_text_open();
            if (NT_SUCCESS(text)) {
                Screen screen = make_screen(width, height);
                if (screen.rows && screen.columns)
                    run_screen(screen, test);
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
    if (test == AUTO_NONE && ds_session_running())
        ds_session_cancel();
    while (test == AUTO_CANCEL && ds_session_running()) {
        DsView view;
        ds_session_view(&view, 0, 0, false);
        check_auto_cancel(test, &view);
        xsdk_thread_sleep(33);
    }
    ds_session_dispose();
    return 0;
}
