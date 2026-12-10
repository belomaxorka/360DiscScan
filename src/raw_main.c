#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/thread.h"

#ifndef DS_BUILD_ID
#define DS_BUILD_ID "local"
#endif

enum {
    SECTOR_BYTES = 2048,
    ROOT_MAX_BYTES = 256 * 1024,
    NODE_LIMIT = 1024,
    NODE_HEADER_BYTES = 14,
    DMA_ALIGNMENT = 4096,
    SAMPLE_COUNT = 3,
};

// XDVDFS descriptor location is relative to the game volume. These are only
// aligned byte-offset candidates from Xenia's disc image reader, not media LBAs.
static const uint32_t candidate_origins[] = {0, 0x02080000, 0x0FD90000};
static const char volume_magic[] = "MICROSOFT*XBOX*MEDIA";
static const char xex_name[] = "default.xex";
static const char device_path[] = "\\Device\\CdRom0";
static const char mounted_xex[] = "\\Device\\CdRom0\\default.xex";

typedef struct {
    FILE *report;
    HANDLE device;
    uint8_t *sector;
    uint8_t *file_sample;
    uint64_t descriptor_offset;
    uint64_t root_last_sector_offset;
    uint64_t matched_offsets[SAMPLE_COUNT];
} RawProbe;

typedef struct {
    uint64_t extent;
    uint32_t sector_bytes;
} RawVolume;

static uint16_t le16(const uint8_t *bytes)
{
    return (uint16_t)(bytes[0] | ((uint16_t)bytes[1] << 8));
}

static uint32_t le32(const uint8_t *bytes)
{
    return (uint32_t)le16(bytes) | ((uint32_t)le16(bytes + 2) << 16);
}

static NTSTATUS open_read(const char *path, HANDLE *file)
{
    const uint16_t size = (uint16_t)strlen(path);
    const ANSI_STRING name = {size, (uint16_t)(size + 1), path};
    const OBJECT_ATTRIBUTES attributes = {0, &name, 0x40};
    IO_STATUS_BLOCK io_status = {0};
    return NtCreateFile(file, (uint32_t)GENERIC_READ | SYNCHRONIZE, &attributes, &io_status, NULL, 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT);
}

static bool read_sample(FILE *report, HANDLE file, uint64_t offset, uint8_t *bytes, const char *label)
{
    fprintf(report, "%s byte_offset=%" PRIu64 " requested=%u\n", label, offset, SECTOR_BYTES);
    fflush(report);
    IO_STATUS_BLOCK io_status = {.status = STATUS_PENDING};
    NTSTATUS status = NtReadFile(file, 0, NULL, NULL, &io_status, bytes, SECTOR_BYTES, &offset);
    if (status == STATUS_PENDING) {
        NtWaitForSingleObjectEx(file, 0, 0, NULL);
        while ((status = __atomic_load_n(&io_status.status, __ATOMIC_ACQUIRE)) == STATUS_PENDING)
            xsdk_thread_sleep(20);
    }
    fprintf(report, "%s status=0x%08" PRIX32 " returned=%" PRIu32 "\n", label, (uint32_t)status,
        io_status.information);
    fflush(report);
    return NT_SUCCESS(status) && io_status.information == SECTOR_BYTES;
}

static bool is_default_xex(const uint8_t *name, uint8_t length)
{
    if (length != sizeof xex_name - 1)
        return false;
    for (size_t i = 0; i < length; ++i) {
        uint8_t character = name[i];
        if (character >= 'A' && character <= 'Z')
            character += 'a' - 'A';
        if (character != (uint8_t)xex_name[i])
            return false;
    }
    return true;
}

static bool find_default_xex(const uint8_t *root, uint32_t size, uint32_t *sector, uint32_t *file_size)
{
    uint8_t visited[(UINT16_MAX + 1) / 8] = {0};
    uint16_t pending[256] = {0};
    size_t count = 1;
    for (uint32_t node = 0; node < NODE_LIMIT && count; ++node) {
        const uint16_t index = pending[--count];
        const uint32_t position = (uint32_t)index * 4;
        const uint8_t bit = (uint8_t)(1u << (index % 8));
        if ((visited[index / 8] & bit) || position > size || size - position < NODE_HEADER_BYTES)
            return false;
        visited[index / 8] |= bit;

        const uint8_t *entry = root + position;
        const uint8_t name_size = entry[13];
        if (!name_size || name_size > size - position - NODE_HEADER_BYTES)
            return false;
        if (!(entry[12] & FILE_ATTRIBUTE_DIRECTORY) && is_default_xex(entry + NODE_HEADER_BYTES, name_size)) {
            *sector = le32(entry + 4);
            *file_size = le32(entry + 8);
            return true;
        }
        for (size_t child_offset = 0; child_offset < 4; child_offset += 2) {
            const uint16_t child = le16(entry + child_offset);
            if (child) {
                if (count == sizeof pending / sizeof pending[0])
                    return false;
                pending[count++] = child;
            }
        }
    }
    return false;
}

static bool compare_mounted(RawProbe *probe, uint64_t xex_offset, uint32_t xex_size)
{
    HANDLE mounted = 0;
    const NTSTATUS open_status = open_read(mounted_xex, &mounted);
    fprintf(probe->report, "mounted_file=Dvd:\\default.xex open_status=0x%08" PRIX32 "\n", (uint32_t)open_status);
    if (!NT_SUCCESS(open_status))
        return false;

    FILE_NETWORK_OPEN_INFORMATION info = {0};
    IO_STATUS_BLOCK io_status = {0};
    const NTSTATUS size_status = NtQueryInformationFile(mounted, &io_status, &info, sizeof info,
        FILE_NETWORK_OPEN_INFORMATION_CLASS);
    fprintf(probe->report, "mounted_file_size_status=0x%08" PRIX32 " mounted_size=%" PRIu64 " directory_size=%" PRIu32 "\n",
        (uint32_t)size_status, info.end_of_file, xex_size);
    const uint32_t sectors = xex_size / SECTOR_BYTES;
    bool match = sectors >= SAMPLE_COUNT && (!NT_SUCCESS(size_status) || info.end_of_file == xex_size);
    const uint32_t positions[SAMPLE_COUNT] = {0, sectors / 2, sectors > 0 ? sectors - 1 : 0};
    for (size_t i = 0; i < SAMPLE_COUNT && match; ++i) {
        const uint64_t offset = (uint64_t)positions[i] * SECTOR_BYTES;
        probe->matched_offsets[i] = xex_offset + offset;
        match = read_sample(probe->report, probe->device, probe->matched_offsets[i], probe->sector, "raw_xex_sample") &&
            read_sample(probe->report, mounted, offset, probe->file_sample, "mounted_xex_sample") &&
            memcmp(probe->sector, probe->file_sample, SECTOR_BYTES) == 0 &&
            (i != 0 || memcmp(probe->sector, "XEX2", 4) == 0);
        fprintf(probe->report, "sample_index=%zu match=%s\n", i, match ? "yes" : "no");
    }
    NtClose(mounted);
    return match;
}

static bool probe_origin(RawProbe *probe, uint64_t origin, bool *descriptor_seen)
{
    const uint64_t descriptor = origin + 32 * SECTOR_BYTES;
    if (!read_sample(probe->report, probe->device, descriptor, probe->sector, "descriptor_candidate"))
        return false;
    const size_t magic_size = sizeof volume_magic - 1;
    if (memcmp(probe->sector, volume_magic, magic_size) ||
        memcmp(probe->sector + SECTOR_BYTES - magic_size, volume_magic, magic_size))
        return false;

    *descriptor_seen = true;
    const uint64_t root_offset = origin + (uint64_t)le32(probe->sector + 20) * SECTOR_BYTES;
    const uint32_t root_size = le32(probe->sector + 24);
    fprintf(probe->report, "xdvdfs_candidate_origin_bytes=%" PRIu64 " root_offset_bytes=%" PRIu64
        " root_bytes=%" PRIu32 "\n", origin, root_offset, root_size);
    if (root_size < NODE_HEADER_BYTES || root_size > ROOT_MAX_BYTES) {
        fputs("root_status=outside_probe_limits\n", probe->report);
        return false;
    }

    uint8_t *root = malloc(root_size);
    if (!root) {
        fputs("root_status=out_of_memory\n", probe->report);
        return false;
    }
    bool read_ok = true;
    for (uint32_t offset = 0; offset < root_size; offset += SECTOR_BYTES) {
        if (!read_sample(probe->report, probe->device, root_offset + offset, probe->sector, "xdvdfs_root_sample")) {
            read_ok = false;
            break;
        }
        const uint32_t remaining = root_size - offset;
        memcpy(root + offset, probe->sector, remaining < SECTOR_BYTES ? remaining : SECTOR_BYTES);
    }
    uint32_t xex_sector, xex_size;
    const bool found = read_ok && find_default_xex(root, root_size, &xex_sector, &xex_size);
    free(root);
    if (!found) {
        fputs("root_status=default_xex_unavailable\n", probe->report);
        return false;
    }

    const uint64_t xex_offset = origin + (uint64_t)xex_sector * SECTOR_BYTES;
    fprintf(probe->report, "default_xex_candidate_device_offset_bytes=%" PRIu64 " size=%" PRIu32 "\n",
        xex_offset, xex_size);
    if (!compare_mounted(probe, xex_offset, xex_size))
        return false;
    probe->descriptor_offset = descriptor;
    probe->root_last_sector_offset = root_offset + (root_size - 1) / SECTOR_BYTES * SECTOR_BYTES;
    return true;
}

static RawVolume volume_geometry(FILE *report, HANDLE device)
{
    FILE_FS_SIZE_INFORMATION volume = {0};
    IO_STATUS_BLOCK io_status = {0};
    const NTSTATUS status = NtQueryVolumeInformationFile(device, &io_status, &volume, sizeof volume,
        FILE_FS_SIZE_INFORMATION_CLASS);
    const uint64_t unit = (uint64_t)volume.sectors_per_allocation_unit * volume.bytes_per_sector;
    fprintf(report, "volume_size_status=0x%08" PRIX32 " units=%" PRIu64 " unit_bytes=%" PRIu64
        " bytes_per_sector=%" PRIu32 "\n", (uint32_t)status, volume.total_allocation_units, unit, volume.bytes_per_sector);
    if (!NT_SUCCESS(status) || !unit || volume.total_allocation_units > UINT64_MAX / unit)
        return (RawVolume){0};
    return (RawVolume){volume.total_allocation_units * unit, volume.bytes_per_sector};
}

static bool fits_extent(uint64_t extent, uint64_t offset)
{
    return extent >= SECTOR_BYTES && offset <= extent - SECTOR_BYTES && offset % SECTOR_BYTES == 0;
}

static bool confirmed_lba_basis(const RawProbe *probe, RawVolume volume, bool matched)
{
    if (!matched || volume.sector_bytes != SECTOR_BYTES || volume.extent % SECTOR_BYTES ||
        !fits_extent(volume.extent, probe->descriptor_offset) ||
        !fits_extent(volume.extent, probe->root_last_sector_offset))
        return false;

    for (size_t i = 0; i < SAMPLE_COUNT; ++i) {
        if (!fits_extent(volume.extent, probe->matched_offsets[i]))
            return false;
    }
    return true;
}

static void report_lba(FILE *report, const char *label, uint64_t offset)
{
    fprintf(report, "%s byte_offset=%" PRIu64 " device_relative_lba=%" PRIu64 "\n",
        label, offset, offset / SECTOR_BYTES);
}

static void sample_other_offsets(RawProbe *probe, uint64_t extent, bool lba_confirmed)
{
    static const uint64_t beyond_4g = UINT64_C(0x100000800);
    if (read_sample(probe->report, probe->device, 0, probe->sector, "device_first_sample") && lba_confirmed)
        report_lba(probe->report, "device_first_sample", 0);
    if (fits_extent(extent, beyond_4g) &&
        read_sample(probe->report, probe->device, beyond_4g, probe->sector, "device_beyond_4g_sample") && lba_confirmed)
        report_lba(probe->report, "device_beyond_4g_sample", beyond_4g);
    if (extent >= SECTOR_BYTES && fits_extent(extent, extent - SECTOR_BYTES) &&
        read_sample(probe->report, probe->device, extent - SECTOR_BYTES, probe->sector, "device_reported_tail_sample") &&
        lba_confirmed)
        report_lba(probe->report, "device_reported_tail_sample", extent - SECTOR_BYTES);
}

int main(void)
{
    if (mkdir("game:/Reports", 0777) && errno != EEXIST) {
        xsdk_log_write("Raw probe report directory failed: errno %d", errno);
        return 1;
    }
    FILE *report = fopen("game:/Reports/raw_probe.txt", "w");
    if (!report) {
        xsdk_log_write("Raw probe report open failed: errno %d", errno);
        return 1;
    }
    fprintf(report, "DiscScan raw probe 2\nbuild_id=%s\nstarted_unix_seconds=%" PRIdMAX
        "\naddress_basis=candidate_device_byte_offsets\nphysical_geometry=unknown\n",
        DS_BUILD_ID, (intmax_t)time(NULL));
    fflush(report);
    HANDLE device = 0;
    const NTSTATUS open_status = open_read(device_path, &device);
    fprintf(report, "device_open_status=0x%08" PRIX32 "\n", (uint32_t)open_status);
    fflush(report);
    if (!NT_SUCCESS(open_status)) {
        fputs("logical_lba_basis=unknown\nresult=device_unavailable\n", report);
        fclose(report);
        return 0;
    }

    uint8_t *buffers = MmAllocatePhysicalMemoryEx(0, 2 * DMA_ALIGNMENT, PAGE_READWRITE, 0, UINT32_MAX, DMA_ALIGNMENT);
    if (!buffers) {
        fputs("logical_lba_basis=unknown\nresult=buffer_allocation_failed\n", report);
    } else {
        const RawVolume volume = volume_geometry(report, device);
        if (volume.extent)
            fprintf(report, "volume_reported_extent_bytes=%" PRIu64 "\n", volume.extent);
        else
            fputs("volume_reported_extent_bytes=unknown\n", report);
        RawProbe probe = {.report = report, .device = device, .sector = buffers,
            .file_sample = buffers + DMA_ALIGNMENT};
        bool descriptor_seen = false;
        bool matched = false;
        for (size_t i = 0; i < sizeof candidate_origins / sizeof candidate_origins[0] && !matched; ++i)
            matched = probe_origin(&probe, candidate_origins[i], &descriptor_seen);
        const bool lba_confirmed = confirmed_lba_basis(&probe, volume, matched);
        if (lba_confirmed) {
            const char *labels[SAMPLE_COUNT] = {"mapped_xex_first", "mapped_xex_middle", "mapped_xex_last"};
            fprintf(report, "logical_lba_basis=device_relative\nlogical_sector_bytes=%u\n", SECTOR_BYTES);
            for (size_t i = 0; i < SAMPLE_COUNT; ++i)
                report_lba(report, labels[i], probe.matched_offsets[i]);
        } else {
            fputs("logical_lba_basis=unknown\n", report);
        }
        if (matched)
            sample_other_offsets(&probe, volume.extent, lba_confirmed);
        fprintf(report, "xdvdfs_descriptor_observed=%s\nresult=%s\n", descriptor_seen ? "yes" : "no",
            matched ? "three_file_samples_match" : "device_mapping_unconfirmed");
        MmFreePhysicalMemory(0, buffers);
    }
    const int close_status = fclose(report);
    NtClose(device);
    return close_status != 0;
}
