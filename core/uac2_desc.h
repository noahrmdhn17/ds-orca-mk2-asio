#pragma once

#include <stdbool.h>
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

typedef struct _DSORCA_UAC2_DESC {
    uint8_t  clk_playback_id;
    uint8_t  clk_playback_attr;
    uint8_t  clk_playback_ctrl;
    uint8_t  clk_capture_id;
    uint8_t  clk_capture_attr;
    uint8_t  clk_capture_ctrl;

    uint8_t  fu_playback_id;
    uint8_t  fu_capture_id;
    uint8_t  fu_monitor_id;
    uint8_t  mixer_id;

    uint8_t  it_playback_id;
    uint8_t  it_capture_id;
    uint8_t  ot_playback_id;
    uint8_t  ot_capture_id;

    uint8_t  ac_iface;
    uint8_t  pb_iface;
    uint8_t  pb_alt16;
    uint8_t  pb_alt24;
    uint8_t  pb_ep;
    uint8_t  pb_ep_attr;
    uint8_t  pb_binterval;

    uint8_t  cap_iface;
    uint8_t  cap_alt16;
    uint8_t  cap_alt24;
    uint8_t  cap_ep;
    uint8_t  cap_ep_attr;
    uint8_t  cap_binterval;
    uint8_t  reserved0;

    uint16_t ac_bcd_adc;
    uint16_t pb_mps16;
    uint16_t pb_mps24;
    uint16_t cap_mps16;
    uint16_t cap_mps24;
    uint16_t total_length;
} DSORCA_UAC2_DESC;

bool dsorca_parse_uac2_config(
    const uint8_t* cfg,
    size_t cfg_len,
    DSORCA_UAC2_DESC* out_desc);

#ifdef __cplusplus
}
#endif
