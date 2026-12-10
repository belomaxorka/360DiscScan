#include "drive.h"

#include <stdio.h>
#include <string.h>

#include "xsdk/kernel.h"
#include "xsdk/thread.h"

// Adapted from the read-only request in 360Health src/dvd.c and dvd_parse.c.
enum {
    IDENTIFY_PACKET_DEVICE = 0xA1,
    IOCTL_IDE_PASS_THROUGH = 0x0004D028,
    NT_DEVICE_IO_CONTROL_FILE = 0x0D9,
    CASE_INSENSITIVE = 0x40,
    IDENTIFY_BYTES = 512,
    DMA_BYTES = 4096,
    IDENTIFY_TIMEOUT_MS = 12000,
};

typedef struct {
    uint8_t features, sector_count, sector_number, cylinder_low, cylinder_high;
    uint8_t drive_head, command, host_sends_data;
    uint32_t data_bytes;
    void *data;
} IdentifyRequest;

_Static_assert(sizeof(IdentifyRequest) == 16, "Xbox IDE pass-through request layout");

typedef NTSTATUS (*DeviceIoControl)(HANDLE file, HANDLE event, void *apc, void *context,
    IO_STATUS_BLOCK *io_status, uint32_t code, void *input, uint32_t input_size,
    void *output, uint32_t output_size);

static const char device_path[] = "\\Device\\CdRom0";
static const ANSI_STRING device_name = {sizeof device_path - 1, sizeof device_path, device_path};
static const OBJECT_ATTRIBUTES device_attributes = {0, &device_name, CASE_INSENSITIVE};

static DiscDriveInfo visible = {.source = "ATA IDENTIFY PACKET DEVICE"};
static DiscDriveInfo worker_result;
static uint32_t worker_done;
static uint32_t worker_timed_out;
static HANDLE worker_thread;
static uint64_t started_ms;

static void ata_string(const uint8_t *sector, size_t word, size_t width, char *out)
{
    size_t written = 0;
    for (size_t byte = 0; byte < width; ++byte) {
        uint8_t value = sector[word * 2 + (byte ^ 1u)];
        if (value == 0)
            break;
        if (value == ' ' && written == 0)
            continue;
        out[written++] = value >= 0x20 && value <= 0x7E ? (char)value : '?';
    }
    while (written && out[written - 1] == ' ')
        --written;
    out[written] = '\0';
}

static NTSTATUS open_device(uint32_t access, HANDLE *file)
{
    IO_STATUS_BLOCK io_status = {0};
    return NtCreateFile(file, access | SYNCHRONIZE, &device_attributes, &io_status, NULL, 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT);
}

static void failure(DiscDriveInfo *info, const char *detail, NTSTATUS status)
{
    info->state = DISC_DRIVE_UNAVAILABLE;
    info->has_ntstatus = true;
    info->ntstatus = (uint32_t)status;
    snprintf(info->detail, sizeof info->detail, "%s", detail);
}

static bool identify(DiscDriveInfo *info, uint8_t *sector, DeviceIoControl control,
    HANDLE file, uint32_t device)
{
    snprintf(info->source, sizeof info->source, "ATA 0xA1 via %s", device ? "device object" : "handle");
    memset(sector, 0, IDENTIFY_BYTES);
    IdentifyRequest request = {
        .sector_count = 1,
        .drive_head = 0xA0,
        .command = IDENTIFY_PACKET_DEVICE,
        .data_bytes = IDENTIFY_BYTES,
        .data = sector,
    };
    if (!disc_drive_command_allowed(request.command) || request.host_sends_data) {
        failure(info, "Read-only IDENTIFY request rejected", STATUS_INVALID_PARAMETER);
        return false;
    }

    NTSTATUS status;
    if (device) {
        uint32_t returned = 0;
        status = IoSynchronousDeviceIoControlRequest(IOCTL_IDE_PASS_THROUGH, device, &request,
            sizeof request, &request, sizeof request, &returned);
    } else {
        IO_STATUS_BLOCK io_status = {.status = STATUS_PENDING};
        status = control(file, 0, NULL, NULL, &io_status, IOCTL_IDE_PASS_THROUGH,
            &request, sizeof request, &request, sizeof request);
        if (status == STATUS_PENDING) {
            // The synchronous handle remains live and the request retains its DMA
            // memory until the issuing thread receives completion.
            NtWaitForSingleObjectEx(file, 0, 0, NULL);
            while ((status = __atomic_load_n(&io_status.status, __ATOMIC_ACQUIRE)) == STATUS_PENDING)
                xsdk_thread_sleep(20);
        }
    }
    if (!NT_SUCCESS(status) || status == STATUS_PENDING) {
        failure(info, "IDENTIFY PACKET DEVICE failed", status);
        return false;
    }

    info->has_ntstatus = true;
    info->ntstatus = (uint32_t)status;
    info->has_ata_status = request.command != IDENTIFY_PACKET_DEVICE;
    info->ata_status = request.command;
    info->ata_error = request.features;
    char model[sizeof info->model];
    ata_string(sector, 27, sizeof model - 1, model);
    if ((sector[1] >> 6) != 2 || !model[0] || strchr(model, '?')) {
        failure(info, "IDENTIFY response had no valid ATAPI model", status);
        return false;
    }
    snprintf(info->model, sizeof info->model, "%s", model);
    ata_string(sector, 23, sizeof info->firmware - 1, info->firmware);
    if (strchr(info->firmware, '?'))
        info->firmware[0] = '\0';
    info->state = DISC_DRIVE_OK;
    info->detail[0] = '\0';
    return true;
}

static uint32_t identify_worker(void *context)
{
    (void)context;
    DiscDriveInfo info = {.source = "ATA IDENTIFY PACKET DEVICE"};
    uint8_t *sector = MmAllocatePhysicalMemoryEx(0, DMA_BYTES, PAGE_READWRITE, 0, UINT32_MAX, DMA_BYTES);
    if (!sector) {
        info.state = DISC_DRIVE_UNAVAILABLE;
        snprintf(info.detail, sizeof info.detail, "Physical buffer allocation failed");
    } else {
        HANDLE module = 0;
        void *address = NULL;
        HANDLE file = 0;
        bool success = false;
        if (XexGetModuleHandle("xboxkrnl.exe", &module) == 0 && module &&
            NT_SUCCESS(XexGetProcedureAddress(module, NT_DEVICE_IO_CONTROL_FILE, &address)) && address) {
            // The pass-through IOCTL requires read/write handle access. Its sole
            // permitted operation transfers data from the device to this buffer.
            NTSTATUS status = open_device((uint32_t)GENERIC_READ | GENERIC_WRITE, &file);
            if (!NT_SUCCESS(status))
                status = open_device((uint32_t)GENERIC_READ, &file);
            if (NT_SUCCESS(status)) {
                if (!__atomic_load_n(&worker_timed_out, __ATOMIC_ACQUIRE))
                    success = identify(&info, sector, (DeviceIoControl)address, file, 0);
                NtClose(file);
            } else {
                failure(&info, "DVD device open failed", status);
            }
        } else {
            failure(&info, "NtDeviceIoControlFile export unavailable", STATUS_NOT_IMPLEMENTED);
        }

        if (!success && !__atomic_load_n(&worker_timed_out, __ATOMIC_ACQUIRE)) {
            uint32_t device = 0;
            const NTSTATUS status = ObReferenceObjectByName(&device_name, 0, IoDeviceObjectType, NULL, &device);
            if (NT_SUCCESS(status) && device) {
                if (!__atomic_load_n(&worker_timed_out, __ATOMIC_ACQUIRE)) {
                    DiscDriveInfo fallback = {0};
                    identify(&fallback, sector, NULL, 0, device);
                    info = fallback;
                }
                ObDereferenceObject(device);
            }
        }
        MmFreePhysicalMemory(0, sector);
    }
    worker_result = info;
    __atomic_store_n(&worker_done, 1, __ATOMIC_RELEASE);
    return 0;
}

bool disc_drive_begin(uint64_t now_ms)
{
    disc_drive_poll(now_ms);
    if (worker_thread)
        return false;

    started_ms = now_ms;
    visible = (DiscDriveInfo){.state = DISC_DRIVE_RUNNING, .source = "ATA IDENTIFY PACKET DEVICE"};
    __atomic_store_n(&worker_done, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&worker_timed_out, 0, __ATOMIC_RELAXED);
    const NTSTATUS status = xsdk_thread_create(&worker_thread, 0, identify_worker, NULL);
    if (!NT_SUCCESS(status)) {
        worker_thread = 0;
        failure(&visible, "Could not start the IDENTIFY worker", status);
        return false;
    }
    return true;
}

DiscDriveInfo disc_drive_poll(uint64_t now_ms)
{
    if (worker_thread && __atomic_load_n(&worker_done, __ATOMIC_ACQUIRE)) {
        if (visible.state == DISC_DRIVE_RUNNING)
            visible = worker_result;
        NtClose(worker_thread);
        worker_thread = 0;
    } else if (worker_thread && visible.state == DISC_DRIVE_RUNNING && now_ms - started_ms >= IDENTIFY_TIMEOUT_MS) {
        __atomic_store_n(&worker_timed_out, 1, __ATOMIC_RELEASE);
        visible.state = DISC_DRIVE_TIMEOUT;
        snprintf(visible.detail, sizeof visible.detail, "No answer within %d ms", IDENTIFY_TIMEOUT_MS);
    }
    return visible;
}

bool disc_drive_busy(void)
{
    return worker_thread && !__atomic_load_n(&worker_done, __ATOMIC_ACQUIRE);
}

const char *disc_drive_state_name(DiscDriveState state)
{
    switch (state) {
    case DISC_DRIVE_NOT_REQUESTED: return "not_requested";
    case DISC_DRIVE_RUNNING: return "running";
    case DISC_DRIVE_OK: return "ok";
    case DISC_DRIVE_UNAVAILABLE: return "unavailable";
    case DISC_DRIVE_TIMEOUT: return "timeout";
    }
    return "unknown";
}
