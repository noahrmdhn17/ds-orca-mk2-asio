#include "core/pcm24.h"

#ifdef _MSC_VER
#define DSORCA_INLINE static __inline
#else
#define DSORCA_INLINE static inline
#endif

DSORCA_INLINE void pack_sample_le24(uint8_t* dst, int32_t sample) {
    uint32_t u = (uint32_t)sample;
    dst[0] = (uint8_t)((u >> 8u) & 0xFFu);
    dst[1] = (uint8_t)((u >> 16u) & 0xFFu);
    dst[2] = (uint8_t)((u >> 24u) & 0xFFu);
}

DSORCA_INLINE int32_t unpack_sample_le24(const uint8_t* src) {
    uint32_t u = ((uint32_t)src[0] << 8u) |
                 ((uint32_t)src[1] << 16u) |
                 ((uint32_t)src[2] << 24u);
    return (int32_t)u;
}

void dsorca_pack_stereo_s32_to_s24(
    const int32_t* left,
    const int32_t* right,
    size_t frames,
    uint8_t* dst_packed24)
{
    if (dst_packed24 == NULL || frames == 0u) {
        return;
    }
    for (size_t i = 0; i < frames; ++i) {
        int32_t l = (left != NULL) ? left[i] : 0;
        int32_t r = (right != NULL) ? right[i] : 0;
        pack_sample_le24(dst_packed24 + i * 6u + 0u, l);
        pack_sample_le24(dst_packed24 + i * 6u + 3u, r);
    }
}

void dsorca_unpack_stereo_s24_to_s32(
    const uint8_t* src_packed24,
    size_t frames,
    int32_t* left,
    int32_t* right)
{
    if (src_packed24 == NULL || frames == 0u) {
        return;
    }
    for (size_t i = 0; i < frames; ++i) {
        int32_t l = unpack_sample_le24(src_packed24 + i * 6u + 0u);
        int32_t r = unpack_sample_le24(src_packed24 + i * 6u + 3u);
        if (left != NULL) {
            left[i] = l;
        }
        if (right != NULL) {
            right[i] = r;
        }
    }
}

void dsorca_pack_interleaved_s32_to_s24(
    const int32_t* src_interleaved_s32,
    size_t frames,
    uint8_t* dst_packed24)
{
    if (src_interleaved_s32 == NULL || dst_packed24 == NULL || frames == 0u) {
        return;
    }
    for (size_t i = 0; i < frames; ++i) {
        pack_sample_le24(dst_packed24 + i * 6u + 0u, src_interleaved_s32[i * 2u + 0u]);
        pack_sample_le24(dst_packed24 + i * 6u + 3u, src_interleaved_s32[i * 2u + 1u]);
    }
}

void dsorca_unpack_interleaved_s24_to_s32(
    const uint8_t* src_packed24,
    size_t frames,
    int32_t* dst_interleaved_s32)
{
    if (src_packed24 == NULL || dst_interleaved_s32 == NULL || frames == 0u) {
        return;
    }
    for (size_t i = 0; i < frames; ++i) {
        dst_interleaved_s32[i * 2u + 0u] = unpack_sample_le24(src_packed24 + i * 6u + 0u);
        dst_interleaved_s32[i * 2u + 1u] = unpack_sample_le24(src_packed24 + i * 6u + 3u);
    }
}

int32_t dsorca_sat_add_s32(int32_t a, int32_t b) {
    int64_t sum = (int64_t)a + (int64_t)b;
    if (sum > (int64_t)INT32_MAX) {
        return INT32_MAX;
    }
    if (sum < (int64_t)INT32_MIN) {
        return INT32_MIN;
    }
    return (int32_t)sum;
}
