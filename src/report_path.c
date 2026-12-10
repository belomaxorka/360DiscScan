#include "report_path.h"

#include <string.h>

static bool separator(char character)
{
    return character == '/' || character == '\\';
}

static char folded(char character)
{
    if (character >= 'A' && character <= 'Z')
        return (char)(character + ('a' - 'A'));
    return separator(character) ? '\\' : character;
}

static bool starts_folded(const char *text, const char *prefix)
{
    while (*prefix) {
        if (folded(*text++) != folded(*prefix++))
            return false;
    }
    return true;
}

static bool valid_component(const char *start, size_t length)
{
    return length && !(length == 1 && start[0] == '.') &&
        !(length == 2 && start[0] == '.' && start[1] == '.');
}

/* Finds the last component if the relative part is well formed. */
static const char *path_leaf(const char *path)
{
    const char *component = path;
    for (const char *cursor = path; *cursor; ++cursor) {
        if (separator(*cursor)) {
            if (!valid_component(component, (size_t)(cursor - component)))
                return NULL;
            component = cursor + 1;
        } else if ((unsigned char)*cursor < 0x20 || *cursor == 0x7f || strchr(":*?\"<>|", *cursor)) {
            return NULL;
        }
    }
    return valid_component(component, strlen(component)) ? component : NULL;
}

static bool ascii_letter(char character)
{
    const char lower = folded(character);
    return lower >= 'a' && lower <= 'z';
}

static const char *alias_folder(const char *image)
{
    if (!ascii_letter(*image))
        return NULL;
    const char *end = image + 1;
    while (ascii_letter(*end) || (*end >= '0' && *end <= '9'))
        ++end;
    if (*end != ':' || !separator(end[1]) || (end - image == 4 && starts_folded(image, "game:")))
        return NULL;
    return end + 2;
}

static const char *report_suffix(const char *path)
{
    if (!path)
        return NULL;
    if (starts_folded(path, "game:\\"))
        path += sizeof("game:\\") - 1;
    const size_t folder_length = sizeof("Reports") - 1;
    if (!starts_folded(path, "Reports") || (path[folder_length] && !separator(path[folder_length])) || !path_leaf(path))
        return NULL;
    return path;
}

static void launch_directory(const char *image, const char **prefix, const char **path, size_t *length)
{
    if (!image || !*image)
        return;
    if (starts_folded(image, "\\??\\"))
        image += sizeof("\\??\\") - 1;
    else if (starts_folded(image, "\\DosDevices\\"))
        image += sizeof("\\DosDevices\\") - 1;

    const char *relative;
    const bool native = starts_folded(image, "\\Device\\");
    if (native)
        relative = image + sizeof("\\Device\\") - 1;
    else
        relative = alias_folder(image);
    const char *const leaf = relative ? path_leaf(relative) : NULL;
    if (!leaf || (native && leaf == relative))
        return;
    const size_t name_length = strlen(leaf);
    if (name_length <= 4 || !starts_folded(leaf + name_length - 4, ".xex"))
        return;

    if (starts_folded(image, "\\Device\\Harddisk0\\Partition1\\")) {
        *prefix = "Hdd1:\\";
        image += sizeof("\\Device\\Harddisk0\\Partition1\\") - 1;
    } else if (starts_folded(image, "\\Device\\Mass0\\")) {
        *prefix = "Usb0:\\";
        image += sizeof("\\Device\\Mass0\\") - 1;
    }
    *path = image;
    *length = (size_t)(leaf - image);
}

static char *copy_path(char *destination, const char *source, size_t length)
{
    for (size_t i = 0; i < length; ++i)
        destination[i] = separator(source[i]) ? '\\' : source[i];
    return destination + length;
}

bool ds_report_display_path(char *destination, size_t capacity, const char *loaded_image, const char *report_path)
{
    if (!destination || !capacity)
        return false;
    const char *suffix = report_suffix(report_path);
    if (!suffix) {
        *destination = '\0';
        return false;
    }

    const char *prefix = "", *directory = "";
    size_t directory_length = 0;
    launch_directory(loaded_image, &prefix, &directory, &directory_length);
    const size_t prefix_length = strlen(prefix), suffix_length = strlen(suffix);
    if (prefix_length < capacity && directory_length < capacity - prefix_length &&
        suffix_length < capacity - prefix_length - directory_length) {
        char *out = copy_path(destination, prefix, prefix_length);
        out = copy_path(out, directory, directory_length);
        *copy_path(out, suffix, suffix_length) = '\0';
        return true;
    }

    /* A shortened display keeps the run identifier or filename at the end. */
    if (suffix_length >= capacity) {
        suffix += suffix_length - capacity + 1;
        while (((unsigned char)*suffix & 0xc0) == 0x80)
            ++suffix;
    }
    *copy_path(destination, suffix, strlen(suffix)) = '\0';
    return false;
}
