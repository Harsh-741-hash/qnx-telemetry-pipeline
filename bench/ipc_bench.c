#define _QNX_SOURCE

#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <time.h>
#include <unistd.h>

#define IPC_BENCH_SRV_NAME   "ipc_bench_srv"
#define IPC_DEFAULT_ITERS    10000L
#define IPC_WARMUP_ITERS     100L
#define IPC_DEFAULT_PRIO     25
#define IPC_DEFAULT_OUT      "ipc_bench.csv"
#define IPC_MSG_PING         512U
#define IPC_MSG_STOP         513U
#define NS_PER_SEC           1000000000ULL

typedef struct {
    uint16_t type;
    uint16_t subtype;
} ipc_hdr_t;

typedef struct {
    ipc_hdr_t hdr;
    uint32_t  seq;
    uint64_t  payload;
} ipc_ping_req_t;

typedef struct {
    uint32_t seq;
    uint64_t echo_payload;
} ipc_ping_resp_t;

typedef union {
    struct _pulse   pulse;
    ipc_hdr_t       hdr;
    ipc_ping_req_t  ping;
} ipc_srv_msg_t;

typedef struct {
    pthread_mutex_t mtx;
    pthread_cond_t  cv;
    bool            ready;
    bool            failed;
} srv_sync_t;

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [-n iters] [-r prio] [-o out.csv]\n"
            "  -n iters    Logged MsgSend iterations (> 0, default %ld)\n"
            "  -r prio     SCHED_FIFO priority (> 0, default %d)\n"
            "  -o out.csv  Output CSV path (default %s)\n",
            prog,
            IPC_DEFAULT_ITERS,
            IPC_DEFAULT_PRIO,
            IPC_DEFAULT_OUT);
}

static int parse_positive_i64(const char *str, int64_t *out_val)
{
    char *end = NULL;
    long long v;

    if (str == NULL || str[0] == '\0') {
        return -1;
    }
    errno = 0;
    v = strtoll(str, &end, 10);
    if (errno != 0 || end == str || *end != '\0' || v <= 0) {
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

static void *server_thread(void *arg)
{
    srv_sync_t *sync = (srv_sync_t *)arg;
    name_attach_t *attach = name_attach(NULL, IPC_BENCH_SRV_NAME, 0);

    pthread_mutex_lock(&sync->mtx);
    if (attach == NULL) {
        sync->failed = true;
        pthread_cond_broadcast(&sync->cv);
        pthread_mutex_unlock(&sync->mtx);
        return NULL;
    }
    sync->ready = true;
    pthread_cond_broadcast(&sync->cv);
    pthread_mutex_unlock(&sync->mtx);

    for (;;) {
        ipc_srv_msg_t msg;
        struct _msg_info info;
        int rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), &info);

        if (rcvid == -1) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        if (rcvid == 0) {
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(msg.pulse.scoid);
            }
            continue;
        }

        if (info.msglen < (int)sizeof(msg.hdr.type)) {
            MsgError(rcvid, EBADMSG);
            continue;
        }

        if (msg.hdr.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }

        if (msg.hdr.type < 512U) {
            MsgError(rcvid, ENOSYS);
            continue;
        }

        if (msg.hdr.type == IPC_MSG_PING) {
            if (info.msglen < (int)sizeof(ipc_ping_req_t)) {
                MsgError(rcvid, EBADMSG);
                continue;
            }
            ipc_ping_resp_t reply;
            reply.seq = msg.ping.seq;
            reply.echo_payload = msg.ping.payload;
            MsgReply(rcvid, EOK, &reply, sizeof(reply));
        } else if (msg.hdr.type == IPC_MSG_STOP) {
            MsgReply(rcvid, EOK, NULL, 0);
            break;
        } else {
            MsgError(rcvid, ENOSYS);
        }
    }

    name_detach(attach, 0);
    return NULL;
}

int main(int argc, char *argv[])
{
    int64_t iters = (int64_t)IPC_DEFAULT_ITERS;
    int prio = IPC_DEFAULT_PRIO;
    const char *out_path = IPC_DEFAULT_OUT;
    int opt;

    while ((opt = getopt(argc, argv, "n:r:o:h")) != -1) {
        switch (opt) {
        case 'n':
            if (parse_positive_i64(optarg, &iters) != 0) {
                fprintf(stderr, "Error: -n iters must be > 0 (got '%s')\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'r': {
            int64_t p = 0;
            if (parse_positive_i64(optarg, &p) != 0 || p > 255) {
                fprintf(stderr, "Error: -r prio must be 1..255 (got '%s')\n", optarg);
                return EXIT_FAILURE;
            }
            prio = (int)p;
            break;
        }
        case 'o':
            if (optarg == NULL || optarg[0] == '\0') {
                fprintf(stderr, "Error: -o out.csv must be non-empty\n");
                return EXIT_FAILURE;
            }
            out_path = optarg;
            break;
        case 'h':
            print_usage(argv[0]);
            return EXIT_SUCCESS;
        default:
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
    }

    if (iters <= 0) {
        fprintf(stderr, "Error: iters must be > 0\n");
        return EXIT_FAILURE;
    }

    if ((uint64_t)iters > SIZE_MAX / sizeof(uint64_t)) {
        fprintf(stderr, "Error: iters too large for allocation\n");
        return EXIT_FAILURE;
    }

    uint64_t *rtts = calloc((size_t)iters, sizeof(uint64_t));
    if (rtts == NULL) {
        perror("calloc rtts");
        return EXIT_FAILURE;
    }

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    if (sched_setscheduler(0, SCHED_FIFO, &sp) == -1) {
        perror("sched_setscheduler(SCHED_FIFO)");
        free(rtts);
        return EXIT_FAILURE;
    }

    if (mlockall(MCL_CURRENT | MCL_FUTURE) == -1) {
        perror("mlockall");
        free(rtts);
        return EXIT_FAILURE;
    }

    srv_sync_t sync;
    memset(&sync, 0, sizeof(sync));
    if (pthread_mutex_init(&sync.mtx, NULL) != 0 ||
        pthread_cond_init(&sync.cv, NULL) != 0) {
        perror("pthread_mutex/cond_init");
        free(rtts);
        return EXIT_FAILURE;
    }

    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) {
        perror("pthread_attr_init");
        pthread_cond_destroy(&sync.cv);
        pthread_mutex_destroy(&sync.mtx);
        free(rtts);
        return EXIT_FAILURE;
    }
    if (pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED) != 0 ||
        pthread_attr_setschedpolicy(&attr, SCHED_FIFO) != 0 ||
        pthread_attr_setschedparam(&attr, &sp) != 0) {
        perror("pthread_attr_setsched*");
        pthread_attr_destroy(&attr);
        pthread_cond_destroy(&sync.cv);
        pthread_mutex_destroy(&sync.mtx);
        free(rtts);
        return EXIT_FAILURE;
    }

    pthread_t srv_tid;
    int perr = pthread_create(&srv_tid, &attr, server_thread, &sync);
    pthread_attr_destroy(&attr);
    if (perr != 0) {
        fprintf(stderr, "pthread_create failed: %s\n", strerror(perr));
        pthread_cond_destroy(&sync.cv);
        pthread_mutex_destroy(&sync.mtx);
        free(rtts);
        return EXIT_FAILURE;
    }

    pthread_mutex_lock(&sync.mtx);
    while (!sync.ready && !sync.failed) {
        pthread_cond_wait(&sync.cv, &sync.mtx);
    }
    bool srv_failed = sync.failed;
    pthread_mutex_unlock(&sync.mtx);

    if (srv_failed) {
        fprintf(stderr, "Server thread failed to attach name '%s'\n", IPC_BENCH_SRV_NAME);
        pthread_join(srv_tid, NULL);
        pthread_cond_destroy(&sync.cv);
        pthread_mutex_destroy(&sync.mtx);
        free(rtts);
        return EXIT_FAILURE;
    }

    int coid = name_open(IPC_BENCH_SRV_NAME, 0);
    if (coid == -1) {
        perror("name_open");
        pthread_cond_destroy(&sync.cv);
        pthread_mutex_destroy(&sync.mtx);
        free(rtts);
        return EXIT_FAILURE;
    }

    /* 100 warmup MsgSend round-trips (not logged) */
    for (int64_t w = 0; w < IPC_WARMUP_ITERS; ++w) {
        ipc_ping_req_t req;
        ipc_ping_resp_t resp;
        memset(&req, 0, sizeof(req));
        req.hdr.type = IPC_MSG_PING;
        req.seq = (uint32_t)w;
        req.payload = (uint64_t)w;
        if (MsgSend(coid, &req, sizeof(req), &resp, sizeof(resp)) == -1) {
            perror("MsgSend warmup");
            ipc_hdr_t stop_hdr;
            memset(&stop_hdr, 0, sizeof(stop_hdr));
            stop_hdr.type = IPC_MSG_STOP;
            (void)MsgSend(coid, &stop_hdr, sizeof(stop_hdr), NULL, 0);
            name_close(coid);
            pthread_join(srv_tid, NULL);
            pthread_cond_destroy(&sync.cv);
            pthread_mutex_destroy(&sync.mtx);
            free(rtts);
            return EXIT_FAILURE;
        }
    }

    /* Timed benchmark loop: zero stdio/file I/O inside loop */
    int send_err = 0;
    int64_t completed = 0;
    for (int64_t i = 0; i < iters; ++i) {
        ipc_ping_req_t req;
        ipc_ping_resp_t resp;
        struct timespec ts0;
        struct timespec ts1;

        memset(&req, 0, sizeof(req));
        req.hdr.type = IPC_MSG_PING;
        req.seq = (uint32_t)i;
        req.payload = (uint64_t)i * 0x10001ULL;

        clock_gettime(CLOCK_MONOTONIC, &ts0);
        if (MsgSend(coid, &req, sizeof(req), &resp, sizeof(resp)) == -1) {
            send_err = errno;
            break;
        }
        clock_gettime(CLOCK_MONOTONIC, &ts1);

        rtts[i] = timespec_to_ns(&ts1) - timespec_to_ns(&ts0);
        completed = i + 1;
    }

    /* Cleanly stop server thread */
    ipc_hdr_t stop_hdr;
    memset(&stop_hdr, 0, sizeof(stop_hdr));
    stop_hdr.type = IPC_MSG_STOP;
    (void)MsgSend(coid, &stop_hdr, sizeof(stop_hdr), NULL, 0);

    name_close(coid);
    pthread_join(srv_tid, NULL);
    pthread_cond_destroy(&sync.cv);
    pthread_mutex_destroy(&sync.mtx);

    if (send_err != 0) {
        fprintf(stderr, "MsgSend failed at iter %" PRId64 ": %s\n",
                completed, strerror(send_err));
        free(rtts);
        return EXIT_FAILURE;
    }

    FILE *fp = fopen(out_path, "w");
    if (fp == NULL) {
        perror("fopen out_path");
        free(rtts);
        return EXIT_FAILURE;
    }

    fprintf(fp, "iter,rtt_ns\n");
    for (int64_t i = 0; i < completed; ++i) {
        fprintf(fp, "%" PRId64 ",%" PRIu64 "\n", i, rtts[i]);
    }
    if (fclose(fp) != 0) {
        perror("fclose");
        free(rtts);
        return EXIT_FAILURE;
    }

    size_t n = (size_t)completed;
    qsort(rtts, n, sizeof(uint64_t), cmp_u64);
    size_t i50 = pct_index(n, 50.0);
    size_t i99 = pct_index(n, 99.0);

    printf("ipc_bench complete: iters=%" PRId64 " warmup=%ld prio=%d csv=%s\n",
           completed, IPC_WARMUP_ITERS, prio, out_path);
    printf("  RTT ns: p50=%" PRIu64 " (%.2f us) p99=%" PRIu64 " (%.2f us) max=%" PRIu64 " (%.2f us)\n",
           rtts[i50], (double)rtts[i50] / 1000.0,
           rtts[i99], (double)rtts[i99] / 1000.0,
           rtts[n - 1U], (double)rtts[n - 1U] / 1000.0);

    free(rtts);
    return EXIT_SUCCESS;
}
