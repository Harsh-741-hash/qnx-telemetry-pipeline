#ifndef PORTABLE_DRIVE_CYCLE_H
#define PORTABLE_DRIVE_CYCLE_H

#include "telemetry_types.h"

#include <stdint.h>

#define DRIVE_CYCLE_HZ    100U
#define DRIVE_CYCLE_TICKS 5000U

void drive_cycle_sample(uint32_t tick, telem_sample_t *out_sample);

#endif /* PORTABLE_DRIVE_CYCLE_H */
