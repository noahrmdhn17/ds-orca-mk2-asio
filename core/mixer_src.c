#include "core/mixer_src.h"
#include "core/pcm24.h"

#ifdef _MSC_VER
#define DSORCA_INLINE static __inline
#else
#define DSORCA_INLINE static inline
#endif

DSORCA_INLINE int32_t lerp_q32(int32_t s0, int32_t s1, uint64_t frac_q32) {
    int64_t frac_q31 = (int64_t)((frac_q32 >> 1u) & 0x7FFFFFFFULL);
    int64_t diff = (int64_t)s1 - (int64_t)s0;
    int64_t delta = (diff * frac_q31 + (1LL << 30u)) >> 31u;
    int64_t val = (int64_t)s0 + delta;
    if (val > (int64_t)INT32_MAX) {
        return INT32_MAX;
    }
    if (val < (int64_t)INT32_MIN) {
        return INT32_MIN;
    }
    return (int32_t)val;
}

void dsorca_src_init(DSORCA_SRC_STATE* st, uint32_t in_rate, uint32_t out_rate) {
    if (st == NULL) {
        return;
    }
    st->in_rate = in_rate;
    st->out_rate = out_rate;
    if (in_rate == 0u || out_rate == 0u) {
        st->step_q32 = (1ULL << 32u);
    } else {
        st->step_q32 = (((uint64_t)in_rate << 32u) + ((uint64_t)out_rate >> 1u)) / (uint64_t)out_rate;
    }
    st->frac_q32 = 0ULL;
    st->prev_l = 0;
    st->prev_r = 0;
}

size_t dsorca_src_process_interleaved_s32(
    DSORCA_SRC_STATE* st,
    const int32_t* in_frames,
    size_t in_count,
    size_t* in_consumed,
    int32_t* out_frames,
    size_t out_max)
{
    size_t cursor = 0u;
    size_t out_written = 0u;

    if (in_consumed != NULL) {
        *in_consumed = 0u;
    }
    if (st == NULL || in_frames == NULL || out_frames == NULL || in_count == 0u || out_max == 0u) {
        return 0u;
    }

    if (st->in_rate == st->out_rate && st->frac_q32 == 0ULL) {
        size_t n = (in_count < out_max) ? in_count : out_max;
        for (size_t i = 0u; i < n; ++i) {
            out_frames[i * 2u + 0u] = in_frames[i * 2u + 0u];
            out_frames[i * 2u + 1u] = in_frames[i * 2u + 1u];
        }
        st->prev_l = in_frames[(n - 1u) * 2u + 0u];
        st->prev_r = in_frames[(n - 1u) * 2u + 1u];
        if (in_consumed != NULL) {
            *in_consumed = n;
        }
        return n;
    }

    /* Consume any carried-over integer step before emitting outputs */
    if (st->frac_q32 >= (1ULL << 32u)) {
        uint64_t adv = st->frac_q32 >> 32u;
        if (adv <= (uint64_t)in_count) {
            cursor = (size_t)adv;
            st->prev_l = in_frames[(cursor - 1u) * 2u + 0u];
            st->prev_r = in_frames[(cursor - 1u) * 2u + 1u];
            st->frac_q32 &= 0xFFFFFFFFULL;
        } else {
            st->prev_l = in_frames[(in_count - 1u) * 2u + 0u];
            st->prev_r = in_frames[(in_count - 1u) * 2u + 1u];
            st->frac_q32 -= ((uint64_t)in_count << 32u);
            if (in_consumed != NULL) {
                *in_consumed = in_count;
            }
            return 0u;
        }
    }

    while (out_written < out_max && cursor < in_count) {
        int32_t s1_l = in_frames[cursor * 2u + 0u];
        int32_t s1_r = in_frames[cursor * 2u + 1u];
        out_frames[out_written * 2u + 0u] = lerp_q32(st->prev_l, s1_l, st->frac_q32);
        out_frames[out_written * 2u + 1u] = lerp_q32(st->prev_r, s1_r, st->frac_q32);
        out_written++;

        st->frac_q32 += st->step_q32;
        if (st->frac_q32 >= (1ULL << 32u)) {
            uint64_t adv = st->frac_q32 >> 32u;
            size_t avail = in_count - cursor;
            if (adv <= (uint64_t)avail) {
                cursor += (size_t)adv;
                st->prev_l = in_frames[(cursor - 1u) * 2u + 0u];
                st->prev_r = in_frames[(cursor - 1u) * 2u + 1u];
                st->frac_q32 &= 0xFFFFFFFFULL;
            } else {
                st->prev_l = in_frames[(in_count - 1u) * 2u + 0u];
                st->prev_r = in_frames[(in_count - 1u) * 2u + 1u];
                cursor = in_count;
                st->frac_q32 -= ((uint64_t)avail << 32u);
            }
        }
    }

    if (in_consumed != NULL) {
        *in_consumed = cursor;
    }
    return out_written;
}

void dsorca_mix_render_planes(
    const int32_t* asio_l,
    const int32_t* asio_r,
    const int32_t* wdm_interleaved,
    size_t frames,
    int32_t* out_interleaved)
{
    if (out_interleaved == NULL || frames == 0u) {
        return;
    }

    for (size_t i = 0u; i < frames; ++i) {
        int32_t al = (asio_l != NULL) ? asio_l[i] : 0;
        int32_t ar = (asio_r != NULL) ? asio_r[i] : 0;
        int32_t wl = (wdm_interleaved != NULL) ? wdm_interleaved[i * 2u + 0u] : 0;
        int32_t wr = (wdm_interleaved != NULL) ? wdm_interleaved[i * 2u + 1u] : 0;
        out_interleaved[i * 2u + 0u] = dsorca_sat_add_s32(al, wl);
        out_interleaved[i * 2u + 1u] = dsorca_sat_add_s32(ar, wr);
    }
}

void dsorca_fifo_init(
    DSORCA_DRIFT_FIFO* f,
    int32_t* backing_storage,
    size_t capacity_frames)
{
    if (f == NULL) {
        return;
    }
    f->storage = backing_storage;
    f->capacity_frames = capacity_frames;
    f->read_pos = 0u;
    f->write_pos = 0u;
    f->fill_frames = 0u;
    f->last_l = 0;
    f->last_r = 0;
    f->slip_count = 0ULL;
    f->dup_count = 0ULL;
}

void dsorca_fifo_push(
    DSORCA_DRIFT_FIFO* f,
    const int32_t* interleaved_frames,
    size_t frame_count)
{
    size_t start_idx = 0u;

    if (f == NULL || f->storage == NULL || f->capacity_frames == 0u ||
        interleaved_frames == NULL || frame_count == 0u) {
        return;
    }

    if (frame_count >= f->capacity_frames) {
        start_idx = frame_count - f->capacity_frames;
        f->read_pos = 0u;
        f->write_pos = 0u;
        f->fill_frames = 0u;
    } else if (f->fill_frames + frame_count > f->capacity_frames) {
        size_t overflow = (f->fill_frames + frame_count) - f->capacity_frames;
        f->read_pos = (f->read_pos + overflow) % f->capacity_frames;
        f->fill_frames -= overflow;
    }

    for (size_t i = start_idx; i < frame_count; ++i) {
        f->storage[f->write_pos * 2u + 0u] = interleaved_frames[i * 2u + 0u];
        f->storage[f->write_pos * 2u + 1u] = interleaved_frames[i * 2u + 1u];
        f->write_pos = (f->write_pos + 1u) % f->capacity_frames;
        f->fill_frames++;
    }
}

DSORCA_INLINE void fifo_pop_raw(DSORCA_DRIFT_FIFO* f, int32_t* out_l, int32_t* out_r) {
    int32_t l = f->storage[f->read_pos * 2u + 0u];
    int32_t r = f->storage[f->read_pos * 2u + 1u];
    f->read_pos = (f->read_pos + 1u) % f->capacity_frames;
    f->fill_frames--;
    f->last_l = l;
    f->last_r = r;
    if (out_l != NULL) {
        *out_l = l;
    }
    if (out_r != NULL) {
        *out_r = r;
    }
}

size_t dsorca_fifo_pop_resampled(
    DSORCA_DRIFT_FIFO* f,
    int32_t* out_interleaved,
    size_t requested_frames)
{
    size_t low_wm;
    size_t high_wm;
    size_t to_pop;

    if (f == NULL || f->storage == NULL || f->capacity_frames == 0u ||
        out_interleaved == NULL || requested_frames == 0u || f->fill_frames == 0u) {
        return 0u;
    }

    low_wm = (f->capacity_frames * 3u) / 8u;
    high_wm = (f->capacity_frames * 5u) / 8u;

    if (f->fill_frames > high_wm && f->fill_frames >= requested_frames + 1u) {
        /* Producer faster than consumer: drop one whole stereo frame to stay bounded */
        fifo_pop_raw(f, NULL, NULL);
        f->slip_count++;
        for (size_t i = 0u; i < requested_frames; ++i) {
            fifo_pop_raw(f, &out_interleaved[i * 2u + 0u], &out_interleaved[i * 2u + 1u]);
        }
        return requested_frames;
    }

    if (f->fill_frames < low_wm) {
        /* Consumer faster than producer: duplicate one whole stereo frame */
        if (requested_frames == 1u) {
            out_interleaved[0u] = f->storage[f->read_pos * 2u + 0u];
            out_interleaved[1u] = f->storage[f->read_pos * 2u + 1u];
            f->last_l = out_interleaved[0u];
            f->last_r = out_interleaved[1u];
            f->dup_count++;
            return 1u;
        }
        if (f->fill_frames >= requested_frames - 1u) {
            size_t pop_n = requested_frames - 1u;
            for (size_t i = 0u; i < pop_n; ++i) {
                fifo_pop_raw(f, &out_interleaved[i * 2u + 0u], &out_interleaved[i * 2u + 1u]);
            }
            out_interleaved[pop_n * 2u + 0u] = f->last_l;
            out_interleaved[pop_n * 2u + 1u] = f->last_r;
            f->dup_count++;
            return requested_frames;
        }
    }

    to_pop = (f->fill_frames < requested_frames) ? f->fill_frames : requested_frames;
    for (size_t i = 0u; i < to_pop; ++i) {
        fifo_pop_raw(f, &out_interleaved[i * 2u + 0u], &out_interleaved[i * 2u + 1u]);
    }
    return to_pop;
}
