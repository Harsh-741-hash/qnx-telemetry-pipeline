#define _QNX_SOURCE

#include "drive_cycle.h"
#include "ring_buffer.h"
#include "serialize.h"
#include "telemetry_ipc.h"
#include "telemetry_types.h"
#include "thermal_parser.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/mman.h>
#include <sys/netmgr.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <time.h>
#include <unistd.h>

#define SENSOR_DEFAULT_PRIO         30
#define SENSOR_DEFAULT_DURATION_S   50L
#define SENSOR_DEFAULT_CSV          "sensor_log.csv"
#define SENSOR_DEFAULT_FAULT_MODE   0
#define SENSOR_DEFAULT_THERMAL_PATH "/dev/thermal"
#define SENSOR_PERIOD_NS            10000000ULL
#define SENSOR_CONNECT_RETRIES      20
#define SENSOR_CONNECT_RETRY_MS     100L
#define NS_PER_SEC                  1000000000ULL

typedef struct {
    uint64_t tick;
    uint32_t seq;
    uint64_t t_wake_ns;
    uint64_t period_ns;
    int64_t  jitter_ns;
    uint64_t msgsend_rtt_ns;
    int32_t  server_status;
    uint8_t  thermal_valid;
    int16_t  soc_temp_cc;
} sensor_tick_record_t;

static volatile sig_atomic_t g_running = 1;

static void handle_signal(int signo)
{
    (void)signo;
    g_running = 0;
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [-p prio] [-d duration_s] [-o csv_path] [-f fault_mode]\n"
            "          [-t thermal_path] [-n service_name] [-q]\n"
            "  -p prio          SCHED_FIFO priority (1..255, default %d)\n"
            "  -d duration_s    Run duration in seconds (> 0, default %ld)\n"
            "  -o csv_path      Output CSV path (default %s)\n"
            "  -f fault_mode    Fault injection mode 0..4 (default %d)\n"
            "                   0=none, 1=bad_crc, 2=seq_gap, 3=seq_repeat, 4=range/NaN\n"
            "  -t thermal_path  Thermal device path (default %s)\n"
            "  -n service_name  QNX service name (default %s)\n"
            "  -q               Quiet mode (suppress startup/summary stdout)\n",
            prog,
            SENSOR_DEFAULT_PRIO,
            SENSOR_DEFAULT_DURATION_S,
            SENSOR_DEFAULT_CSV,
            SENSOR_DEFAULT_FAULT_MODE,
            SENSOR_DEFAULT_THERMAL_PATH,
            TELEMETRY_SERVICE_NAME);
}

static int parse_i64_range(const char *str, int64_t min_val, int64_t max_val, int64_t *out_val)
{
    char *end = NULL;
    long long v;

    if (str == NULL || str[0] == '\0') {
        return -1;
    }
    errno = 0;
    v = strtoll(str, &end, 10);
    if (errno != 0 || end == str || *end != '\0' || v < min_val || v > max_val) {
        return -1;
    }
    *out_val = (int64_t)v;
    return 0;
}

static uint64_t timespec_to_ns(const struct timespec *ts)
{
    return (uint64_t)ts->tv_sec * NS_PER_SEC + (uint64_t)ts->tv_nsec;
}

static int cmp_u64(const void *a, const void *b)
{
    const uint64_t va = *(const uint64_t *)a;
    const uint64_t vb = *(const uint64_t *)b;
    if (va < vb) {
        return -1;
    }
    if (va > vb) {
        return 1;
    }
    return 0;
}

static size_t pct_index(size_t count, double pct)
{
    size_t idx;
    if (count == 0U) {
        return 0U;
    }
    idx = (size_t)((pct / 100.0) * (double)(count - 1U) + 0.5);
    if (idx >= count) {
        idx = count - 1U;
    }
    return idx;
}

int main(int argc, char *argv[])
{
    int prio = SENSOR_DEFAULT_PRIO;
    int64_t duration_s = (int64_t)SENSOR_DEFAULT_DURATION_S;
    const char *csv_path = SENSOR_DEFAULT_CSV;
    int fault_mode = SENSOR_DEFAULT_FAULT_MODE;
    const char *thermal_path = SENSOR_DEFAULT_THERMAL_PATH;
    const char *service_name = TELEMETRY_SERVICE_NAME;
    bool quiet = false;
    int opt;

    while ((opt = getopt(argc, argv, "p:d:o:f:t:n:qh")) != -1) {
        switch (opt) {
        case 'p': {
            int64_t p = 0;
            if (parse_i64_range(optarg, 1, 255, &p) != 0) {
                fprintf(stderr, "Error: -p prio must be 1..255 (got '%s')\n", optarg);
                return EXIT_FAILURE;
            }
            prio = (int)p;
            break;
        }
        case 'd':
            if (parse_i64_range(optarg, 1, 864000, &duration_s) != 0) {
                fprintf(stderr, "Error: -d duration_s must be > 0 (got '%s')\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'o':
            if (optarg == NULL || optarg[0] == '\0') {
                fprintf(stderr, "Error: -o csv_path must be non-empty\n");
                return EXIT_FAILURE;
            }
            csv_path = optarg;
            break;
        case 'f': {
            int64_t fm = 0;
            if (parse_i64_range(optarg, 0, 4, &fm) != 0) {
                fprintf(stderr, "Error: -f fault_mode must be 0..4 (got '%s')\n", optarg);
                return EXIT_FAILURE;
            }
            fault_mode = (int)fm;
            break;
        }
        case 't':
            if (optarg == NULL || optarg[0] == '\0') {
                fprintf(stderr, "Error: -t thermal_path must be non-empty\n");
                return EXIT_FAILURE;
            }
            thermal_path = optarg;
            break;
        case 'n':
            if (optarg == NULL || optarg[0] == '\0') {
                fprintf(stderr, "Error: -n service_name must be non-empty\n");
                return EXIT_FAILURE;
            }
            service_name = optarg;
            break;
        case 'q':
            quiet = true;
            break;
        case 'h':
            print_usage(argv[0]);
            return EXIT_SUCCESS;
        default:
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
    }

    if (duration_s <= 0) {
        fprintf(stderr, "Error: duration_s must be > 0\n");
        return EXIT_FAILURE;
    }

    uint64_t total_ticks_u64 = (uint64_t)duration_s * (uint64_t)DRIVE_CYCLE_HZ;
    if (total_ticks_u64 == 0U ||
        total_ticks_u64 > (uint64_t)(SIZE_MAX / sizeof(sensor_tick_record_t))) {
        fprintf(stderr, "Error: duration_s too large for RAM ring buffer\n");
        return EXIT_FAILURE;
    }
    size_t total_ticks = (size_t)total_ticks_u64;

    /* Set SCHED_FIFO priority before RT setup */
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    if (sched_setscheduler(0, SCHED_FIFO, &sp) == -1) {
        perror("sched_setscheduler(SCHED_FIFO)");
        return EXIT_FAILURE;
    }

    /* Pre-allocate RAM ring buffer backing storage BEFORE mlockall */
    sensor_tick_record_t *records = calloc(total_ticks, sizeof(sensor_tick_record_t));
    if (records == NULL) {
        perror("calloc records");
        return EXIT_FAILURE;
    }

    ring_buf_t rb;
    if (ring_buf_init(&rb, records, total_ticks, sizeof(sensor_tick_record_t)) != 0) {
        fprintf(stderr, "Error: ring_buf_init failed\n");
        free(records);
        return EXIT_FAILURE;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) == -1 ||
        sigaction(SIGTERM, &sa, NULL) == -1) {
        perror("sigaction");
        free(records);
        return EXIT_FAILURE;
    }

    /* Connect to telemetry_server with bounded retries before entering RT loop */
    int srv_coid = -1;
    for (int attempt = 0; attempt < SENSOR_CONNECT_RETRIES; ++attempt) {
        srv_coid = name_open(service_name, 0);
        if (srv_coid != -1) {
            break;
        }
        if (!g_running) {
            break;
        }
        struct timespec retry_ts;
        retry_ts.tv_sec = 0;
        retry_ts.tv_nsec = SENSOR_CONNECT_RETRY_MS * 1000000L;
        nanosleep(&retry_ts, NULL);
    }
    if (srv_coid == -1) {
        perror("name_open(telemetry_server)");
        free(records);
        return EXIT_FAILURE;
    }

    if (mlockall(MCL_CURRENT | MCL_FUTURE) == -1) {
        perror("mlockall");
        name_close(srv_coid);
        free(records);
        return EXIT_FAILURE;
    }

    int chid = ChannelCreate(0);
    if (chid == -1) {
        perror("ChannelCreate");
        name_close(srv_coid);
        free(records);
        return EXIT_FAILURE;
    }

    int pulse_coid = ConnectAttach(ND_LOCAL_NODE, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (pulse_coid == -1) {
        perror("ConnectAttach");
        ChannelDestroy(chid);
        name_close(srv_coid);
        free(records);
        return EXIT_FAILURE;
    }

    struct sigevent ev;
    memset(&ev, 0, sizeof(ev));
    SIGEV_PULSE_INIT(&ev, pulse_coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_CODE_TICK, 0);

    timer_t timerid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timerid) == -1) {
        perror("timer_create");
        ConnectDetach(pulse_coid);
        ChannelDestroy(chid);
        name_close(srv_coid);
        free(records);
        return EXIT_FAILURE;
    }

    if (!quiet) {
        printf("sensor_node starting: service='%s' prio=%d duration_s=%" PRId64
               " ticks=%zu fault_mode=%d thermal='%s' csv='%s'\n",
               service_name,
               prio,
               duration_s,
               total_ticks,
               fault_mode,
               thermal_path,
               csv_path);
        fflush(stdout);
    }

    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = 0;
    its.it_value.tv_nsec = (long)SENSOR_PERIOD_NS;
    its.it_interval.tv_sec = 0;
    its.it_interval.tv_nsec = (long)SENSOR_PERIOD_NS;

    struct timespec ts_start;
    if (clock_gettime(CLOCK_MONOTONIC, &ts_start) == -1) {
        perror("clock_gettime start");
        timer_delete(timerid);
        ConnectDetach(pulse_coid);
        ChannelDestroy(chid);
        name_close(srv_coid);
        free(records);
        return EXIT_FAILURE;
    }

    uint64_t t_start_ns = timespec_to_ns(&ts_start);
    uint64_t t_prev_ns = t_start_ns;

    if (timer_settime(timerid, 0, &its, NULL) == -1) {
        perror("timer_settime");
        timer_delete(timerid);
        ConnectDetach(pulse_coid);
        ChannelDestroy(chid);
        name_close(srv_coid);
        free(records);
        return EXIT_FAILURE;
    }

    uint32_t seq_offset = 0U;
    uint32_t prev_sent_seq = 0U;
    bool has_prev_seq = false;
    int16_t cached_soc_temp_cc = 0;
    uint8_t cached_thermal_valid = 0U;
    int loop_err = 0;

    /* Real-time 100 Hz timed loop:
     * ZERO printf/stdio, ZERO malloc/free, ZERO file I/O anywhere in loop.
     */
    uint64_t tick = 0U;
    while (tick < total_ticks_u64 && g_running) {
        struct _pulse pulse;
        int rc = MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL);
        if (rc == -1) {
            if (errno == EINTR) {
                if (!g_running) {
                    break;
                }
                continue;
            }
            loop_err = errno;
            break;
        }
        if (pulse.code != PULSE_CODE_TICK) {
            continue;
        }

        struct timespec ts_wake;
        if (clock_gettime(CLOCK_MONOTONIC, &ts_wake) == -1) {
            loop_err = errno;
            break;
        }

        uint64_t t_wake_ns = timespec_to_ns(&ts_wake);
        uint64_t meas_period_ns = t_wake_ns - t_prev_ns;
        uint64_t t_expected_ns = t_start_ns + (tick + 1ULL) * SENSOR_PERIOD_NS;
        int64_t jitter_ns = (int64_t)t_wake_ns - (int64_t)t_expected_ns;
        t_prev_ns = t_wake_ns;

        telem_sample_t sample;
        drive_cycle_sample((uint32_t)tick, &sample);
        sample.timestamp_ns = t_wake_ns;

        if (cached_thermal_valid != 0U) {
            sample.soc_temp_cc = cached_soc_temp_cc;
            sample.flags |= TELEM_FLAG_THERMAL_VALID;
        }

        if (fault_mode == 2 && tick > 0U && (tick % 50ULL) == 0ULL) {
            seq_offset += 3U;
            sample.flags |= TELEM_FLAG_FAULT_INJECTED;
        }

        sample.seq = (uint32_t)tick + seq_offset;

        if (fault_mode == 3 && tick > 0U && (tick % 50ULL) == 0ULL && has_prev_seq) {
            sample.seq = prev_sent_seq;
            sample.flags |= TELEM_FLAG_FAULT_INJECTED;
        } else if (fault_mode == 4 && tick > 0U && (tick % 50ULL) == 0ULL) {
            if ((tick % 100ULL) == 50ULL) {
                sample.speed_kmh = (float)NAN;
            } else {
                sample.rpm = 15000.0f;
            }
            sample.flags |= TELEM_FLAG_FAULT_INJECTED;
        } else if (fault_mode == 1 && tick > 0U && (tick % 50ULL) == 0ULL) {
            sample.flags |= TELEM_FLAG_FAULT_INJECTED;
        }

        telem_msg_sample_req_t req;
        telem_msg_sample_resp_t resp;
        memset(&req, 0, sizeof(req));
        memset(&resp, 0, sizeof(resp));
        req.hdr.type = MSG_TYPE_SAMPLE;
        (void)telem_serialize(&sample, req.frame);

        if (fault_mode == 1 && tick > 0U && (tick % 50ULL) == 0ULL) {
            req.frame[TELEM_WIRE_SIZE - 1U] ^= 0xFFU;
        }

        prev_sent_seq = sample.seq;
        has_prev_seq = true;

        struct timespec ts_send0;
        struct timespec ts_send1;
        clock_gettime(CLOCK_MONOTONIC, &ts_send0);
        int send_rc = MsgSend(srv_coid, &req, sizeof(req), &resp, sizeof(resp));
        clock_gettime(CLOCK_MONOTONIC, &ts_send1);

        if (send_rc == -1) {
            loop_err = errno;
            break;
        }

        uint64_t msgsend_rtt_ns = timespec_to_ns(&ts_send1) - timespec_to_ns(&ts_send0);

        if ((tick % 100ULL) == 0ULL) {
            uint8_t new_valid = 0U;
            int tfd = open(thermal_path, O_RDONLY);
            if (tfd >= 0) {
                char tbuf[128];
                size_t total_read = 0U;
                while (total_read < sizeof(tbuf) - 1U) {
                    ssize_t nr = read(tfd, tbuf + total_read, (sizeof(tbuf) - 1U) - total_read);
                    if (nr > 0) {
                        total_read += (size_t)nr;
                    } else if (nr == -1 && errno == EINTR) {
                        continue;
                    } else {
                        break;
                    }
                }
                close(tfd);
                if (total_read > 0U) {
                    tbuf[total_read] = '\0';
                    int16_t parsed_cc = 0;
                    if (thermal_parse_str(tbuf, NULL, &parsed_cc) == 0) {
                        cached_soc_temp_cc = parsed_cc;
                        new_valid = 1U;
                    }
                }
            }
            cached_thermal_valid = new_valid;
        }

        sensor_tick_record_t rec;
        rec.tick = tick;
        rec.seq = sample.seq;
        rec.t_wake_ns = t_wake_ns;
        rec.period_ns = meas_period_ns;
        rec.jitter_ns = jitter_ns;
        rec.msgsend_rtt_ns = msgsend_rtt_ns;
        rec.server_status = resp.status;
        rec.thermal_valid = cached_thermal_valid;
        rec.soc_temp_cc = cached_soc_temp_cc;
        (void)ring_buf_push(&rb, &rec);
        ++tick;
    }

    struct itimerspec disarm;
    memset(&disarm, 0, sizeof(disarm));
    timer_settime(timerid, 0, &disarm, NULL);
    timer_delete(timerid);
    ConnectDetach(pulse_coid);
    ChannelDestroy(chid);
    name_close(srv_coid);


    if (loop_err != 0) {
        fprintf(stderr, "Error in sensor_node RT loop after %zu ticks: %s\n",
                ring_buf_count(&rb), strerror(loop_err));
        free(records);
        return EXIT_FAILURE;
    }

    size_t captured = ring_buf_count(&rb);
    FILE *fp = fopen(csv_path, "w");
    if (fp == NULL) {
        perror("fopen csv_path");
        free(records);
        return EXIT_FAILURE;
    }

    fprintf(fp,
            "tick,seq,t_wake_ns,period_ns,jitter_ns,"
            "msgsend_rtt_ns,server_status,thermal_valid,soc_temp_c\n");

    for (size_t i = 0U; i < captured; ++i) {
        sensor_tick_record_t rec;
        if (ring_buf_peek(&rb, i, &rec) == 0) {
            fprintf(fp,
                    "%" PRIu64 ",%" PRIu32 ",%" PRIu64 ",%" PRIu64 ",%" PRId64
                    ",%" PRIu64 ",%" PRId32 ",%u,%.2f\n",
                    rec.tick,
                    rec.seq,
                    rec.t_wake_ns,
                    rec.period_ns,
                    rec.jitter_ns,
                    rec.msgsend_rtt_ns,
                    rec.server_status,
                    (unsigned)rec.thermal_valid,
                    (double)rec.soc_temp_cc / 100.0);
        }
    }

    if (fclose(fp) != 0) {
        perror("fclose csv_path");
        free(records);
        return EXIT_FAILURE;
    }

    if (!quiet && captured > 0U) {
        size_t j_start = (captured > 1U) ? 1U : 0U;
        size_t j_total = captured - j_start;
        uint64_t *abs_jit = malloc(j_total * sizeof(uint64_t));
        uint64_t *rtts = malloc(captured * sizeof(uint64_t));
        size_t non_ok_count = 0U;
        size_t thermal_ok_count = 0U;

        if (abs_jit != NULL && rtts != NULL) {
            size_t j_idx = 0U;
            for (size_t i = 0U; i < captured; ++i) {
                sensor_tick_record_t rec;
                (void)ring_buf_pop(&rb, &rec);
                if (i >= j_start) {
                    int64_t j = rec.jitter_ns;
                    abs_jit[j_idx++] = (j >= 0) ? (uint64_t)j : (uint64_t)(-(j + 1)) + 1ULL;
                }
                rtts[i] = rec.msgsend_rtt_ns;
                if (rec.server_status != 0) {
                    non_ok_count++;
                }
                if (rec.thermal_valid != 0U) {
                    thermal_ok_count++;
                }
            }

            qsort(abs_jit, j_total, sizeof(uint64_t), cmp_u64);
            qsort(rtts, captured, sizeof(uint64_t), cmp_u64);

            size_t ji50 = pct_index(j_total, 50.0);
            size_t ji99 = pct_index(j_total, 99.0);
            size_t i50 = pct_index(captured, 50.0);
            size_t i99 = pct_index(captured, 99.0);

            printf("sensor_node complete: ticks=%zu fault_mode=%d non_ok=%zu"
                   " thermal_valid_ticks=%zu csv='%s'\n",
                   captured, fault_mode, non_ok_count, thermal_ok_count, csv_path);
            printf("  |jitter| ns : p50=%" PRIu64 " p99=%" PRIu64 " max=%" PRIu64 "\n",
                   abs_jit[ji50], abs_jit[ji99], abs_jit[j_total - 1U]);
            printf("  MsgSend RTT : p50=%" PRIu64 " p99=%" PRIu64 " max=%" PRIu64 " ns\n",
                   rtts[i50], rtts[i99], rtts[captured - 1U]);
        } else {
            printf("sensor_node complete: ticks=%zu csv='%s'\n", captured, csv_path);
        }

        free(abs_jit);
        free(rtts);
    }

    free(records);
    return EXIT_SUCCESS;
}
