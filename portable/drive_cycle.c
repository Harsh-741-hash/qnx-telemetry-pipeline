#include "drive_cycle.h"

void drive_cycle_sample(uint32_t tick, telem_sample_t *out_sample)
{
    uint32_t cyc;
    float t;

    if (out_sample == NULL) {
        return;
    }

    cyc = tick % DRIVE_CYCLE_TICKS;
    t = (float)cyc * 0.01f;

    out_sample->timestamp_ns = (uint64_t)tick * 10000000ULL;
    out_sample->seq = tick;
    out_sample->soc_temp_cc = 4500;
    out_sample->flags = 0U;
    out_sample->crc16 = 0U;

    if (cyc < 500U) {
        /* Idle: 0.00s .. 4.99s */
        out_sample->speed_kmh = 0.0f;
        out_sample->rpm = 800.0f;
        out_sample->throttle_pct = 0.0f;
        out_sample->brake_cpct = 0U;
    } else if (cyc < 2000U) {
        /* Accel: 5.00s .. 19.99s */
        float u = (t - 5.0f) / 15.0f;
        if (u < 0.0f) {
            u = 0.0f;
        } else if (u > 1.0f) {
            u = 1.0f;
        }
        out_sample->speed_kmh = 100.0f * u;
        out_sample->rpm = 800.0f + 3700.0f * u;
        out_sample->throttle_pct = 65.0f;
        out_sample->brake_cpct = 0U;
    } else if (cyc < 3500U) {
        /* Cruise: 20.00s .. 34.99s */
        out_sample->speed_kmh = 100.0f;
        out_sample->rpm = 2400.0f;
        out_sample->throttle_pct = 25.0f;
        out_sample->brake_cpct = 0U;
    } else if (cyc < 4500U) {
        /* Decel / Brake: 35.00s .. 44.99s */
        float u = (t - 35.0f) / 10.0f;
        if (u < 0.0f) {
            u = 0.0f;
        } else if (u > 1.0f) {
            u = 1.0f;
        }
        out_sample->speed_kmh = 100.0f * (1.0f - u);
        out_sample->rpm = 2400.0f - 1600.0f * u;
        out_sample->throttle_pct = 0.0f;
        out_sample->brake_cpct = 4000U;
    } else {
        /* Final Idle: 45.00s .. 49.99s */
        out_sample->speed_kmh = 0.0f;
        out_sample->rpm = 800.0f;
        out_sample->throttle_pct = 0.0f;
        out_sample->brake_cpct = 0U;
    }
}
