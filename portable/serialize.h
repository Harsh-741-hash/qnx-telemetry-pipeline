#ifndef PORTABLE_SERIALIZE_H
#define PORTABLE_SERIALIZE_H

#include "telemetry_types.h"

uint16_t telem_serialize(const telem_sample_t *sample,
                         uint8_t out_frame[TELEM_WIRE_SIZE]);

void telem_deserialize(const uint8_t in_frame[TELEM_WIRE_SIZE],
                       telem_sample_t *out_sample);

#endif /* PORTABLE_SERIALIZE_H */
