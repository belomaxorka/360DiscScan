#include "optical.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_toc.h"
#include "xsdk/kernel.h"
#include "xsdk/thread.h"

enum {
    NT_DEVICE_IO_CONTROL_FILE = 0xD9,
    XAM_LOADER_GET_MEDIA_INFO = 419,
    XAM_MEDIA_NONE = 0,
    XAM_MEDIA_CD_AUDIO = 7,
    IOCTL_SCSI_PASS_THROUGH_DIRECT = 0x0004D014,
    MMC_READ_TOC = 0x43,
    MMC_READ_CD = 0xBE,
    SCSI_DATA_IN = 1,
    REQUEST_TIMEOUT_SECONDS = 8,
    DMA_ALIGNMENT = 4096,
};

typedef NTSTATUS (*DeviceIoControl)(HANDLE file, HANDLE event, void *apc, void *context,
    IO_STATUS_BLOCK *io_status, uint32_t code, void *input, uint32_t input_size,
    void *output, uint32_t output_size);
typedef uint32_t (*GetMediaInfo)(void *media_details, void *title_details);

typedef struct {
    uint16_t length;
    uint8_t scsi_status, path, target, lun, cdb_length, data_in;
    uint32_t transfer_bytes, timeout_seconds;
    void *data;
    uint8_t cdb[16];
} ScsiRequest;

// The Xbox request differs from the desktop Windows layout.
_Static_assert(sizeof(ScsiRequest) == 36 && offsetof(ScsiRequest, data_in) == 7 &&
    offsetof(ScsiRequest, data) == 16 && offsetof(ScsiRequest, cdb) == 20,
    "Unexpected Xbox SCSI pass-through layout");

static bool media_type(unsigned *type)
{
    HANDLE module = 0;
    void *address = NULL;
    if (XexGetModuleHandle("xam.xex", &module) || !module ||
            XexGetProcedureAddress(module, XAM_LOADER_GET_MEDIA_INFO, &address) || !address)
        return false;
    uint32_t media_details[3] = {0}, title_details[5] = {0};
    if (((GetMediaInfo)address)(media_details, title_details) != 0)
        return false;
    *type = ((const uint8_t *)media_details)[3];
    return true;
}

bool optical_audio_cd_present(void)
{
    unsigned type;
    return media_type(&type) && type == XAM_MEDIA_CD_AUDIO;
}

uint32_t optical_audio_open(OpticalHandle *handle)
{
    static const char path[] = "\\Device\\CdRom0";
    const ANSI_STRING name = {sizeof path - 1, sizeof path, path};
    const OBJECT_ATTRIBUTES attributes = {0, &name, 0x40};
    IO_STATUS_BLOCK io_status = {0};
    *handle = 0;
    // The ioctl access mask requires both flags. The only commands below read from the drive.
    return (uint32_t)NtCreateFile(handle, (uint32_t)GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
        &attributes, &io_status, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT);
}

static OpticalRead read_mmc(OpticalHandle handle, const uint8_t cdb[12], void *buffer, uint32_t length)
{
    if (cdb[0] != MMC_READ_TOC && cdb[0] != MMC_READ_CD)
        return (OpticalRead){.status = (uint32_t)STATUS_INVALID_PARAMETER};
    HANDLE module = 0;
    void *address = NULL;
    if (XexGetModuleHandle("xboxkrnl.exe", &module) || !module ||
            XexGetProcedureAddress(module, NT_DEVICE_IO_CONTROL_FILE, &address) || !address)
        return (OpticalRead){.status = (uint32_t)STATUS_NOT_IMPLEMENTED};

    ScsiRequest request = {.length = sizeof request, .cdb_length = cdb[0] == MMC_READ_TOC ? 10 : 12,
        .data_in = SCSI_DATA_IN, .transfer_bytes = length, .timeout_seconds = REQUEST_TIMEOUT_SECONDS,
        .data = buffer};
    memcpy(request.cdb, cdb, 12);
    IO_STATUS_BLOCK io_status = {.status = STATUS_PENDING};
    NTSTATUS status = ((DeviceIoControl)address)(handle, 0, NULL, NULL, &io_status,
        IOCTL_SCSI_PASS_THROUGH_DIRECT, &request, sizeof request, &request, sizeof request);
    if (status == STATUS_PENDING) {
        NtWaitForSingleObjectEx(handle, 0, 0, NULL);
        while ((status = __atomic_load_n(&io_status.status, __ATOMIC_ACQUIRE)) == STATUS_PENDING)
            xsdk_thread_sleep(20);
    }

    uint32_t bytes = 0;
    if (status == STATUS_SUCCESS && request.scsi_status == 0 && request.transfer_bytes <= length)
        bytes = request.transfer_bytes;
    return (OpticalRead){.bytes = bytes, .status = (uint32_t)status,
        .media_changed = optical_status_media_removed((uint32_t)status)};
}

static OpticalRead read_toc(OpticalHandle handle, void *buffer, uint32_t bytes)
{
    const uint8_t cdb[12] = {MMC_READ_TOC, 2, 0, 0, 0, 0, 0, bytes >> 8, bytes};
    memset(buffer, 0, bytes);
    return read_mmc(handle, cdb, buffer, bytes);
}

OpticalRead optical_audio_read(OpticalHandle handle, uint32_t first_lba, uint32_t sectors, void *aligned_buffer)
{
    if (!sectors || sectors > OPTICAL_AUDIO_REQUEST_SECTORS || !aligned_buffer ||
            ((uintptr_t)aligned_buffer & (DMA_ALIGNMENT - 1)) || first_lba > UINT32_MAX - (sectors - 1))
        return (OpticalRead){.status = (uint32_t)STATUS_INVALID_PARAMETER};
    const uint8_t cdb[12] = {MMC_READ_CD, 4, first_lba >> 24, first_lba >> 16, first_lba >> 8, first_lba,
        0, 0, sectors, 0x10};
    const uint32_t bytes = sectors * OPTICAL_AUDIO_SECTOR_BYTES;
    OpticalRead read = read_mmc(handle, cdb, aligned_buffer, bytes);
    unsigned type;
    if (!read.media_changed && read.bytes != bytes && media_type(&type) && type == XAM_MEDIA_NONE)
        read.media_changed = true;
    return read;
}

static void inventory_error(OpticalInventory *inventory, const char *reason, OpticalRead read)
{
    inventory->errors = 1;
    inventory->error = reason;
    inventory->status = read.status;
    inventory->has_status = read.status != STATUS_SUCCESS;
    inventory->media_changed = read.media_changed || optical_status_media_removed(read.status);
    memcpy(inventory->error_path, "Audio CD", sizeof "Audio CD");
}

OpticalInventory optical_audio_inventory(bool (*should_cancel)(void *), void *context)
{
    OpticalInventory inventory = {.audio_cd = true};
    if (should_cancel && should_cancel(context)) {
        inventory.cancelled = true;
        return inventory;
    }
    OpticalHandle handle;
    const uint32_t opened = optical_audio_open(&handle);
    if (opened != STATUS_SUCCESS) {
        inventory_error(&inventory, "open_audio_device", (OpticalRead){.status = opened});
        return inventory;
    }

    uint8_t *buffer = MmAllocatePhysicalMemoryEx(0, DMA_ALIGNMENT, PAGE_READWRITE, 0, UINT32_MAX, DMA_ALIGNMENT);
    if (!buffer) {
        inventory_error(&inventory, "out_of_memory", (OpticalRead){.status = (uint32_t)STATUS_NO_MEMORY});
        optical_close(handle);
        return inventory;
    }

    CdToc toc = {0};
    // The native driver reports an overrun when the allocation exceeds the disc's actual TOC.
    const OpticalRead header = read_toc(handle, buffer, 4);
    const size_t length = header.bytes == 4 ? cd_toc_length(buffer) : 0;
    if (should_cancel && should_cancel(context)) {
        inventory.cancelled = true;
    } else if (!length) {
        inventory_error(&inventory, "read_audio_toc_header", header);
    } else {
        const OpticalRead read = read_toc(handle, buffer, (uint32_t)length);
        if (should_cancel && should_cancel(context))
            inventory.cancelled = true;
        else if (read.bytes != length || !cd_toc_parse(&toc, buffer, length))
            inventory_error(&inventory, "read_audio_toc", read);
    }
    MmFreePhysicalMemory(0, buffer);
    optical_close(handle);
    if (inventory.cancelled || inventory.errors)
        return inventory;

    inventory.files = calloc(toc.count, sizeof(*inventory.files));
    if (!inventory.files) {
        inventory_error(&inventory, "out_of_memory", (OpticalRead){.status = (uint32_t)STATUS_NO_MEMORY});
        return inventory;
    }
    for (size_t i = 0; i < toc.count; ++i) {
        const CdTrack *track = &toc.tracks[i];
        if (!track->audio)
            continue;
        char path[sizeof "Audio CD Track 255"];
        snprintf(path, sizeof path, "Audio CD Track %02u", (unsigned)track->number);
        char *name = malloc(strlen(path) + 1);
        if (!name) {
            inventory_error(&inventory, "out_of_memory", (OpticalRead){.status = (uint32_t)STATUS_NO_MEMORY});
            break;
        }
        strcpy(name, path);
        const uint64_t bytes = (uint64_t)(track->end_sector - track->first_sector) * OPTICAL_AUDIO_SECTOR_BYTES;
        inventory.files[inventory.count++] = (OpticalFile){.path = name, .size = bytes,
            .audio_lba = track->first_sector};
        inventory.total_bytes += bytes;
    }
    inventory.complete = !inventory.errors;
    return inventory;
}
