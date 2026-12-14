#ifndef PORTABLE_TELEMETRY_TYPES_H
#define PORTABLE_TELEMETRY_TYPES_H

#include <stddef.h>
#include <stdint.h>

#define TELEM_WIRE_SIZE           32U
#define TELEM_CRC_COVERED_LEN     30U

#define TELEM_FLAG_THERMAL_VALID  (1U << 0)
#define TELEM_FLAG_FAULT_INJECTED (1U << 1)

#define TELEM_SPEED_MIN_KMH       0.0f
#define TELEM_SPEED_MAX_KMH       250.0f
#define TELEM_RPM_MIN             0.0f
#define TELEM_RPM_MAX             9000.0f
#define TELEM_THROTTLE_MIN_PCT    0.0f
#define TELEM_THROTTLE_MAX_PCT    100.0f
#define TELEM_BRAKE_MAX_CPCT      10000U
#define TELEM_TEMP_MIN_CC         (-4000)
#define TELEM_TEMP_MAX_CC         12500

typedef struct {
    uint8_t bytes[TELEM_WIRE_SIZE];
} telem_wire_frame_t;

typedef struct {
    uint64_t timestamp_ns;
    uint32_t seq;
    float    speed_kmh;
    float    rpm;
    float    throttle_pct;
    uint16_t brake_cpct;
    int16_t  soc_temp_cc;
    uint16_t flags;
    uint16_t crc16;
} telem_sample_t;

_Static_assert(sizeof(telem_wire_frame_t) == 32,
               "telem_wire_frame_t must be 32 bytes");
_Static_assert(sizeof(float) == 4,
               "IEEE-754 32-bit float required");
_Static_assert(TELEM_CRC_COVERED_LEN + 2U == TELEM_WIRE_SIZE,
               "CRC covers first 30 bytes");

#endif /* PORTABLE_TELEMETRY_TYPES_H */
