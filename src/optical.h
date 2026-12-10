#ifndef DISCSCAN_OPTICAL_H
#define DISCSCAN_OPTICAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xex_id.h"

#define OPTICAL_ROOT "Dvd:\\"
#define OPTICAL_XEX_PATH OPTICAL_ROOT "default.xex"
#define OPTICAL_PATH_CAPACITY 512

enum { OPTICAL_AUDIO_SECTOR_BYTES = 2352, OPTICAL_AUDIO_REQUEST_SECTORS = 32 };

typedef uint32_t OpticalHandle;

typedef struct {
    char *path;
    uint64_t size;
    uint32_t audio_lba;
} OpticalFile;

typedef struct {
    OpticalFile *files;
    size_t count;
    size_t errors;
    uint64_t total_bytes;
    bool complete;
    bool audio_cd;
    bool cancelled;
    bool media_changed;
    bool has_status;
    uint32_t status;
    char error_path[OPTICAL_PATH_CAPACITY];
    const char *error;
} OpticalInventory;

typedef struct {
    uint32_t bytes;
    uint32_t status;
    bool media_changed;
} OpticalRead;

// The stored paths start at Dvd:\. A partial inventory still owns the file list and can be freed.
OpticalInventory optical_inventory(bool (*should_cancel)(void *), void *context);
void optical_inventory_free(OpticalInventory *inventory);

uint32_t optical_open(const char *dvd_path, OpticalHandle *handle);
// Issues one synchronous file read. The caller sizes the buffer and chooses the transfer length,
// which may cover multiple map blocks. Successful short reads are returned as received.
OpticalRead optical_read(OpticalHandle handle, uint64_t offset, void *buffer, uint32_t length);
bool optical_audio_cd_present(void);
OpticalInventory optical_audio_inventory(bool (*should_cancel)(void *), void *context);
uint32_t optical_audio_open(OpticalHandle *handle);
// Requires a physically contiguous, page-aligned buffer; sectors must belong to one audio track.
OpticalRead optical_audio_read(OpticalHandle handle, uint32_t first_lba, uint32_t sectors, void *aligned_buffer);
void optical_close(OpticalHandle handle);
bool optical_status_ok(uint32_t status);
bool optical_status_media_removed(uint32_t status);

// io_status is zero for a parse result reached without a failed I/O call.
XexIdStatus optical_execution_id(XexExecutionId *id, uint32_t *io_status,
    bool (*should_cancel)(void *), void *context);

#endif
