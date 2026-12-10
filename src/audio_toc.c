#include "audio_toc.h"

size_t cd_toc_length(const uint8_t header[4])
{
    const unsigned first = header[2], last = header[3];
    if (first < 1 || last < first || last > CD_TOC_MAX_TRACKS)
        return 0;
    const size_t declared = ((unsigned)header[0] << 8) + header[1] + 2;
    return declared == 4 + 8 * (last - first + 2) ? declared : 0;
}

bool cd_toc_parse(CdToc *toc, const uint8_t *bytes, size_t length)
{
    toc->count = 0;
    if (length < 4 || length > CD_TOC_MAX_BYTES)
        return false;
    const size_t declared = cd_toc_length(bytes);
    if (!declared || declared > length)
        return false;

    const unsigned first = bytes[2];
    const size_t count = bytes[3] - first + 1;
    uint32_t previous = 0;
    for (size_t i = 0; i <= count; ++i) {
        const uint8_t *entry = bytes + 4 + i * 8;
        const unsigned track = i == count ? 0xAA : first + i;
        const unsigned minute = entry[5], second = entry[6], frame = entry[7];
        const uint32_t absolute = (60 * minute + second) * 75 + frame;
        if (entry[2] != track || (entry[1] >> 4) != 1 || entry[4] != 0 || minute > 99 ||
                second >= 60 || frame >= 75 || absolute < 150 || (i && absolute <= previous))
            return false;

        if (i)
            toc->tracks[i - 1].end_sector = absolute - 150;
        if (i < count) {
            toc->tracks[i] = (CdTrack){.first_sector = absolute - 150,
                .number = track, .audio = !(entry[1] & 4)};
        }
        previous = absolute;
    }
    toc->count = count;
    return true;
}
