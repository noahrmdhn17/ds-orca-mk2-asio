#pragma once

#include <stddef.h>

#if defined(_KERNEL_MODE)
#if !defined(_STDINT) && !defined(DSORCA_KM_STDINT_DEFINED)
#define DSORCA_KM_STDINT_DEFINED 1
typedef signed char        int8_t;
typedef short              int16_t;
typedef int                int32_t;
typedef long long          int64_t;
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef unsigned long long uint64_t;
#endif
#else
#include <stdint.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct _DSORCA_SRC_STATE {
    uint32_t in_rate;
    uint32_t out_rate;
    uint64_t step_q32;
    uint64_t frac_q32;
    int32_t  prev_l;
    int32_t  prev_r;
} DSORCA_SRC_STATE;

typedef struct _DSORCA_DRIFT_FIFO {
    int32_t* storage;
    size_t   capacity_frames;
    size_t   read_pos;
    size_t   write_pos;
    size_t   fill_frames;
    int32_t  last_l;
    int32_t  last_r;
    uint64_t slip_count;
    uint64_t dup_count;
} DSORCA_DRIFT_FIFO;

void dsorca_src_init(DSORCA_SRC_STATE* st, uint32_t in_rate, uint32_t out_rate);

size_t dsorca_src_process_interleaved_s32(
    DSORCA_SRC_STATE* st,
    const int32_t* in_frames,
    size_t in_count,
    size_t* in_consumed,
    int32_t* out_frames,
    size_t out_max);

void dsorca_mix_render_planes(
    const int32_t* asio_l,
    const int32_t* asio_r,
    const int32_t* wdm_interleaved,
    size_t frames,
    int32_t* out_interleaved);

void dsorca_fifo_init(
    DSORCA_DRIFT_FIFO* f,
    int32_t* backing_storage,
    size_t capacity_frames);

void dsorca_fifo_push(
    DSORCA_DRIFT_FIFO* f,
    const int32_t* interleaved_frames,
    size_t frame_count);

size_t dsorca_fifo_pop_resampled(
    DSORCA_DRIFT_FIFO* f,
    int32_t* out_interleaved,
    size_t requested_frames);

#ifdef __cplusplus
}
#endif
