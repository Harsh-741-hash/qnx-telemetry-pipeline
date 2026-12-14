#include "validator.h"
#include "crc16.h"
#include "serialize.h"

#include <math.h>
#include <string.h>

void telem_validator_init(telem_validator_t *v)
{
    if (v == NULL) {
        return;
    }
    memset(v, 0, sizeof(*v));
}

telem_val_status_t telem_validate_frame(telem_validator_t *v,
                                        const uint8_t frame[TELEM_WIRE_SIZE],
                                        telem_sample_t *out_sample)
{
    uint16_t expected_crc;
    uint16_t wire_crc;
    uint32_t delta;

    if (v == NULL || frame == NULL || out_sample == NULL) {
        return TELEM_VAL_ERR_NULL;
    }

    v->total_rx++;

    expected_crc = crc16_ccitt(frame, TELEM_CRC_COVERED_LEN);
    wire_crc = (uint16_t)((uint16_t)frame[30] | ((uint16_t)frame[31] << 8));
    if (expected_crc != wire_crc) {
        v->crc_errors++;
        return TELEM_VAL_ERR_CRC;
    }

    telem_deserialize(frame, out_sample);

    if (!isfinite(out_sample->speed_kmh) ||
        !isfinite(out_sample->rpm) ||
        !isfinite(out_sample->throttle_pct)) {
        v->range_errors++;
        return TELEM_VAL_ERR_RANGE;
    }

    if (out_sample->speed_kmh < TELEM_SPEED_MIN_KMH ||
        out_sample->speed_kmh > TELEM_SPEED_MAX_KMH ||
        out_sample->rpm < TELEM_RPM_MIN ||
        out_sample->rpm > TELEM_RPM_MAX ||
        out_sample->throttle_pct < TELEM_THROTTLE_MIN_PCT ||
        out_sample->throttle_pct > TELEM_THROTTLE_MAX_PCT ||
        out_sample->brake_cpct > TELEM_BRAKE_MAX_CPCT ||
        out_sample->soc_temp_cc < TELEM_TEMP_MIN_CC ||
        out_sample->soc_temp_cc > TELEM_TEMP_MAX_CC) {
        v->range_errors++;
        return TELEM_VAL_ERR_RANGE;
    }

    if (!v->has_last_seq) {
        v->has_last_seq = true;
        v->last_seq = out_sample->seq;
        v->valid_count++;
        return TELEM_VAL_OK;
    }

    delta = out_sample->seq - v->last_seq;
    if (delta == 1U) {
        v->last_seq = out_sample->seq;
        v->valid_count++;
        return TELEM_VAL_OK;
    }

    if (delta > 1U && delta < 0x80000000U) {
        v->seq_gaps++;
        v->missing_packets += (uint64_t)(delta - 1U);
        v->last_seq = out_sample->seq;
        v->valid_count++;
        return TELEM_VAL_SEQ_GAP;
    }

    v->seq_repeats++;
    return TELEM_VAL_ERR_SEQ_REPEAT;
}
