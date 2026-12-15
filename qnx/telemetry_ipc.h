#ifndef QNX_TELEMETRY_IPC_H
#define QNX_TELEMETRY_IPC_H

#include "telemetry_types.h"

#include <stdint.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

#define TELEMETRY_SERVICE_NAME "telemetry_server"

/* Custom message types strictly above QNX _IO_MAX (511) */
#define MSG_TYPE_SAMPLE   512U
#define MSG_TYPE_QUERY    513U
#define MSG_TYPE_SHUTDOWN 514U

/* Pulse codes */
#define PULSE_CODE_TICK     (_PULSE_CODE_MINAVAIL + 0)
#define PULSE_CODE_DIAG_LOG (_PULSE_CODE_MINAVAIL + 1)

typedef struct {
    uint16_t type;
    uint16_t subtype;
} telem_msg_hdr_t;

typedef struct {
    telem_msg_hdr_t hdr;
    uint8_t         frame[TELEM_WIRE_SIZE];
} telem_msg_sample_req_t;

typedef struct {
    int32_t  status;
    uint32_t seq;
} telem_msg_sample_resp_t;

typedef struct {
    telem_msg_hdr_t hdr;
} telem_msg_query_req_t;

typedef struct {
    uint64_t       total_rx;
    uint64_t       valid_count;
    uint64_t       crc_errors;
    uint64_t       range_errors;
    uint64_t       seq_gaps;
    uint64_t       seq_repeats;
    uint64_t       io_connect_count;
    uint64_t       unsupported_msg_count;
    uint64_t       pulse_count;
    uint8_t        has_latest;
    uint8_t        reserved[7];
    telem_sample_t latest_sample;
} telem_msg_query_resp_t;

typedef union {
    struct _pulse          pulse;
    telem_msg_hdr_t        hdr;
    telem_msg_sample_req_t sample_req;
    telem_msg_query_req_t  query_req;
} telem_server_msg_t;

#endif /* QNX_TELEMETRY_IPC_H */
