#define _QNX_SOURCE

#include "telemetry_ipc.h"
#include "telemetry_types.h"

#include <errno.h>
#include <inttypes.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <time.h>
#include <unistd.h>

#define DASH_DEFAULT_PRIO        10
#define DASH_DEFAULT_INTERVAL_MS 1000L
#define DASH_DEFAULT_COUNT       0L

static volatile sig_atomic_t g_running = 1;

static void handle_signal(int signo)
{
    (void)signo;
    g_running = 0;
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [-p prio] [-i interval_ms] [-c count] [-n service_name] [-S]\n"
            "  -p prio          SCHED_FIFO priority (1..255, default %d)\n"
            "  -i interval_ms   Poll interval in milliseconds (> 0, default %ld)\n"
            "  -c count         Number of queries (0 = infinite, default %ld)\n"
            "  -n service_name  QNX service name (default %s)\n"
            "  -S               Send MSG_TYPE_SHUTDOWN to telemetry_server and exit\n",
            prog,
            DASH_DEFAULT_PRIO,
            DASH_DEFAULT_INTERVAL_MS,
            DASH_DEFAULT_COUNT,
            TELEMETRY_SERVICE_NAME);
}

static int parse_i64_min(const char *str, int64_t min_val, int64_t *out_val)
{
    char *end = NULL;
    long long v;

    if (str == NULL || str[0] == '\0') {
        return -1;
    }
    errno = 0;
    v = strtoll(str, &end, 10);
    if (errno != 0 || end == str || *end != '\0' || v < min_val) {
        return -1;
    }
    *out_val = (int64_t)v;
    return 0;
}

int main(int argc, char *argv[])
{
    int prio = DASH_DEFAULT_PRIO;
    int64_t interval_ms = (int64_t)DASH_DEFAULT_INTERVAL_MS;
    int64_t count = (int64_t)DASH_DEFAULT_COUNT;
    const char *service_name = TELEMETRY_SERVICE_NAME;
    bool shutdown_cmd = false;
    int opt;

    while ((opt = getopt(argc, argv, "p:i:c:n:Sh")) != -1) {
        switch (opt) {
        case 'p': {
            int64_t p = 0;
            if (parse_i64_min(optarg, 1, &p) != 0 || p > 255) {
                fprintf(stderr, "Error: -p prio must be 1..255 (got '%s')\n", optarg);
                return EXIT_FAILURE;
            }
            prio = (int)p;
            break;
        }
        case 'i':
            if (parse_i64_min(optarg, 1, &interval_ms) != 0) {
                fprintf(stderr, "Error: -i interval_ms must be > 0 (got '%s')\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'c':
            if (parse_i64_min(optarg, 0, &count) != 0) {
                fprintf(stderr, "Error: -c count must be >= 0 (got '%s')\n", optarg);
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
        case 'S':
            shutdown_cmd = true;
            break;
        case 'h':
            print_usage(argv[0]);
            return EXIT_SUCCESS;
        default:
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
    }

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    if (sched_setscheduler(0, SCHED_FIFO, &sp) == -1) {
        perror("sched_setscheduler(SCHED_FIFO)");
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
        return EXIT_FAILURE;
    }

    int coid = name_open(service_name, 0);
    if (coid == -1) {
        perror("name_open");
        return EXIT_FAILURE;
    }

    if (shutdown_cmd) {
        telem_msg_hdr_t req;
        memset(&req, 0, sizeof(req));
        req.type = MSG_TYPE_SHUTDOWN;
        if (MsgSend(coid, &req, sizeof(req), NULL, 0) == -1) {
            perror("MsgSend(MSG_TYPE_SHUTDOWN)");
            name_close(coid);
            return EXIT_FAILURE;
        }
        name_close(coid);
        printf("Sent MSG_TYPE_SHUTDOWN to '%s'\n", service_name);
        return EXIT_SUCCESS;
    }

    telem_msg_query_req_t qreq;
    memset(&qreq, 0, sizeof(qreq));
    qreq.hdr.type = MSG_TYPE_QUERY;

    int exit_code = EXIT_SUCCESS;
    int64_t iter = 0;

    while (g_running && (count == 0 || iter < count)) {
        telem_msg_query_resp_t resp;
        memset(&resp, 0, sizeof(resp));

        if (MsgSend(coid, &qreq, sizeof(qreq), &resp, sizeof(resp)) == -1) {
            if (errno == EINTR && !g_running) {
                break;
            }
            perror("MsgSend(MSG_TYPE_QUERY)");
            exit_code = EXIT_FAILURE;
            break;
        }

        printf("rx=%" PRIu64 " valid=%" PRIu64 " crc_err=%" PRIu64
               " range_err=%" PRIu64 " seq_gap=%" PRIu64 " seq_rep=%" PRIu64
               " io_conn=%" PRIu64 " unsup=%" PRIu64 " pulses=%" PRIu64,
               resp.total_rx,
               resp.valid_count,
               resp.crc_errors,
               resp.range_errors,
               resp.seq_gaps,
               resp.seq_repeats,
               resp.io_connect_count,
               resp.unsupported_msg_count,
               resp.pulse_count);

        if (resp.has_latest != 0U) {
            unsigned th_valid =
                ((resp.latest_sample.flags & TELEM_FLAG_THERMAL_VALID) != 0U) ? 1U : 0U;
            printf(" | seq=%" PRIu32 " speed=%.2f km/h rpm=%.1f thr=%.1f%%"
                   " brk=%.2f%% temp=%.2f C (th_valid=%u)\n",
                   resp.latest_sample.seq,
                   (double)resp.latest_sample.speed_kmh,
                   (double)resp.latest_sample.rpm,
                   (double)resp.latest_sample.throttle_pct,
                   (double)resp.latest_sample.brake_cpct / 100.0,
                   (double)resp.latest_sample.soc_temp_cc / 100.0,
                   th_valid);
        } else {
            printf(" | latest=none\n");
        }
        fflush(stdout);

        iter++;
        if (count != 0 && iter >= count) {
            break;
        }

        struct timespec req_ts;
        req_ts.tv_sec = (time_t)(interval_ms / 1000);
        req_ts.tv_nsec = (long)((interval_ms % 1000) * 1000000L);
        if (nanosleep(&req_ts, NULL) == -1 && errno == EINTR && !g_running) {
            break;
        }
    }

    name_close(coid);
    return exit_code;
}
