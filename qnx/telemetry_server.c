#define _QNX_SOURCE

#include "ring_buffer.h"
#include "serialize.h"
#include "telemetry_ipc.h"
#include "telemetry_types.h"
#include "validator.h"

#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/netmgr.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <time.h>
#include <unistd.h>

#define SERVER_DEFAULT_PRIO      25
#define SERVER_DEFAULT_DIAG_PRIO 10
#define DIAG_RING_CAPACITY       256U

typedef enum {
    DIAG_EVT_PERIODIC = 0,
    DIAG_EVT_FAULT    = 1,
    DIAG_EVT_INFO     = 2
} diag_evt_kind_t;

typedef struct {
    diag_evt_kind_t kind;
    int32_t         status;
    uint32_t        seq;
    uint64_t        total_rx;
    uint64_t        valid_count;
    uint64_t        crc_errors;
    uint64_t        range_errors;
    uint64_t        seq_gaps;
    uint64_t        seq_repeats;
    uint64_t        missing_packets;
} diag_log_entry_t;

typedef struct {
    pthread_mutex_t  mtx;
    pthread_cond_t   cv;
    ring_buf_t       rb;
    diag_log_entry_t storage[DIAG_RING_CAPACITY];
    bool             stop;
    bool             verbose;
} diag_logger_ctx_t;

static volatile sig_atomic_t g_running = 1;

static void handle_signal(int signo)
{
    (void)signo;
    g_running = 0;
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [-p prio] [-l diag_prio] [-n service_name] [-v]\n"
            "  -p prio          Main receive thread SCHED_FIFO priority (1..255, default %d)\n"
            "  -l diag_prio     Diagnostic logger SCHED_FIFO priority (1..255, default %d)\n"
            "  -n service_name  QNX name_attach service name (default %s)\n"
            "  -v               Enable verbose diagnostic logging\n",
            prog,
            SERVER_DEFAULT_PRIO,
            SERVER_DEFAULT_DIAG_PRIO,
            TELEMETRY_SERVICE_NAME);
}

static int parse_prio(const char *str, int *out_prio)
{
    char *end = NULL;
    long v;

    if (str == NULL || str[0] == '\0') {
        return -1;
    }
    errno = 0;
    v = strtol(str, &end, 10);
    if (errno != 0 || end == str || *end != '\0' || v < 1L || v > 255L) {
        return -1;
    }
    *out_prio = (int)v;
    return 0;
}

static const char *val_status_str(int32_t status)
{
    switch ((telem_val_status_t)status) {
    case TELEM_VAL_OK:
        return "OK";
    case TELEM_VAL_SEQ_GAP:
        return "SEQ_GAP";
    case TELEM_VAL_ERR_NULL:
        return "ERR_NULL";
    case TELEM_VAL_ERR_CRC:
        return "ERR_CRC";
    case TELEM_VAL_ERR_RANGE:
        return "ERR_RANGE";
    case TELEM_VAL_ERR_SEQ_REPEAT:
        return "ERR_SEQ_REPEAT";
    default:
        return "UNKNOWN";
    }
}

static void diag_enqueue(diag_logger_ctx_t *ctx, const diag_log_entry_t *entry)
{
    pthread_mutex_lock(&ctx->mtx);
    (void)ring_buf_push(&ctx->rb, entry);
    pthread_cond_signal(&ctx->cv);
    pthread_mutex_unlock(&ctx->mtx);
}

static void *diag_logger_thread(void *arg)
{
    diag_logger_ctx_t *ctx = (diag_logger_ctx_t *)arg;

    for (;;) {
        diag_log_entry_t entry;
        uint64_t dropped = 0U;
        int got = -1;

        pthread_mutex_lock(&ctx->mtx);
        while (ring_buf_is_empty(&ctx->rb) && !ctx->stop) {
            pthread_cond_wait(&ctx->cv, &ctx->mtx);
        }
        if (ring_buf_is_empty(&ctx->rb) && ctx->stop) {
            pthread_mutex_unlock(&ctx->mtx);
            break;
        }
        got = ring_buf_pop(&ctx->rb, &entry);
        dropped = ring_buf_overflows(&ctx->rb);
        /* Unlock mutex BEFORE calling printf/fflush */
        pthread_mutex_unlock(&ctx->mtx);

        if (got != 0) {
            continue;
        }

        if (entry.kind == DIAG_EVT_FAULT) {
            printf("[telemetry_server][FAULT] status=%s (%d) seq=%" PRIu32
                   " total_rx=%" PRIu64 " crc=%" PRIu64 " range=%" PRIu64
                   " gap=%" PRIu64 " rep=%" PRIu64 "\n",
                   val_status_str(entry.status),
                   (int)entry.status,
                   entry.seq,
                   entry.total_rx,
                   entry.crc_errors,
                   entry.range_errors,
                   entry.seq_gaps,
                   entry.seq_repeats);
            fflush(stdout);
        } else if (entry.kind == DIAG_EVT_PERIODIC) {
            if (ctx->verbose || entry.total_rx > 0U) {
                printf("[telemetry_server][1Hz] rx=%" PRIu64 " valid=%" PRIu64
                       " crc=%" PRIu64 " range=%" PRIu64 " gaps=%" PRIu64
                       " missing=%" PRIu64 " repeats=%" PRIu64
                       " log_dropped=%" PRIu64 "\n",
                       entry.total_rx,
                       entry.valid_count,
                       entry.crc_errors,
                       entry.range_errors,
                       entry.seq_gaps,
                       entry.missing_packets,
                       entry.seq_repeats,
                       dropped);
                fflush(stdout);
            }
        } else if (ctx->verbose) {
            printf("[telemetry_server][INFO] total_rx=%" PRIu64
                   " valid=%" PRIu64 " seq=%" PRIu32 "\n",
                   entry.total_rx,
                   entry.valid_count,
                   entry.seq);
            fflush(stdout);
        }
    }

    return NULL;
}

int main(int argc, char *argv[])
{
    int prio = SERVER_DEFAULT_PRIO;
    int diag_prio = SERVER_DEFAULT_DIAG_PRIO;
    const char *service_name = TELEMETRY_SERVICE_NAME;
    bool verbose = false;
    int opt;

    while ((opt = getopt(argc, argv, "p:l:n:vh")) != -1) {
        switch (opt) {
        case 'p':
            if (parse_prio(optarg, &prio) != 0) {
                fprintf(stderr, "Error: -p prio must be 1..255 (got '%s')\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'l':
            if (parse_prio(optarg, &diag_prio) != 0) {
                fprintf(stderr, "Error: -l diag_prio must be 1..255 (got '%s')\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'n':
            if (optarg == NULL || optarg[0] == '\0') {
                fprintf(stderr, "Error: -n service_name must be non-empty\n");
                return EXIT_FAILURE;
            }
            service_name = optarg;
            break;
        case 'v':
            verbose = true;
            break;
        case 'h':
            print_usage(argv[0]);
            return EXIT_SUCCESS;
        default:
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
    }

    /* Set SCHED_FIFO priority on main receive thread */
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    if (sched_setscheduler(0, SCHED_FIFO, &sp) == -1) {
        perror("sched_setscheduler(SCHED_FIFO)");
        return EXIT_FAILURE;
    }

    /* Install SIGINT/SIGTERM handlers without SA_RESTART so MsgReceive gets EINTR */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) == -1 ||
        sigaction(SIGTERM, &sa, NULL) == -1) {
        perror("sigaction");
        return EXIT_FAILURE;
    }

    name_attach_t *attach = name_attach(NULL, service_name, 0);
    if (attach == NULL) {
        perror("name_attach");
        return EXIT_FAILURE;
    }

    diag_logger_ctx_t diag_ctx;
    memset(&diag_ctx, 0, sizeof(diag_ctx));
    diag_ctx.verbose = verbose;
    if (ring_buf_init(&diag_ctx.rb,
                      diag_ctx.storage,
                      DIAG_RING_CAPACITY,
                      sizeof(diag_log_entry_t)) != 0) {
        fprintf(stderr, "Error: ring_buf_init failed\n");
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }

    pthread_mutexattr_t mattr;
    if (pthread_mutexattr_init(&mattr) != 0) {
        perror("pthread_mutexattr_init");
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }
    if (pthread_mutexattr_setprotocol(&mattr, PTHREAD_PRIO_INHERIT) != 0) {
        perror("pthread_mutexattr_setprotocol(PTHREAD_PRIO_INHERIT)");
        pthread_mutexattr_destroy(&mattr);
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }
    if (pthread_mutex_init(&diag_ctx.mtx, &mattr) != 0) {
        perror("pthread_mutex_init");
        pthread_mutexattr_destroy(&mattr);
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }
    pthread_mutexattr_destroy(&mattr);

    if (pthread_cond_init(&diag_ctx.cv, NULL) != 0) {
        perror("pthread_cond_init");
        pthread_mutex_destroy(&diag_ctx.mtx);
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }

    pthread_attr_t tattr;
    if (pthread_attr_init(&tattr) != 0) {
        perror("pthread_attr_init");
        pthread_cond_destroy(&diag_ctx.cv);
        pthread_mutex_destroy(&diag_ctx.mtx);
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }

    struct sched_param diag_sp;
    memset(&diag_sp, 0, sizeof(diag_sp));
    diag_sp.sched_priority = diag_prio;

    if (pthread_attr_setinheritsched(&tattr, PTHREAD_EXPLICIT_SCHED) != 0 ||
        pthread_attr_setschedpolicy(&tattr, SCHED_FIFO) != 0 ||
        pthread_attr_setschedparam(&tattr, &diag_sp) != 0) {
        perror("pthread_attr_setsched*");
        pthread_attr_destroy(&tattr);
        pthread_cond_destroy(&diag_ctx.cv);
        pthread_mutex_destroy(&diag_ctx.mtx);
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }

    pthread_t logger_tid;
    int perr = pthread_create(&logger_tid, &tattr, diag_logger_thread, &diag_ctx);
    pthread_attr_destroy(&tattr);
    if (perr != 0) {
        fprintf(stderr, "pthread_create failed: %s\n", strerror(perr));
        pthread_cond_destroy(&diag_ctx.cv);
        pthread_mutex_destroy(&diag_ctx.mtx);
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }

    /* Arm 1 Hz PULSE_CODE_DIAG_LOG timer on server channel */
    int self_coid = ConnectAttach(ND_LOCAL_NODE, 0, attach->chid, _NTO_SIDE_CHANNEL, 0);
    if (self_coid == -1) {
        perror("ConnectAttach");
        pthread_mutex_lock(&diag_ctx.mtx);
        diag_ctx.stop = true;
        pthread_cond_broadcast(&diag_ctx.cv);
        pthread_mutex_unlock(&diag_ctx.mtx);
        pthread_join(logger_tid, NULL);
        pthread_cond_destroy(&diag_ctx.cv);
        pthread_mutex_destroy(&diag_ctx.mtx);
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }

    struct sigevent diag_ev;
    memset(&diag_ev, 0, sizeof(diag_ev));
    SIGEV_PULSE_INIT(&diag_ev, self_coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_CODE_DIAG_LOG, 0);

    timer_t diag_timer;
    if (timer_create(CLOCK_MONOTONIC, &diag_ev, &diag_timer) == -1) {
        perror("timer_create");
        ConnectDetach(self_coid);
        pthread_mutex_lock(&diag_ctx.mtx);
        diag_ctx.stop = true;
        pthread_cond_broadcast(&diag_ctx.cv);
        pthread_mutex_unlock(&diag_ctx.mtx);
        pthread_join(logger_tid, NULL);
        pthread_cond_destroy(&diag_ctx.cv);
        pthread_mutex_destroy(&diag_ctx.mtx);
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }

    struct itimerspec diag_its;
    memset(&diag_its, 0, sizeof(diag_its));
    diag_its.it_value.tv_sec = 1;
    diag_its.it_value.tv_nsec = 0;
    diag_its.it_interval.tv_sec = 1;
    diag_its.it_interval.tv_nsec = 0;
    if (timer_settime(diag_timer, 0, &diag_its, NULL) == -1) {
        perror("timer_settime");
        timer_delete(diag_timer);
        ConnectDetach(self_coid);
        pthread_mutex_lock(&diag_ctx.mtx);
        diag_ctx.stop = true;
        pthread_cond_broadcast(&diag_ctx.cv);
        pthread_mutex_unlock(&diag_ctx.mtx);
        pthread_join(logger_tid, NULL);
        pthread_cond_destroy(&diag_ctx.cv);
        pthread_mutex_destroy(&diag_ctx.mtx);
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }

    if (verbose) {
        printf("telemetry_server started: service='%s' prio=%d diag_prio=%d\n",
               service_name, prio, diag_prio);
        fflush(stdout);
    }

    telem_validator_t validator;
    telem_validator_init(&validator);

    telem_sample_t latest_sample;
    memset(&latest_sample, 0, sizeof(latest_sample));
    uint8_t has_latest = 0U;

    uint64_t io_connect_count = 0U;
    uint64_t unsupported_msg_count = 0U;
    uint64_t pulse_count = 0U;

    while (g_running) {
        telem_server_msg_t msg;
        struct _msg_info info;
        int rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), &info);

        if (rcvid == -1) {
            if (errno == EINTR) {
                if (!g_running) {
                    break;
                }
                continue;
            }
            perror("MsgReceive");
            break;
        }

        if (rcvid == 0) {
            pulse_count++;
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(msg.pulse.scoid);
            } else if (msg.pulse.code == PULSE_CODE_DIAG_LOG) {
                diag_log_entry_t entry;
                memset(&entry, 0, sizeof(entry));
                entry.kind = DIAG_EVT_PERIODIC;
                entry.total_rx = validator.total_rx;
                entry.valid_count = validator.valid_count;
                entry.crc_errors = validator.crc_errors;
                entry.range_errors = validator.range_errors;
                entry.seq_gaps = validator.seq_gaps;
                entry.seq_repeats = validator.seq_repeats;
                entry.missing_packets = validator.missing_packets;
                diag_enqueue(&diag_ctx, &entry);
            } else {
                /* Includes _PULSE_CODE_UNBLOCK and any other pulse */
            }
            continue;
        }

        if (info.msglen < (int)sizeof(msg.hdr.type)) {
            MsgError(rcvid, EBADMSG);
            continue;
        }

        if (msg.hdr.type == _IO_CONNECT) {
            io_connect_count++;
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }

        if (msg.hdr.type < 512U) {
            unsupported_msg_count++;
            MsgError(rcvid, ENOSYS);
            continue;
        }

        if (msg.hdr.type == MSG_TYPE_SAMPLE) {
            if (info.msglen < (int)sizeof(telem_msg_sample_req_t)) {
                MsgError(rcvid, EBADMSG);
                continue;
            }

            telem_sample_t sample = {0};
            telem_msg_sample_resp_t resp = {0};
            telem_val_status_t status = telem_validate_frame(
                &validator, msg.sample_req.frame, &sample);

            resp.status = (int32_t)status;
            resp.seq = (status == TELEM_VAL_ERR_CRC) ? 0U : sample.seq;

            if (status == TELEM_VAL_OK || status == TELEM_VAL_SEQ_GAP) {
                latest_sample = sample;
                has_latest = 1U;
            }

            if (status != TELEM_VAL_OK) {
                diag_log_entry_t entry;
                memset(&entry, 0, sizeof(entry));
                entry.kind = DIAG_EVT_FAULT;
                entry.status = (int32_t)status;
                entry.seq = resp.seq;
                entry.total_rx = validator.total_rx;
                entry.valid_count = validator.valid_count;
                entry.crc_errors = validator.crc_errors;
                entry.range_errors = validator.range_errors;
                entry.seq_gaps = validator.seq_gaps;
                entry.seq_repeats = validator.seq_repeats;
                entry.missing_packets = validator.missing_packets;
                diag_enqueue(&diag_ctx, &entry);
            }

            MsgReply(rcvid, EOK, &resp, sizeof(resp));
        } else if (msg.hdr.type == MSG_TYPE_QUERY) {
            telem_msg_query_resp_t resp;
            memset(&resp, 0, sizeof(resp));
            resp.total_rx = validator.total_rx;
            resp.valid_count = validator.valid_count;
            resp.crc_errors = validator.crc_errors;
            resp.range_errors = validator.range_errors;
            resp.seq_gaps = validator.seq_gaps;
            resp.seq_repeats = validator.seq_repeats;
            resp.io_connect_count = io_connect_count;
            resp.unsupported_msg_count = unsupported_msg_count;
            resp.pulse_count = pulse_count;
            resp.has_latest = has_latest;
            if (has_latest != 0U) {
                resp.latest_sample = latest_sample;
            }
            MsgReply(rcvid, EOK, &resp, sizeof(resp));
        } else if (msg.hdr.type == MSG_TYPE_SHUTDOWN) {
            MsgReply(rcvid, EOK, NULL, 0);
            g_running = 0;
            break;
        } else {
            unsupported_msg_count++;
            MsgError(rcvid, ENOSYS);
        }
    }

    /* Stop 1 Hz diagnostic timer */
    struct itimerspec disarm;
    memset(&disarm, 0, sizeof(disarm));
    timer_settime(diag_timer, 0, &disarm, NULL);
    timer_delete(diag_timer);
    ConnectDetach(self_coid);

    /* Signal logger thread to drain and exit */
    pthread_mutex_lock(&diag_ctx.mtx);
    diag_ctx.stop = true;
    pthread_cond_broadcast(&diag_ctx.cv);
    pthread_mutex_unlock(&diag_ctx.mtx);

    pthread_join(logger_tid, NULL);
    pthread_cond_destroy(&diag_ctx.cv);
    pthread_mutex_destroy(&diag_ctx.mtx);

    name_detach(attach, 0);

    if (verbose) {
        printf("telemetry_server stopped cleanly (total_rx=%" PRIu64 ")\n",
               validator.total_rx);
    }

    return EXIT_SUCCESS;
}
