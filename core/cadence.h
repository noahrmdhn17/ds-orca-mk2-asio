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

typedef struct _DSORCA_CADENCE {
    uint32_t sample_rate;
    uint32_t accum;
} DSORCA_CADENCE;

void dsorca_cadence_init(DSORCA_CADENCE* c, uint32_t sample_rate);
uint32_t dsorca_cadence_next_uframe_frames(DSORCA_CADENCE* c);

#ifdef __cplusplus
}
#endif
