#ifndef DISCSCAN_REPORT_PATH_H
#define DISCSCAN_REPORT_PATH_H

#include <stdbool.h>
#include <stddef.h>

/* Formats a display path without modifying the paths used for I/O. Inputs
 * are NUL-terminated strings separate from the destination buffer. A missing
 * or unrecognized launch path falls back to Reports relative to the app.
 * Returns false if the report path is invalid or the result does not fit.
 * A nonempty destination always receives a NUL-terminated string. */
bool ds_report_display_path(char *destination, size_t capacity, const char *loaded_image, const char *report_path);

#endif
