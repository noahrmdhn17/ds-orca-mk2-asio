#include <initguid.h>
#include "shared/dsorca_ioctl.h"
#include "core/uac2_desc.h"
#include "core/cadence.h"
#include "core/pcm24.h"
#include "core/mixer_src.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_assert_impl(int cond, const char* expr, const char* file, int line) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s (%s:%d)\n", expr, file, line);
        exit(1);
    }
}

#define TEST_ASSERT(cond) test_assert_impl((int)(cond), #cond, __FILE__, __LINE__)

static const uint8_t k_ds_orca_live_cfg[421] = {
    0x09u, 0x02u, 0xA5u, 0x01u, 0x04u, 0x01u, 0x00u, 0x80u, 0xFAu, 0x08u, 0x0Bu, 0x00u, 0x03u, 0x01u, 0x00u, 0x20u,
    0x00u, 0x09u, 0x04u, 0x00u, 0x00u, 0x01u, 0x01u, 0x01u, 0x20u, 0x00u, 0x09u, 0x24u, 0x01u, 0x00u, 0x02u, 0x0Au,
    0x99u, 0x00u, 0x00u, 0x11u, 0x24u, 0x02u, 0x01u, 0x01u, 0x01u, 0x00u, 0x0Du, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x40u, 0x00u, 0x00u, 0x11u, 0x24u, 0x02u, 0x03u, 0x03u, 0x06u, 0x00u, 0x0Fu, 0x02u, 0x03u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x40u, 0x00u, 0x00u, 0x0Cu, 0x24u, 0x03u, 0x05u, 0x01u, 0x03u, 0x00u, 0x09u, 0x0Du, 0x00u, 0x00u,
    0x00u, 0x0Cu, 0x24u, 0x03u, 0x07u, 0x01u, 0x01u, 0x00u, 0x0Bu, 0x0Fu, 0x00u, 0x00u, 0x00u, 0x12u, 0x24u, 0x06u,
    0x09u, 0x12u, 0x03u, 0x00u, 0x00u, 0x00u, 0x0Cu, 0x00u, 0x00u, 0x00u, 0x0Cu, 0x00u, 0x00u, 0x00u, 0x00u, 0x12u,
    0x24u, 0x06u, 0x0Bu, 0x03u, 0x0Fu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x08u, 0x24u, 0x0Au, 0x0Du, 0x07u, 0x07u, 0x00u, 0x00u, 0x08u, 0x24u, 0x0Au, 0x0Fu, 0x03u, 0x07u, 0x00u,
    0x00u, 0x12u, 0x24u, 0x06u, 0x11u, 0x03u, 0x0Fu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x10u, 0x24u, 0x04u, 0x12u, 0x02u, 0x01u, 0x11u, 0x02u, 0x03u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x01u, 0x00u, 0x07u, 0x05u, 0x8Fu, 0x03u, 0x06u, 0x00u, 0x04u, 0x09u, 0x04u, 0x01u, 0x00u, 0x00u, 0x01u,
    0x02u, 0x20u, 0x0Bu, 0x09u, 0x04u, 0x01u, 0x01u, 0x01u, 0x01u, 0x02u, 0x20u, 0x00u, 0x10u, 0x24u, 0x01u, 0x01u,
    0x05u, 0x01u, 0x01u, 0x00u, 0x00u, 0x00u, 0x02u, 0x03u, 0x00u, 0x00u, 0x00u, 0x00u, 0x06u, 0x24u, 0x02u, 0x01u,
    0x02u, 0x10u, 0x07u, 0x05u, 0x03u, 0x0Du, 0x68u, 0x00u, 0x01u, 0x08u, 0x25u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x09u, 0x04u, 0x01u, 0x02u, 0x01u, 0x01u, 0x02u, 0x20u, 0x00u, 0x10u, 0x24u, 0x01u, 0x01u, 0x05u, 0x01u,
    0x01u, 0x00u, 0x00u, 0x00u, 0x02u, 0x03u, 0x00u, 0x00u, 0x00u, 0x00u, 0x06u, 0x24u, 0x02u, 0x01u, 0x03u, 0x18u,
    0x07u, 0x05u, 0x03u, 0x0Du, 0x9Cu, 0x00u, 0x01u, 0x08u, 0x25u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x09u,
    0x04u, 0x02u, 0x00u, 0x00u, 0x01u, 0x02u, 0x20u, 0x06u, 0x09u, 0x04u, 0x02u, 0x01u, 0x01u, 0x01u, 0x02u, 0x20u,
    0x00u, 0x10u, 0x24u, 0x01u, 0x07u, 0x05u, 0x01u, 0x01u, 0x00u, 0x00u, 0x00u, 0x02u, 0x03u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x06u, 0x24u, 0x02u, 0x01u, 0x02u, 0x10u, 0x07u, 0x05u, 0x81u, 0x05u, 0x68u, 0x00u, 0x01u, 0x08u, 0x25u,
    0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x09u, 0x04u, 0x02u, 0x02u, 0x01u, 0x01u, 0x02u, 0x20u, 0x00u, 0x10u,
    0x24u, 0x01u, 0x07u, 0x05u, 0x01u, 0x01u, 0x00u, 0x00u, 0x00u, 0x02u, 0x03u, 0x00u, 0x00u, 0x00u, 0x00u, 0x06u,
    0x24u, 0x02u, 0x01u, 0x03u, 0x18u, 0x07u, 0x05u, 0x81u, 0x05u, 0x9Cu, 0x00u, 0x01u, 0x08u, 0x25u, 0x01u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x08u, 0x0Bu, 0x03u, 0x01u, 0x03u, 0x00u, 0x00u, 0x00u, 0x09u, 0x04u, 0x03u, 0x00u,
    0x01u, 0x03u, 0x00u, 0x00u, 0x00u, 0x09u, 0x21u, 0x11u, 0x01u, 0x00u, 0x01u, 0x22u, 0x30u, 0x00u, 0x07u, 0x05u,
    0x84u, 0x03u, 0x10u, 0x00u, 0x04u
};

static void test_ioctl_abi_sizes(void) {
    const GUID* guid = &GUID_DEVINTERFACE_DSORCA_ASIO;
    const GUID* ctrl_guid = &GUID_DEVINTERFACE_DSORCA_CONTROL;
    const uint32_t ioctls[11] = {
        IOCTL_DSORCA_GET_CAPS,
        IOCTL_DSORCA_SET_SAMPLE_RATE,
        IOCTL_DSORCA_PREPARE_BUFFERS,
        IOCTL_DSORCA_START,
        IOCTL_DSORCA_STOP,
        IOCTL_DSORCA_RELEASE_BUFFERS,
        IOCTL_DSORCA_GET_STATUS,
        IOCTL_DSORCA_GET_DEVICE_INFO,
        IOCTL_DSORCA_SET_SAFE_MODE,
        IOCTL_DSORCA_SET_ASIO_CLIENT_INFO,
        IOCTL_DSORCA_RESET_XRUNS
    };

    TEST_ASSERT(sizeof(DSORCA_SET_RATE_REQ) == 4);
    TEST_ASSERT(sizeof(DSORCA_PREPARE_REQ) == 16);
    TEST_ASSERT(sizeof(DSORCA_PREPARE_RESP) == 24);
    TEST_ASSERT(sizeof(DSORCA_SHARED_HEADER) == 64);
    TEST_ASSERT(offsetof(DSORCA_SHARED_HEADER, reserved) == 32);
    TEST_ASSERT(sizeof(DSORCA_STATUS) == 32);
    TEST_ASSERT(sizeof(DSORCA_CAPS) == 68);
    TEST_ASSERT(sizeof(DSORCA_DEVICE_INFO) == 552u);
    TEST_ASSERT(sizeof(DSORCA_SAFE_MODE_REQ) == 4u);
    TEST_ASSERT(sizeof(DSORCA_ASIO_CLIENT_INFO_REQ) == 136u);
    TEST_ASSERT(offsetof(DSORCA_DEVICE_INFO, manufacturer) == 40u);
    TEST_ASSERT(offsetof(DSORCA_DEVICE_INFO, product) == 168u);
    TEST_ASSERT(offsetof(DSORCA_DEVICE_INFO, serial_number) == 296u);
    TEST_ASSERT(offsetof(DSORCA_DEVICE_INFO, asio_client_name) == 424u);
    TEST_ASSERT(offsetof(DSORCA_ASIO_CLIENT_INFO_REQ, client_name) == 8u);
    TEST_ASSERT(DSORCA_DRIVER_VERSION_PACKED == 0x1B010000u);
    TEST_ASSERT(sizeof(DSORCA_CTRL_REF_STRING) == sizeof(L"ctrl"));
    TEST_ASSERT(sizeof(DSORCA_CTRL_DEVICE_SUFFIX) == sizeof(L"\\ctrl"));

    TEST_ASSERT(guid->Data1 == 0x7A4E2C11u);
    TEST_ASSERT(guid->Data2 == 0x9B3Du);
    TEST_ASSERT(guid->Data3 == 0x4E8Au);
    TEST_ASSERT(guid->Data4[0] == 0xA1u && guid->Data4[7] == 0x41u);

    TEST_ASSERT(ctrl_guid->Data1 == 0x8E6F4A23u);
    TEST_ASSERT(ctrl_guid->Data2 == 0x5C19u);
    TEST_ASSERT(ctrl_guid->Data3 == 0x4D7Bu);
    TEST_ASSERT(ctrl_guid->Data4[0] == 0x9Eu && ctrl_guid->Data4[1] == 0x42u &&
                ctrl_guid->Data4[2] == 0x1Fu && ctrl_guid->Data4[3] == 0x7Au &&
                ctrl_guid->Data4[4] == 0x38u && ctrl_guid->Data4[5] == 0xC4u &&
                ctrl_guid->Data4[6] == 0xD5u && ctrl_guid->Data4[7] == 0x02u);

    for (size_t i = 0; i < 11; ++i) {
        TEST_ASSERT((ioctls[i] & 0x3u) == METHOD_BUFFERED);
        for (size_t j = i + 1; j < 11; ++j) {
            TEST_ASSERT(ioctls[i] != ioctls[j]);
        }
    }

    TEST_ASSERT(DSORCA_PLANE_IN(0, 0) == 0);
    TEST_ASSERT(DSORCA_PLANE_IN(0, 1) == 1);
    TEST_ASSERT(DSORCA_PLANE_IN(1, 0) == 2);
    TEST_ASSERT(DSORCA_PLANE_IN(1, 1) == 3);
    TEST_ASSERT(DSORCA_PLANE_OUT(0, 0) == 4);
    TEST_ASSERT(DSORCA_PLANE_OUT(0, 1) == 5);
    TEST_ASSERT(DSORCA_PLANE_OUT(1, 0) == 6);
    TEST_ASSERT(DSORCA_PLANE_OUT(1, 1) == 7);

    printf("PASS: test_ioctl_abi_sizes\n");
}

static void test_uac2_parser_live_blob(void) {
    DSORCA_UAC2_DESC desc;
    uint8_t corrupt[421];

    TEST_ASSERT(dsorca_parse_uac2_config(k_ds_orca_live_cfg, sizeof(k_ds_orca_live_cfg), &desc));
    TEST_ASSERT(desc.clk_playback_id == 13);
    TEST_ASSERT(desc.clk_playback_attr == 0x07u);
    TEST_ASSERT(desc.clk_capture_id == 15);
    TEST_ASSERT(desc.clk_capture_attr == 0x03u);
    TEST_ASSERT(desc.fu_playback_id == 9);
    TEST_ASSERT(desc.fu_capture_id == 11);
    TEST_ASSERT(desc.pb_iface == 1);
    TEST_ASSERT(desc.pb_ep == 0x03u);
    TEST_ASSERT(desc.pb_mps24 == 156);
    TEST_ASSERT(desc.cap_iface == 2);
    TEST_ASSERT(desc.cap_ep == 0x81u);
    TEST_ASSERT(desc.cap_mps24 == 156);

    /* Negative / corrupt descriptor checks */
    TEST_ASSERT(!dsorca_parse_uac2_config(NULL, sizeof(k_ds_orca_live_cfg), &desc));
    TEST_ASSERT(!dsorca_parse_uac2_config(k_ds_orca_live_cfg, 0, &desc));
    TEST_ASSERT(!dsorca_parse_uac2_config(k_ds_orca_live_cfg, 8, &desc));
    TEST_ASSERT(!dsorca_parse_uac2_config(k_ds_orca_live_cfg, sizeof(k_ds_orca_live_cfg) - 1, &desc));

    memcpy(corrupt, k_ds_orca_live_cfg, sizeof(corrupt));
    corrupt[1] = 0x04u; /* Wrong config descriptor type */
    TEST_ASSERT(!dsorca_parse_uac2_config(corrupt, sizeof(corrupt), &desc));

    memcpy(corrupt, k_ds_orca_live_cfg, sizeof(corrupt));
    corrupt[9] = 0x00u; /* Zero bLength inside descriptor stream */
    TEST_ASSERT(!dsorca_parse_uac2_config(corrupt, sizeof(corrupt), &desc));

    memcpy(corrupt, k_ds_orca_live_cfg, sizeof(corrupt));
    corrupt[2] = 200u; /* Patched wTotalLength without capture IF 2 */
    corrupt[3] = 0u;
    TEST_ASSERT(!dsorca_parse_uac2_config(corrupt, 200u, &desc));

    printf("PASS: test_uac2_parser_live_blob\n");
}

static void test_cadence_zero_drift(void) {
    static const uint32_t rates[6] = { 44100u, 48000u, 88200u, 96000u, 176400u, 192000u };

    for (size_t r = 0; r < 6; ++r) {
        DSORCA_CADENCE cad;
        uint64_t total_frames = 0;
        dsorca_cadence_init(&cad, rates[r]);
        for (uint32_t uf = 0; uf < 80000u; ++uf) {
            uint32_t f = dsorca_cadence_next_uframe_frames(&cad);
            TEST_ASSERT(f <= 24u);
            total_frames += f;
        }
        TEST_ASSERT(total_frames == (uint64_t)rates[r] * 10ULL);
    }

    printf("PASS: test_cadence_zero_drift\n");
}

static void test_pcm24_roundtrip_and_sat(void) {
    const int32_t samples_l[4] = {
        (int32_t)0x7FFFFF00,
        (int32_t)0x80000000,
        (int32_t)0x12345600,
        (int32_t)0x123456AB /* Dirty low byte must not leak */
    };
    const int32_t samples_r[4] = {
        (int32_t)0x80000000,
        (int32_t)0x7FFFFF00,
        (int32_t)0xABCDEF00,
        (int32_t)0x800000FF /* Dirty low byte must not leak */
    };
    const int32_t expected_l[4] = {
        (int32_t)0x7FFFFF00,
        (int32_t)0x80000000,
        (int32_t)0x12345600,
        (int32_t)0x12345600
    };
    const int32_t expected_r[4] = {
        (int32_t)0x80000000,
        (int32_t)0x7FFFFF00,
        (int32_t)0xABCDEF00,
        (int32_t)0x80000000
    };

    uint8_t packed[4 * 6];
    int32_t out_l[4];
    int32_t out_r[4];
    int32_t in_interleaved[8];
    int32_t out_interleaved[8];

    dsorca_pack_stereo_s32_to_s24(samples_l, samples_r, 4, packed);
    /* Verify little-endian 24-bit wire order for 0x7FFFFF00 and 0x80000000 and 0x12345600 */
    TEST_ASSERT(packed[0] == 0xFFu && packed[1] == 0xFFu && packed[2] == 0x7Fu);
    TEST_ASSERT(packed[3] == 0x00u && packed[4] == 0x00u && packed[5] == 0x80u);
    TEST_ASSERT(packed[12] == 0x56u && packed[13] == 0x34u && packed[14] == 0x12u);

    memset(out_l, 0xA5, sizeof(out_l));
    memset(out_r, 0xA5, sizeof(out_r));
    dsorca_unpack_stereo_s24_to_s32(packed, 4, out_l, out_r);
    for (size_t i = 0; i < 4; ++i) {
        TEST_ASSERT(out_l[i] == expected_l[i]);
        TEST_ASSERT(out_r[i] == expected_r[i]);
        TEST_ASSERT((out_l[i] & 0xFF) == 0);
        TEST_ASSERT((out_r[i] & 0xFF) == 0);
    }

    for (size_t i = 0; i < 4; ++i) {
        in_interleaved[i * 2 + 0] = samples_l[i];
        in_interleaved[i * 2 + 1] = samples_r[i];
    }
    memset(packed, 0, sizeof(packed));
    memset(out_interleaved, 0x5A, sizeof(out_interleaved));
    dsorca_pack_interleaved_s32_to_s24(in_interleaved, 4, packed);
    dsorca_unpack_interleaved_s24_to_s32(packed, 4, out_interleaved);
    for (size_t i = 0; i < 4; ++i) {
        TEST_ASSERT(out_interleaved[i * 2 + 0] == expected_l[i]);
        TEST_ASSERT(out_interleaved[i * 2 + 1] == expected_r[i]);
        TEST_ASSERT((out_interleaved[i * 2 + 0] & 0xFF) == 0);
        TEST_ASSERT((out_interleaved[i * 2 + 1] & 0xFF) == 0);
    }

    TEST_ASSERT(dsorca_sat_add_s32(INT32_MAX, 1000) == INT32_MAX);
    TEST_ASSERT(dsorca_sat_add_s32(INT32_MIN, -1000) == INT32_MIN);
    TEST_ASSERT(dsorca_sat_add_s32(INT32_MAX, INT32_MAX) == INT32_MAX);
    TEST_ASSERT(dsorca_sat_add_s32(INT32_MIN, INT32_MIN) == INT32_MIN);
    TEST_ASSERT(dsorca_sat_add_s32(123456, -23456) == 100000);
    TEST_ASSERT(dsorca_sat_add_s32(INT32_MAX, INT32_MIN) == -1);

    printf("PASS: test_pcm24_roundtrip_and_sat\n");
}

static void generate_sine_interleaved(int32_t* buf, size_t frames, uint32_t rate, int32_t peak) {
    const double two_pi_f = 2.0 * 3.14159265358979323846 * 1000.0;
    for (size_t i = 0; i < frames; ++i) {
        double s = sin(two_pi_f * (double)i / (double)rate);
        int32_t v = (int32_t)(s * (double)peak);
        v = (int32_t)((uint32_t)v & 0xFFFFFF00u);
        buf[i * 2 + 0] = v;
        buf[i * 2 + 1] = -v;
    }
}

static void run_src_case(uint32_t in_rate, uint32_t out_rate) {
    const size_t in_total = in_rate; /* 1.0 second */
    const size_t expected_out = out_rate;
    const int32_t peak = 0x40000000;
    int32_t* in_buf = (int32_t*)malloc(in_total * 2u * sizeof(int32_t));
    int32_t* out_buf = (int32_t*)malloc((expected_out + 64u) * 2u * sizeof(int32_t));
    DSORCA_SRC_STATE st;
    size_t consumed_total = 0;
    size_t produced_total = 0;

    TEST_ASSERT(in_buf != NULL && out_buf != NULL);
    generate_sine_interleaved(in_buf, in_total, in_rate, peak);
    dsorca_src_init(&st, in_rate, out_rate);

    /* Feed in realistic streaming chunks to verify chunk-boundary continuity */
    while (consumed_total < in_total) {
        size_t chunk_in = in_total - consumed_total;
        size_t chunk_consumed = 0;
        size_t out_avail = (expected_out + 64u) - produced_total;
        size_t chunk_out;
        if (chunk_in > 480u) {
            chunk_in = 480u;
        }
        chunk_out = dsorca_src_process_interleaved_s32(
            &st,
            in_buf + consumed_total * 2u,
            chunk_in,
            &chunk_consumed,
            out_buf + produced_total * 2u,
            out_avail);
        TEST_ASSERT(chunk_consumed > 0 || chunk_out > 0);
        consumed_total += chunk_consumed;
        produced_total += chunk_out;
    }

    TEST_ASSERT(consumed_total == in_total);
    TEST_ASSERT(produced_total + 1u >= expected_out && produced_total <= expected_out + 1u);

    for (size_t i = 0; i < produced_total; ++i) {
        int32_t l = out_buf[i * 2 + 0];
        int32_t r = out_buf[i * 2 + 1];
        TEST_ASSERT(l >= -peak && l <= peak);
        TEST_ASSERT(r >= -peak && r <= peak);
        TEST_ASSERT(l != INT32_MAX && l != INT32_MIN);
        TEST_ASSERT(r != INT32_MAX && r != INT32_MIN);
    }

    free(in_buf);
    free(out_buf);
}

static void test_src_and_mix_rates(void) {
    int32_t asio_l[4] = { 100000, -50000, INT32_MAX - 10, INT32_MIN + 10 };
    int32_t asio_r[4] = { -100000, 50000, 0x60000000, (int32_t)-0x60000000 };
    int32_t wdm[8]    = { 25000, 25000, -25000, 25000, 1000, 0x60000000, -1000, (int32_t)-0x60000000 };
    int32_t mix_out[8];

    run_src_case(48000u, 44100u);
    run_src_case(44100u, 96000u);
    run_src_case(48000u, 192000u);

    dsorca_mix_render_planes(asio_l, asio_r, wdm, 4, mix_out);
    TEST_ASSERT(mix_out[0] == 125000);
    TEST_ASSERT(mix_out[1] == -75000);
    TEST_ASSERT(mix_out[2] == -75000);
    TEST_ASSERT(mix_out[3] == 75000);
    TEST_ASSERT(mix_out[4] == INT32_MAX);
    TEST_ASSERT(mix_out[5] == INT32_MAX);
    TEST_ASSERT(mix_out[6] == INT32_MIN);
    TEST_ASSERT(mix_out[7] == INT32_MIN);

    printf("PASS: test_src_and_mix_rates\n");
}

static void run_fifo_skew_case(int32_t skew_ppm) {
    enum { CAPACITY = 2048 };
    int32_t storage[CAPACITY * 2];
    int32_t push_buf[64 * 2];
    int32_t pop_buf[6 * 2];
    DSORCA_DRIFT_FIFO fifo;
    uint32_t seq = 1u;
    int64_t skew_accum = 0;

    dsorca_fifo_init(&fifo, storage, CAPACITY);

    /* Pre-fill to midpoint (capacity / 2) before streaming */
    for (size_t i = 0; i < CAPACITY / 2; ++i) {
        int32_t l = (int32_t)((seq++) << 8);
        int32_t r = (int32_t)((uint32_t)l ^ 0x5A5A5A00u);
        push_buf[0] = l;
        push_buf[1] = r;
        dsorca_fifo_push(&fifo, push_buf, 1);
    }
    TEST_ASSERT(fifo.fill_frames == CAPACITY / 2);

    /* Simulate 60 seconds at 48 kHz = 480000 microframes of 6 nominal frames */
    for (uint32_t uf = 0; uf < 480000u; ++uf) {
        size_t produce = 6u;
        size_t popped;
        skew_accum += (int64_t)6 * (int64_t)skew_ppm;
        if (skew_accum >= 1000000LL) {
            produce += 1u;
            skew_accum -= 1000000LL;
        } else if (skew_accum <= -1000000LL) {
            produce -= 1u;
            skew_accum += 1000000LL;
        }

        for (size_t i = 0; i < produce; ++i) {
            int32_t l = (int32_t)((seq++) << 8);
            int32_t r = (int32_t)((uint32_t)l ^ 0x5A5A5A00u);
            push_buf[i * 2 + 0] = l;
            push_buf[i * 2 + 1] = r;
        }
        dsorca_fifo_push(&fifo, push_buf, produce);

        popped = dsorca_fifo_pop_resampled(&fifo, pop_buf, 6u);
        TEST_ASSERT(popped == 6u);
        for (size_t i = 0; i < popped; ++i) {
            int32_t l = pop_buf[i * 2 + 0];
            int32_t r = pop_buf[i * 2 + 1];
            TEST_ASSERT((int32_t)((uint32_t)l ^ 0x5A5A5A00u) == r);
        }

        TEST_ASSERT(fifo.fill_frames >= (size_t)(CAPACITY / 4));
        TEST_ASSERT(fifo.fill_frames <= (size_t)((3 * CAPACITY) / 4));
    }
}

static void test_drift_fifo_clock_skew(void) {
    run_fifo_skew_case(+150);
    run_fifo_skew_case(-150);
    printf("PASS: test_drift_fifo_clock_skew\n");
}

int main(void) {
    test_ioctl_abi_sizes();
    test_uac2_parser_live_blob();
    test_cadence_zero_drift();
    test_pcm24_roundtrip_and_sat();
    test_src_and_mix_rates();
    test_drift_fifo_clock_skew();
    printf("ALL CORE TESTS PASSED\n");
    return 0;
}
