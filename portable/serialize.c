#include "serialize.h"
#include "crc16.h"

#include <string.h>

_Static_assert(sizeof(float) == sizeof(uint32_t),
               "float and uint32_t must both be 4 bytes");

static void write_u16_le(uint8_t *dst, uint16_t val)
{
    dst[0] = (uint8_t)(val & 0xFFU);
    dst[1] = (uint8_t)((val >> 8) & 0xFFU);
}

static void write_u32_le(uint8_t *dst, uint32_t val)
{
    dst[0] = (uint8_t)(val & 0xFFU);
    dst[1] = (uint8_t)((val >> 8) & 0xFFU);
    dst[2] = (uint8_t)((val >> 16) & 0xFFU);
    dst[3] = (uint8_t)((val >> 24) & 0xFFU);
}

static void write_u64_le(uint8_t *dst, uint64_t val)
{
    dst[0] = (uint8_t)(val & 0xFFU);
    dst[1] = (uint8_t)((val >> 8) & 0xFFU);
    dst[2] = (uint8_t)((val >> 16) & 0xFFU);
    dst[3] = (uint8_t)((val >> 24) & 0xFFU);
    dst[4] = (uint8_t)((val >> 32) & 0xFFU);
    dst[5] = (uint8_t)((val >> 40) & 0xFFU);
    dst[6] = (uint8_t)((val >> 48) & 0xFFU);
    dst[7] = (uint8_t)((val >> 56) & 0xFFU);
}

static void write_f32_le(uint8_t *dst, float val)
{
    uint32_t bits = 0U;
    memcpy(&bits, &val, sizeof(bits));
    write_u32_le(dst, bits);
}

static uint16_t read_u16_le(const uint8_t *src)
{
    return (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8));
}

static int16_t read_i16_le(const uint8_t *src)
{
    uint16_t u = read_u16_le(src);
    if (u <= 0x7FFFU) {
        return (int16_t)u;
    }
    return (int16_t)(-1 - (int32_t)(0xFFFFU - (uint32_t)u));
}

static uint32_t read_u32_le(const uint8_t *src)
{
    return ((uint32_t)src[0]) |
           ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *src)
{
    return ((uint64_t)src[0]) |
           ((uint64_t)src[1] << 8) |
           ((uint64_t)src[2] << 16) |
           ((uint64_t)src[3] << 24) |
           ((uint64_t)src[4] << 32) |
           ((uint64_t)src[5] << 40) |
           ((uint64_t)src[6] << 48) |
           ((uint64_t)src[7] << 56);
}

static float read_f32_le(const uint8_t *src)
{
    uint32_t bits = read_u32_le(src);
    float val = 0.0f;
    memcpy(&val, &bits, sizeof(val));
    return val;
}

uint16_t telem_serialize(const telem_sample_t *sample,
                         uint8_t out_frame[TELEM_WIRE_SIZE])
{
    uint16_t crc;

    if (sample == NULL || out_frame == NULL) {
        return 0U;
    }

    write_u64_le(&out_frame[0], sample->timestamp_ns);
    write_u32_le(&out_frame[8], sample->seq);
    write_f32_le(&out_frame[12], sample->speed_kmh);
    write_f32_le(&out_frame[16], sample->rpm);
    write_f32_le(&out_frame[20], sample->throttle_pct);
    write_u16_le(&out_frame[24], sample->brake_cpct);
    write_u16_le(&out_frame[26], (uint16_t)sample->soc_temp_cc);
    write_u16_le(&out_frame[28], sample->flags);

    crc = crc16_ccitt(out_frame, TELEM_CRC_COVERED_LEN);
    write_u16_le(&out_frame[30], crc);

    return crc;
}

void telem_deserialize(const uint8_t in_frame[TELEM_WIRE_SIZE],
                       telem_sample_t *out_sample)
{
    if (in_frame == NULL || out_sample == NULL) {
        return;
    }

    out_sample->timestamp_ns = read_u64_le(&in_frame[0]);
    out_sample->seq          = read_u32_le(&in_frame[8]);
    out_sample->speed_kmh    = read_f32_le(&in_frame[12]);
    out_sample->rpm          = read_f32_le(&in_frame[16]);
    out_sample->throttle_pct = read_f32_le(&in_frame[20]);
    out_sample->brake_cpct   = read_u16_le(&in_frame[24]);
    out_sample->soc_temp_cc  = read_i16_le(&in_frame[26]);
    out_sample->flags        = read_u16_le(&in_frame[28]);
    out_sample->crc16        = read_u16_le(&in_frame[30]);
}
