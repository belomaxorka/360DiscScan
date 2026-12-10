#include <assert.h>
#include <string.h>

#include "audio_toc.h"

int main(void)
{
    const uint8_t mixed[] = {
        0, 26, 1, 2,
        0, 0x10, 1, 0, 0, 0, 2, 0,
        0, 0x14, 2, 0, 0, 4, 20, 7,
        0, 0x14, 0xAA, 0, 0, 20, 0, 28,
    };
    CdToc toc;
    assert(cd_toc_length(mixed) == sizeof mixed);
    assert(cd_toc_parse(&toc, mixed, sizeof mixed));
    assert(toc.count == 2 && toc.tracks[0].number == 1 && toc.tracks[1].number == 2);
    assert(toc.tracks[0].audio && !toc.tracks[1].audio);
    assert(toc.tracks[0].first_sector == 0 && toc.tracks[0].end_sector == 19357);
    assert(toc.tracks[1].first_sector == 19357 && toc.tracks[1].end_sector == 89878);
    assert(!cd_toc_parse(&toc, mixed, sizeof mixed - 1) && toc.count == 0);

    const size_t changed_offsets[] = {1, 3, 5, 6, 14, 22, 26};
    const uint8_t changed_values[] = {18, 100, 0x04, 0xAA, 3, 3, 60};
    for (size_t i = 0; i < sizeof changed_values; ++i) {
        uint8_t invalid[sizeof mixed];
        memcpy(invalid, mixed, sizeof mixed);
        invalid[changed_offsets[i]] = changed_values[i];
        assert(!cd_toc_parse(&toc, invalid, sizeof invalid) && toc.count == 0);
    }
    return 0;
}
