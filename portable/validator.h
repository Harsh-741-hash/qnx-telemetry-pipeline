#ifndef PORTABLE_VALIDATOR_H
#define PORTABLE_VALIDATOR_H

#include "telemetry_types.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    TELEM_VAL_OK             = 0,
    TELEM_VAL_SEQ_GAP        = 1,
    TELEM_VAL_ERR_NULL       = -1,
    TELEM_VAL_ERR_CRC        = -2,
    TELEM_VAL_ERR_RANGE      = -3,
    TELEM_VAL_ERR_SEQ_REPEAT = -4
} telem_val_status_t;

typedef struct {
    bool     has_last_seq;
    uint32_t last_seq;
    uint64_t total_rx;
    uint64_t valid_count;
    uint64_t crc_errors;
    uint64_t range_errors;
    uint64_t seq_gaps;
    uint64_t seq_repeats;
    uint64_t missing_packets;
} telem_validator_t;

void telem_validator_init(telem_validator_t *v);

telem_val_status_t telem_validate_frame(telem_validator_t *v,
                                        const uint8_t frame[TELEM_WIRE_SIZE],
                                        telem_sample_t *out_sample);

#endif /* PORTABLE_VALIDATOR_H */
