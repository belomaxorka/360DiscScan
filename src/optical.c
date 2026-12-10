#include "optical.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "xsdk/kernel.h"

enum {
    OBJECT_CASE_INSENSITIVE = 0x40,
    STATUS_DISC_VERIFY_REQUIRED = (int32_t)0x80000016,
    STATUS_DISC_CHANGED = (int32_t)0x8000001C,
    STATUS_DISC_DOOR_OPEN = (int32_t)0x80000289,
    STATUS_DISC_WRONG_VOLUME = (int32_t)0xC0000012,
    DIRECTORY_BUFFER_BYTES = 2048,
};

static const char DEVICE_ROOT[] = "\\Device\\Cdrom0\\";

bool optical_status_ok(uint32_t status)
{
    return (status & UINT32_C(0x80000000)) == 0 && status != STATUS_PENDING && status != STATUS_TIMEOUT;
}

bool optical_status_media_removed(uint32_t status)
{
    switch ((NTSTATUS)status) {
    case STATUS_NO_MEDIA_IN_DEVICE:
    case STATUS_DEVICE_REMOVED:
    case STATUS_VOLUME_DISMOUNTED:
    case STATUS_DISC_VERIFY_REQUIRED:
    case STATUS_DISC_CHANGED:
    case STATUS_DISC_DOOR_OPEN:
    case STATUS_DISC_WRONG_VOLUME:
        return true;
    default:
        return false;
    }
}

static NTSTATUS finish_io(HANDLE handle, NTSTATUS status, const IO_STATUS_BLOCK *io)
{
    if (status != STATUS_PENDING)
        return status;
    const NTSTATUS wait = NtWaitForSingleObjectEx(handle, 0, 0, NULL);
    return wait == STATUS_SUCCESS ? io->status : wait;
}

static NTSTATUS open_path(const char *dvd_path, uint32_t options, HANDLE *handle)
{
    *handle = 0;
    const size_t root_bytes = sizeof(OPTICAL_ROOT) - 1;
    const size_t path_bytes = strlen(dvd_path);
    if (path_bytes >= OPTICAL_PATH_CAPACITY || strncmp(dvd_path, OPTICAL_ROOT, root_bytes) != 0)
        return STATUS_OBJECT_NAME_INVALID;

    char name[sizeof(DEVICE_ROOT) + OPTICAL_PATH_CAPACITY];
    memcpy(name, DEVICE_ROOT, sizeof(DEVICE_ROOT) - 1);
    memcpy(name + sizeof(DEVICE_ROOT) - 1, dvd_path + root_bytes, path_bytes - root_bytes + 1);
    const uint16_t name_bytes = (uint16_t)(sizeof(DEVICE_ROOT) - 1 + path_bytes - root_bytes);
    const ANSI_STRING ansi = {name_bytes, (uint16_t)(name_bytes + 1), name};
    const OBJECT_ATTRIBUTES attributes = {0, &ansi, OBJECT_CASE_INSENSITIVE};
    IO_STATUS_BLOCK io = {0};
    return NtCreateFile(handle, (uint32_t)GENERIC_READ | SYNCHRONIZE, &attributes, &io, NULL,
        0, FILE_SHARE_READ, FILE_OPEN, options | FILE_SYNCHRONOUS_IO_NONALERT);
}

uint32_t optical_open(const char *dvd_path, OpticalHandle *handle)
{
    return (uint32_t)open_path(dvd_path, FILE_NON_DIRECTORY_FILE, handle);
}

OpticalRead optical_read(OpticalHandle handle, uint64_t offset, void *buffer, uint32_t length)
{
    if (offset > INT64_MAX || length > (uint64_t)INT64_MAX - offset)
        return (OpticalRead){.status = (uint32_t)STATUS_INVALID_PARAMETER};

    IO_STATUS_BLOCK io = {0};
    const NTSTATUS issued = NtReadFile(handle, 0, NULL, NULL, &io, buffer, length, &offset);
    const uint32_t status = (uint32_t)finish_io(handle, issued, &io);
    if (!optical_status_ok(status))
        return (OpticalRead){.status = status};
    if (io.information > length)
        return (OpticalRead){.status = (uint32_t)STATUS_INVALID_PARAMETER};
    return (OpticalRead){.bytes = io.information, .status = status};
}

void optical_close(OpticalHandle handle)
{
    if (handle)
        (void)NtClose(handle);
}

typedef struct PendingDirectory PendingDirectory;
struct PendingDirectory {
    PendingDirectory *next;
    char path[];
};

typedef struct {
    OpticalInventory result;
    size_t file_capacity;
    PendingDirectory *directories;
    bool (*should_cancel)(void *);
    void *context;
    bool out_of_memory;
} InventoryWalk;

static void inventory_error(InventoryWalk *walk, const char *path, const char *error, uint32_t status)
{
    OpticalInventory *result = &walk->result;
    const bool media_changed = optical_status_media_removed(status);
    if (!result->errors || (media_changed && !result->media_changed)) {
        result->error = error;
        result->status = status;
        result->has_status = status != STATUS_SUCCESS;
        memcpy(result->error_path, path, strlen(path) + 1);
    }
    ++result->errors;
    result->media_changed |= media_changed;
}

static bool walk_stopped(InventoryWalk *walk)
{
    if (walk->should_cancel && walk->should_cancel(walk->context))
        walk->result.cancelled = true;
    return walk->result.cancelled || walk->result.media_changed || walk->out_of_memory;
}

static void inventory_out_of_memory(InventoryWalk *walk, const char *path)
{
    inventory_error(walk, path, "out_of_memory", STATUS_SUCCESS);
    walk->out_of_memory = true;
}

static void queue_directory(InventoryWalk *walk, const char *path)
{
    const size_t path_bytes = strlen(path) + 1;
    PendingDirectory *directory = malloc(sizeof(*directory) + path_bytes);
    if (!directory) {
        inventory_out_of_memory(walk, path);
        return;
    }
    memcpy(directory->path, path, path_bytes);
    directory->next = walk->directories;
    walk->directories = directory;
}

static void add_file(InventoryWalk *walk, const char *path, uint64_t size)
{
    OpticalInventory *result = &walk->result;
    if (size > INT64_MAX || size > UINT64_MAX - result->total_bytes) {
        inventory_error(walk, path, "file_size_out_of_range", STATUS_SUCCESS);
        return;
    }
    if (result->count == walk->file_capacity) {
        if (walk->file_capacity > SIZE_MAX / 2 / sizeof(*result->files)) {
            inventory_out_of_memory(walk, path);
            return;
        }
        const size_t capacity = walk->file_capacity ? walk->file_capacity * 2 : 32;
        OpticalFile *files = realloc(result->files, capacity * sizeof(*files));
        if (!files) {
            inventory_out_of_memory(walk, path);
            return;
        }
        result->files = files;
        walk->file_capacity = capacity;
    }
    const size_t bytes = strlen(path) + 1;
    char *saved = malloc(bytes);
    if (!saved) {
        inventory_out_of_memory(walk, path);
        return;
    }
    memcpy(saved, path, bytes);
    result->files[result->count++] = (OpticalFile){.path = saved, .size = size};
    result->total_bytes += size;
}

static void inventory_entry(InventoryWalk *walk, const char *directory, const FILE_DIRECTORY_INFORMATION *entry,
    const char *name)
{
    size_t name_bytes = entry->file_name_length;
    if (name[name_bytes - 1] == '\0')
        --name_bytes;
    if ((name_bytes == 1 && name[0] == '.') || (name_bytes == 2 && memcmp(name, "..", 2) == 0))
        return;
    if (!name_bytes || memchr(name, '\0', name_bytes) || memchr(name, '/', name_bytes) ||
        memchr(name, '\\', name_bytes) || memchr(name, ':', name_bytes)) {
        inventory_error(walk, directory, "invalid_entry_name", STATUS_SUCCESS);
        return;
    }

    char path[OPTICAL_PATH_CAPACITY];
    const size_t directory_bytes = strlen(directory);
    const bool add_separator = directory[directory_bytes - 1] != '\\';
    const size_t name_offset = directory_bytes + add_separator;
    if (name_bytes >= sizeof(path) - name_offset) {
        inventory_error(walk, directory, "path_too_long", STATUS_SUCCESS);
        return;
    }
    memcpy(path, directory, directory_bytes);
    if (add_separator)
        path[directory_bytes] = '\\';
    memcpy(path + name_offset, name, name_bytes);
    path[name_offset + name_bytes] = '\0';

    if (entry->attributes & FILE_ATTRIBUTE_DIRECTORY)
        queue_directory(walk, path);
    else
        add_file(walk, path, entry->end_of_file);
}

static bool consume_entries(InventoryWalk *walk, const char *path, const uint8_t *buffer, size_t buffer_bytes)
{
    const size_t header_bytes = offsetof(FILE_DIRECTORY_INFORMATION, file_name);
    while (buffer_bytes >= header_bytes) {
        FILE_DIRECTORY_INFORMATION entry;
        memcpy(&entry, buffer, header_bytes);
        const size_t next = entry.next_entry_offset;
        const size_t name_bytes = entry.file_name_length;
        if (name_bytes == 0 || name_bytes > buffer_bytes - header_bytes)
            break;
        if (next && (next < header_bytes + name_bytes || next > buffer_bytes - header_bytes))
            break;

        inventory_entry(walk, path, &entry, (const char *)buffer + header_bytes);
        if (!next || walk_stopped(walk))
            return true;
        buffer += next;
        buffer_bytes -= next;
    }
    inventory_error(walk, path, "invalid_directory_entry", STATUS_SUCCESS);
    return false;
}

static void read_directory(InventoryWalk *walk, const char *path)
{
    HANDLE directory;
    const NTSTATUS open_status = open_path(path, FILE_DIRECTORY_FILE, &directory);
    if (!optical_status_ok((uint32_t)open_status)) {
        inventory_error(walk, path, "open_directory", (uint32_t)open_status);
        return;
    }

    const ANSI_STRING all_names = {1, 2, "*"};
    uint64_t buffer[DIRECTORY_BUFFER_BYTES / sizeof(uint64_t)];
    for (bool restart = true; !walk_stopped(walk); restart = false) {
        memset(buffer, 0, sizeof(buffer));
        IO_STATUS_BLOCK io = {0};
        const NTSTATUS issued = NtQueryDirectoryFile(directory, 0, NULL, NULL, &io,
            (FILE_DIRECTORY_INFORMATION *)buffer, sizeof(buffer), restart ? &all_names : NULL, restart);
        const NTSTATUS status = finish_io(directory, issued, &io);
        if (status == STATUS_NO_MORE_FILES || (restart && status == STATUS_NO_SUCH_FILE))
            break;
        if (!optical_status_ok((uint32_t)status)) {
            inventory_error(walk, path, "query_directory", (uint32_t)status);
            break;
        }
        if (io.information > sizeof(buffer)) {
            inventory_error(walk, path, "invalid_directory_size", STATUS_SUCCESS);
            break;
        }
        // Some directory drivers omit the byte count; the zeroed buffer and entry bounds still apply.
        const size_t bytes = io.information ? io.information : sizeof(buffer);
        if (!consume_entries(walk, path, (const uint8_t *)buffer, bytes))
            break;
    }
    optical_close(directory);
}

static int compare_paths(const void *left, const void *right)
{
    const OpticalFile *a = left;
    const OpticalFile *b = right;
    return strcmp(a->path, b->path);
}

OpticalInventory optical_inventory(bool (*should_cancel)(void *), void *context)
{
    InventoryWalk walk = {.should_cancel = should_cancel, .context = context};
    queue_directory(&walk, OPTICAL_ROOT);
    while (walk.directories) {
        PendingDirectory *directory = walk.directories;
        walk.directories = directory->next;
        if (!walk_stopped(&walk))
            read_directory(&walk, directory->path);
        free(directory);
    }
    if (walk.result.count > 1)
        qsort(walk.result.files, walk.result.count, sizeof(*walk.result.files), compare_paths);
    const bool stopped = walk_stopped(&walk);
    walk.result.complete = !walk.result.errors && !stopped;
    return walk.result;
}

void optical_inventory_free(OpticalInventory *inventory)
{
    for (size_t i = 0; i < inventory->count; ++i)
        free(inventory->files[i].path);
    free(inventory->files);
    *inventory = (OpticalInventory){0};
}

typedef struct {
    OpticalHandle handle;
    uint32_t status;
    bool (*should_cancel)(void *);
    void *context;
    bool cancelled;
} XexFile;

static bool xex_cancelled(XexFile *file)
{
    if (file->should_cancel && file->should_cancel(file->context))
        file->cancelled = true;
    return file->cancelled;
}

static bool read_xex(void *context, uint64_t offset, void *buffer, uint32_t length)
{
    XexFile *file = context;
    if (xex_cancelled(file))
        return false;
    const OpticalRead read = optical_read(file->handle, offset, buffer, length);
    file->status = read.status;
    return optical_status_ok(read.status) && read.bytes == length;
}

XexIdStatus optical_execution_id(XexExecutionId *id, uint32_t *io_status,
    bool (*should_cancel)(void *), void *context)
{
    *id = (XexExecutionId){0};
    *io_status = STATUS_SUCCESS;
    XexFile file = {.should_cancel = should_cancel, .context = context};
    if (xex_cancelled(&file))
        return XEX_ID_CANCELLED;

    *io_status = optical_open(OPTICAL_XEX_PATH, &file.handle);
    if (!optical_status_ok(*io_status))
        return XEX_ID_READ_ERROR;
    if (xex_cancelled(&file)) {
        optical_close(file.handle);
        return XEX_ID_CANCELLED;
    }

    IO_STATUS_BLOCK io = {0};
    FILE_NETWORK_OPEN_INFORMATION info = {0};
    const NTSTATUS issued = NtQueryInformationFile(file.handle, &io, &info, sizeof(info),
        FILE_NETWORK_OPEN_INFORMATION_CLASS);
    *io_status = (uint32_t)finish_io(file.handle, issued, &io);

    XexIdStatus result = XEX_ID_READ_ERROR;
    if (optical_status_ok(*io_status)) {
        result = xex_id_read(read_xex, &file, info.end_of_file, id);
        *io_status = file.status;
    }
    optical_close(file.handle);
    return file.cancelled ? XEX_ID_CANCELLED : result;
}
