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
#ifndef INT32_MAX
#define INT32_MAX 2147483647
#endif
#ifndef INT32_MIN
#define INT32_MIN (-2147483647 - 1)
#endif
#else
#include <stdint.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

void dsorca_pack_stereo_s32_to_s24(
    const int32_t* left,
    const int32_t* right,
    size_t frames,
    uint8_t* dst_packed24);

void dsorca_unpack_stereo_s24_to_s32(
    const uint8_t* src_packed24,
    size_t frames,
    int32_t* left,
    int32_t* right);

void dsorca_pack_interleaved_s32_to_s24(
    const int32_t* src_interleaved_s32,
    size_t frames,
    uint8_t* dst_packed24);

void dsorca_unpack_interleaved_s24_to_s32(
    const uint8_t* src_packed24,
    size_t frames,
    int32_t* dst_interleaved_s32);

int32_t dsorca_sat_add_s32(int32_t a, int32_t b);

#ifdef __cplusplus
}
#endif
