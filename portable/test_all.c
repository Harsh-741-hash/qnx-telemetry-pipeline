#include "crc16.h"
#include "drive_cycle.h"
#include "ring_buffer.h"
#include "serialize.h"
#include "telemetry_types.h"
#include "thermal_parser.h"
#include "validator.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t f32_to_bits(float v)
{
    uint32_t bits = 0U;
    memcpy(&bits, &v, sizeof(bits));
    return bits;
}

static void test_crc16(void)
{
    static const uint8_t check_vec[9] = {
        '1', '2', '3', '4', '5', '6', '7', '8', '9'
    };
    uint8_t flipped[9];
    uint16_t crc;
    uint16_t crc_flipped;
    uint8_t single = 0x5AU;

    crc = crc16_ccitt(check_vec, sizeof(check_vec));
    assert(crc == 0x29B1U);

    /* Empty / NULL inputs return initial 0xFFFF */
    assert(crc16_ccitt(NULL, 9U) == 0xFFFFU);
    assert(crc16_ccitt(check_vec, 0U) == 0xFFFFU);

    /* Single byte produces deterministic non-init CRC */
    assert(crc16_ccitt(&single, 1U) != 0xFFFFU);

    /* Single bit flip must change CRC */
    memcpy(flipped, check_vec, sizeof(flipped));
    flipped[4] ^= 0x08U;
    crc_flipped = crc16_ccitt(flipped, sizeof(flipped));
    assert(crc_flipped != crc);
    (void)crc;
    (void)crc_flipped;
}

static void test_serialize(void)
{
    telem_wire_frame_t frame;
    telem_sample_t in;
    telem_sample_t out;
    uint16_t crc;
    uint32_t speed_bits;
    uint32_t rpm_bits;
    uint32_t thr_bits;

    assert(sizeof(telem_wire_frame_t) == TELEM_WIRE_SIZE);
    assert(sizeof(frame.bytes) == 32U);

    memset(&in, 0, sizeof(in));
    in.timestamp_ns = 0x0102030405060708ULL;
    in.seq          = 0xAABBCCDDU;
    in.speed_kmh    = 88.5f;
    in.rpm          = 3125.25f;
    in.throttle_pct = 42.75f;
    in.brake_cpct   = 1234U;
    in.soc_temp_cc  = -1234; /* -12.34 degC */
    in.flags        = TELEM_FLAG_THERMAL_VALID;
    in.crc16        = 0U;

    memset(&frame, 0, sizeof(frame));
    crc = telem_serialize(&in, frame.bytes);

    /* Verify exact little-endian byte offsets 0..31 */
    /* 0..7: timestamp_ns */
    assert(frame.bytes[0] == 0x08U);
    assert(frame.bytes[1] == 0x07U);
    assert(frame.bytes[2] == 0x06U);
    assert(frame.bytes[3] == 0x05U);
    assert(frame.bytes[4] == 0x04U);
    assert(frame.bytes[5] == 0x03U);
    assert(frame.bytes[6] == 0x02U);
    assert(frame.bytes[7] == 0x01U);

    /* 8..11: seq */
    assert(frame.bytes[8]  == 0xDDU);
    assert(frame.bytes[9]  == 0xCCU);
    assert(frame.bytes[10] == 0xBBU);
    assert(frame.bytes[11] == 0xAAU);

    /* 12..15: speed_kmh */
    speed_bits = f32_to_bits(in.speed_kmh);
    assert(frame.bytes[12] == (uint8_t)(speed_bits & 0xFFU));
    assert(frame.bytes[13] == (uint8_t)((speed_bits >> 8) & 0xFFU));
    assert(frame.bytes[14] == (uint8_t)((speed_bits >> 16) & 0xFFU));
    assert(frame.bytes[15] == (uint8_t)((speed_bits >> 24) & 0xFFU));

    /* 16..19: rpm */
    rpm_bits = f32_to_bits(in.rpm);
    assert(frame.bytes[16] == (uint8_t)(rpm_bits & 0xFFU));
    assert(frame.bytes[17] == (uint8_t)((rpm_bits >> 8) & 0xFFU));
    assert(frame.bytes[18] == (uint8_t)((rpm_bits >> 16) & 0xFFU));
    assert(frame.bytes[19] == (uint8_t)((rpm_bits >> 24) & 0xFFU));

    /* 20..23: throttle_pct */
    thr_bits = f32_to_bits(in.throttle_pct);
    assert(frame.bytes[20] == (uint8_t)(thr_bits & 0xFFU));
    assert(frame.bytes[21] == (uint8_t)((thr_bits >> 8) & 0xFFU));
    assert(frame.bytes[22] == (uint8_t)((thr_bits >> 16) & 0xFFU));
    assert(frame.bytes[23] == (uint8_t)((thr_bits >> 24) & 0xFFU));

    /* 24..25: brake_cpct = 1234 = 0x04D2 */
    assert(frame.bytes[24] == 0xD2U);
    assert(frame.bytes[25] == 0x04U);

    /* 26..27: soc_temp_cc = -1234 = 0xFB2E */
    assert(frame.bytes[26] == 0x2EU);
    assert(frame.bytes[27] == 0xFBU);

    /* 28..29: flags = 0x0001 */
    assert(frame.bytes[28] == 0x01U);
    assert(frame.bytes[29] == 0x00U);

    /* 30..31: crc16 */
    assert(frame.bytes[30] == (uint8_t)(crc & 0xFFU));
    assert(frame.bytes[31] == (uint8_t)((crc >> 8) & 0xFFU));

    /* Round-trip deserialize */
    memset(&out, 0, sizeof(out));
    telem_deserialize(frame.bytes, &out);
    assert(out.timestamp_ns == in.timestamp_ns);
    assert(out.seq          == in.seq);
    assert(f32_to_bits(out.speed_kmh)    == speed_bits);
    assert(f32_to_bits(out.rpm)          == rpm_bits);
    assert(f32_to_bits(out.throttle_pct) == thr_bits);
    assert(out.brake_cpct   == in.brake_cpct);
    assert(out.soc_temp_cc  == -1234);
    assert(out.flags        == in.flags);
    assert(out.crc16        == crc);

    (void)crc;
    (void)speed_bits;
    (void)rpm_bits;
    (void)thr_bits;
}

static telem_sample_t make_valid_sample(uint32_t seq)
{
    telem_sample_t s;
    memset(&s, 0, sizeof(s));
    s.timestamp_ns = (uint64_t)seq * 10000000ULL;
    s.seq          = seq;
    s.speed_kmh    = 50.0f;
    s.rpm          = 2000.0f;
    s.throttle_pct = 30.0f;
    s.brake_cpct   = 0U;
    s.soc_temp_cc  = 4500;
    s.flags        = TELEM_FLAG_THERMAL_VALID;
    s.crc16        = 0U;
    return s;
}

static void test_validator(void)
{
    telem_validator_t v;
    telem_sample_t s;
    telem_sample_t out;
    uint8_t frame[TELEM_WIRE_SIZE];
    telem_val_status_t st;

    telem_validator_init(&v);

    /* NULL argument handling */
    s = make_valid_sample(0U);
    telem_serialize(&s, frame);
    assert(telem_validate_frame(NULL, frame, &out) == TELEM_VAL_ERR_NULL);
    assert(telem_validate_frame(&v, NULL, &out)    == TELEM_VAL_ERR_NULL);
    assert(telem_validate_frame(&v, frame, NULL)   == TELEM_VAL_ERR_NULL);
    assert(v.total_rx == 0ULL);

    /* Valid progression up to UINT32_MAX */
    s = make_valid_sample(UINT32_MAX - 1U);
    telem_serialize(&s, frame);
    st = telem_validate_frame(&v, frame, &out);
    assert(st == TELEM_VAL_OK);
    assert(v.has_last_seq && v.last_seq == UINT32_MAX - 1U);

    s = make_valid_sample(UINT32_MAX);
    telem_serialize(&s, frame);
    st = telem_validate_frame(&v, frame, &out);
    assert(st == TELEM_VAL_OK);
    assert(v.last_seq == UINT32_MAX);

    /* Wrap-safe in-order: UINT32_MAX -> 0 */
    s = make_valid_sample(0U);
    telem_serialize(&s, frame);
    st = telem_validate_frame(&v, frame, &out);
    assert(st == TELEM_VAL_OK);
    assert(v.last_seq == 0U);
    assert(v.seq_gaps == 0ULL);

    /* Wrap-safe stale/backward across 0 -> UINT32_MAX */
    s = make_valid_sample(UINT32_MAX);
    telem_serialize(&s, frame);
    st = telem_validate_frame(&v, frame, &out);
    assert(st == TELEM_VAL_ERR_SEQ_REPEAT);
    assert(v.last_seq == 0U);
    assert(v.seq_repeats == 1ULL);

    /* Exact duplicate seq == last_seq */
    s = make_valid_sample(0U);
    telem_serialize(&s, frame);
    st = telem_validate_frame(&v, frame, &out);
    assert(st == TELEM_VAL_ERR_SEQ_REPEAT);
    assert(v.last_seq == 0U);
    assert(v.seq_repeats == 2ULL);

    /* CRC error must NOT advance last_seq */
    s = make_valid_sample(1U);
    telem_serialize(&s, frame);
    frame[5] ^= 0x01U;
    st = telem_validate_frame(&v, frame, &out);
    assert(st == TELEM_VAL_ERR_CRC);
    assert(v.last_seq == 0U);
    assert(v.crc_errors == 1ULL);

    /* Wrap-safe forward gap: UINT32_MAX -> 1 */
    telem_validator_init(&v);
    s = make_valid_sample(UINT32_MAX);
    telem_serialize(&s, frame);
    assert(telem_validate_frame(&v, frame, &out) == TELEM_VAL_OK);
    s = make_valid_sample(1U);
    telem_serialize(&s, frame);
    st = telem_validate_frame(&v, frame, &out);
    assert(st == TELEM_VAL_SEQ_GAP);
    assert(v.last_seq == 1U);
    assert(v.seq_gaps == 1ULL);
    assert(v.missing_packets == 1ULL);

    /* NaN, +Inf, -Inf, and physical out-of-range checks */
    s = make_valid_sample(2U);
    s.speed_kmh = NAN;
    telem_serialize(&s, frame);
    assert(telem_validate_frame(&v, frame, &out) == TELEM_VAL_ERR_RANGE);
    assert(v.last_seq == 1U);

    s = make_valid_sample(2U);
    s.rpm = INFINITY;
    telem_serialize(&s, frame);
    assert(telem_validate_frame(&v, frame, &out) == TELEM_VAL_ERR_RANGE);

    s = make_valid_sample(2U);
    s.throttle_pct = -INFINITY;
    telem_serialize(&s, frame);
    assert(telem_validate_frame(&v, frame, &out) == TELEM_VAL_ERR_RANGE);

    s = make_valid_sample(2U);
    s.speed_kmh = 250.5f;
    telem_serialize(&s, frame);
    assert(telem_validate_frame(&v, frame, &out) == TELEM_VAL_ERR_RANGE);

    s = make_valid_sample(2U);
    s.rpm = 9001.0f;
    telem_serialize(&s, frame);
    assert(telem_validate_frame(&v, frame, &out) == TELEM_VAL_ERR_RANGE);

    s = make_valid_sample(2U);
    s.throttle_pct = -0.1f;
    telem_serialize(&s, frame);
    assert(telem_validate_frame(&v, frame, &out) == TELEM_VAL_ERR_RANGE);

    s = make_valid_sample(2U);
    s.brake_cpct = 10001U;
    telem_serialize(&s, frame);
    assert(telem_validate_frame(&v, frame, &out) == TELEM_VAL_ERR_RANGE);

    s = make_valid_sample(2U);
    s.soc_temp_cc = -4001;
    telem_serialize(&s, frame);
    assert(telem_validate_frame(&v, frame, &out) == TELEM_VAL_ERR_RANGE);

    s = make_valid_sample(2U);
    s.soc_temp_cc = 12501;
    telem_serialize(&s, frame);
    assert(telem_validate_frame(&v, frame, &out) == TELEM_VAL_ERR_RANGE);

    assert(v.last_seq == 1U);
    assert(v.range_errors == 9ULL);
    assert(v.total_rx == v.valid_count + v.crc_errors + v.range_errors + v.seq_repeats);
    (void)st;
}

static void test_drive_cycle(void)
{
    telem_sample_t s;
    telem_sample_t out;
    telem_validator_t v;
    uint8_t frame[TELEM_WIRE_SIZE];
    uint32_t tick;

    /* Tick 0: Idle */
    drive_cycle_sample(0U, &s);
    assert(s.seq == 0U);
    assert(s.timestamp_ns == 0ULL);
    assert(s.speed_kmh == 0.0f);
    assert(s.rpm == 800.0f);
    assert(s.throttle_pct == 0.0f);
    assert(s.brake_cpct == 0U);
    assert(s.soc_temp_cc == 4500);

    /* Tick 1250: Mid-Accel (t = 12.50 s, u = 0.5) */
    drive_cycle_sample(1250U, &s);
    assert(fabsf(s.speed_kmh - 50.0f) < 1e-4f);
    assert(fabsf(s.rpm - 2650.0f) < 1e-2f);
    assert(s.throttle_pct == 65.0f);
    assert(s.brake_cpct == 0U);

    /* Tick 2500: Cruise */
    drive_cycle_sample(2500U, &s);
    assert(s.speed_kmh == 100.0f);
    assert(s.rpm == 2400.0f);
    assert(s.throttle_pct == 25.0f);
    assert(s.brake_cpct == 0U);

    /* Tick 4000: Mid-Decel/Brake (t = 40.00 s, u = 0.5) */
    drive_cycle_sample(4000U, &s);
    assert(fabsf(s.speed_kmh - 50.0f) < 1e-4f);
    assert(fabsf(s.rpm - 1600.0f) < 1e-2f);
    assert(s.throttle_pct == 0.0f);
    assert(s.brake_cpct == 4000U);

    /* Tick 4800: Final Idle */
    drive_cycle_sample(4800U, &s);
    assert(s.speed_kmh == 0.0f);
    assert(s.rpm == 800.0f);
    assert(s.throttle_pct == 0.0f);
    assert(s.brake_cpct == 0U);

    /* Tick 5000: Wrap to Idle while seq & timestamp keep advancing */
    drive_cycle_sample(5000U, &s);
    assert(s.seq == 5000U);
    assert(s.timestamp_ns == 50000000000ULL);
    assert(s.speed_kmh == 0.0f);
    assert(s.rpm == 800.0f);
    assert(s.throttle_pct == 0.0f);
    assert(s.brake_cpct == 0U);

    /* Full 5000-tick serialize + validate loop with zero errors */
    telem_validator_init(&v);
    for (tick = 0U; tick < DRIVE_CYCLE_TICKS; ++tick) {
        telem_val_status_t st;
        drive_cycle_sample(tick, &s);
        telem_serialize(&s, frame);
        st = telem_validate_frame(&v, frame, &out);
        assert(st == TELEM_VAL_OK);
        assert(out.seq == tick);
        (void)st;
    }
    assert(v.total_rx == 5000ULL);
    assert(v.valid_count == 5000ULL);
    assert(v.crc_errors == 0ULL);
    assert(v.range_errors == 0ULL);
    assert(v.seq_gaps == 0ULL);
    assert(v.seq_repeats == 0ULL);
}

static void test_thermal_parser(void)
{
    int32_t mc = 0;
    int16_t cc = 0;
    int rc;

    rc = thermal_parse_str("37.28", &mc, &cc);
    assert(rc == 0 && mc == 37280 && cc == 3728);

    rc = thermal_parse_str("45.2 C", &mc, &cc);
    assert(rc == 0 && mc == 45200 && cc == 4520);

    rc = thermal_parse_str("temp=45.2'C\n", &mc, &cc);
    assert(rc == 0 && mc == 45200 && cc == 4520);

    rc = thermal_parse_str("45200\n", &mc, &cc);
    assert(rc == 0 && mc == 45200 && cc == 4520);

    rc = thermal_parse_str("SoC: 51.25 C", &mc, &cc);
    assert(rc == 0 && mc == 51250 && cc == 5125);

    rc = thermal_parse_str("SoC Temp: 45.2 C", &mc, &cc);
    assert(rc == 0 && mc == 45200 && cc == 4520);

    rc = thermal_parse_str("-10.5 C", &mc, &cc);
    assert(rc == 0 && mc == -10500 && cc == -1050);

    rc = thermal_parse_str("45200 mC", &mc, &cc);
    assert(rc == 0 && mc == 45200 && cc == 4520);

    rc = thermal_parse_str("temp=45200", &mc, &cc);
    assert(rc == 0 && mc == 45200 && cc == 4520);

    rc = thermal_parse_str("45.2\xC2\xB0" "C", &mc, &cc);
    assert(rc == 0 && mc == 45200 && cc == 4520);

    rc = thermal_parse_str("45.2 degC", &mc, &cc);
    assert(rc == 0 && mc == 45200 && cc == 4520);

    /* Rounding half away from zero to 0.01 degC */
    rc = thermal_parse_str("45.255 C", &mc, &cc);
    assert(rc == 0 && mc == 45255 && cc == 4526);

    rc = thermal_parse_str("-10.255 C", &mc, &cc);
    assert(rc == 0 && mc == -10255 && cc == -1026);

    rc = thermal_parse_str("45.254 C", &mc, &cc);
    assert(rc == 0 && mc == 45254 && cc == 4525);

    rc = thermal_parse_str("45.2555 C", &mc, &cc);
    assert(rc == 0 && mc == 45256 && cc == 4526);

    /* Exact physical boundaries */
    rc = thermal_parse_str("-40.0 C", &mc, &cc);
    assert(rc == 0 && mc == -40000 && cc == -4000);

    rc = thermal_parse_str("125.0 C", &mc, &cc);
    assert(rc == 0 && mc == 125000 && cc == 12500);

    /* NULL outputs accepted */
    rc = thermal_parse_str("45.2 C", NULL, NULL);
    assert(rc == 0);

    /* Invalid inputs */
    assert(thermal_parse_str(NULL, &mc, &cc) == -1);
    assert(thermal_parse_str("", &mc, &cc) == -1);
    assert(thermal_parse_str("   \t\n", &mc, &cc) == -1);
    assert(thermal_parse_str("abc", &mc, &cc) == -1);
    assert(thermal_parse_str("45:2", &mc, &cc) == -1);
    assert(thermal_parse_str("45.2xyz", &mc, &cc) == -1);
    assert(thermal_parse_str("45.", &mc, &cc) == -1);
    assert(thermal_parse_str(".5 C", &mc, &cc) == -1);
    assert(thermal_parse_str("99999999999999", &mc, &cc) == -1);
    assert(thermal_parse_str("999.9 C", &mc, &cc) == -1);
    assert(thermal_parse_str("-100.0 C", &mc, &cc) == -1);
    assert(thermal_parse_str("-40.001 C", &mc, &cc) == -1);
    assert(thermal_parse_str("125.001 C", &mc, &cc) == -1);
    assert(thermal_parse_str("1000 C", &mc, &cc) == -1);
    (void)rc;
}

static void test_ring_buffer(void)
{
    uint32_t storage[4];
    ring_buf_t rb;
    uint32_t val;
    uint32_t i;
    int rc;

    /* Invalid init parameters */
    assert(ring_buf_init(NULL, storage, 4U, sizeof(uint32_t)) == -1);
    assert(ring_buf_init(&rb, NULL, 4U, sizeof(uint32_t)) == -1);
    assert(ring_buf_init(&rb, storage, 0U, sizeof(uint32_t)) == -1);
    assert(ring_buf_init(&rb, storage, 4U, 0U) == -1);

    /* Init and empty state */
    rc = ring_buf_init(&rb, storage, 4U, sizeof(uint32_t));
    assert(rc == 0);
    assert(ring_buf_capacity(&rb) == 4U);
    assert(ring_buf_count(&rb) == 0U);
    assert(ring_buf_overflows(&rb) == 0ULL);
    assert(ring_buf_is_empty(&rb));
    assert(!ring_buf_is_full(&rb));
    assert(ring_buf_pop(&rb, &val) == -1);

    /* Fill to capacity */
    for (i = 10U; i < 14U; ++i) {
        rc = ring_buf_push(&rb, &i);
        assert(rc == 0);
    }
    assert(ring_buf_is_full(&rb));
    assert(ring_buf_count(&rb) == 4U);
    assert(ring_buf_overflows(&rb) == 0ULL);

    /* Pop FIFO order */
    for (i = 10U; i < 14U; ++i) {
        rc = ring_buf_pop(&rb, &val);
        assert(rc == 0 && val == i);
    }
    assert(ring_buf_is_empty(&rb));

    /* Wraparound across multiple cycles */
    for (i = 0U; i < 10U; ++i) {
        uint32_t x = 100U + i;
        assert(ring_buf_push(&rb, &x) == 0);
        assert(ring_buf_pop(&rb, &val) == 0 && val == x);
    }
    assert(ring_buf_is_empty(&rb));
    assert(ring_buf_overflows(&rb) == 0ULL);

    /* Overwrite oldest on full */
    for (i = 1U; i <= 4U; ++i) {
        assert(ring_buf_push(&rb, &i) == 0);
    }
    val = 5U;
    assert(ring_buf_push(&rb, &val) == 1);
    val = 6U;
    assert(ring_buf_push(&rb, &val) == 1);
    assert(ring_buf_count(&rb) == 4U);
    assert(ring_buf_overflows(&rb) == 2ULL);

    /* Peek from oldest: should be [3, 4, 5, 6] */
    for (i = 0U; i < 4U; ++i) {
        rc = ring_buf_peek(&rb, (size_t)i, &val);
        assert(rc == 0 && val == (i + 3U));
    }
    assert(ring_buf_peek(&rb, 4U, &val) == -1);

    /* Pop remaining [3, 4, 5, 6] */
    for (i = 3U; i <= 6U; ++i) {
        rc = ring_buf_pop(&rb, &val);
        assert(rc == 0 && val == i);
    }
    assert(ring_buf_is_empty(&rb));

    /* Reset clears state and overflow counter */
    val = 42U;
    assert(ring_buf_push(&rb, &val) == 0);
    ring_buf_reset(&rb);
    assert(ring_buf_is_empty(&rb));
    assert(ring_buf_count(&rb) == 0U);
    assert(ring_buf_overflows(&rb) == 0ULL);
    assert(ring_buf_capacity(&rb) == 4U);
    (void)rc;
}

int main(void)
{
    test_crc16();
    test_serialize();
    test_validator();
    test_drive_cycle();
    test_thermal_parser();
    test_ring_buffer();

    printf("All Phase 2 portable tests passed.\n");
    return 0;
}
