#include "core/cadence.h"

void dsorca_cadence_init(DSORCA_CADENCE* c, uint32_t sample_rate) {
    if (c == NULL) {
        return;
    }
    c->sample_rate = sample_rate;
    c->accum = 0u;
}

uint32_t dsorca_cadence_next_uframe_frames(DSORCA_CADENCE* c) {
    uint32_t total;
    uint32_t frames;

    if (c == NULL) {
        return 0u;
    }

    total = c->accum + c->sample_rate;
    frames = total / 8000u;
    c->accum = total % 8000u;
    return frames;
}
