#ifndef DISCSCAN_AUDIO_TOC_H
#define DISCSCAN_AUDIO_TOC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { CD_TOC_MAX_TRACKS = 99, CD_TOC_MAX_BYTES = 804 };

typedef struct {
    uint32_t first_sector, end_sector;
    uint8_t number;
    bool audio;
} CdTrack;

typedef struct {
    CdTrack tracks[CD_TOC_MAX_TRACKS];
    size_t count;
} CdToc;

size_t cd_toc_length(const uint8_t header[4]);
bool cd_toc_parse(CdToc *toc, const uint8_t *bytes, size_t length);

#endif
