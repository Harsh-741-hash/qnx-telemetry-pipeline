#define _QNX_SOURCE

#include <errno.h>
#include <inttypes.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/netmgr.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <time.h>
#include <unistd.h>

#define TIMER_DEFAULT_TICKS     6000L
#define TIMER_DEFAULT_PERIOD_NS 10000000LL
#define TIMER_DEFAULT_PRIO      30
#define TIMER_DEFAULT_OUT       "timer_test.csv"
#define TIMER_PULSE_CODE        (_PULSE_CODE_MINAVAIL + 0)
#define NS_PER_SEC              1000000000ULL

typedef struct {
    uint64_t tick;
    uint64_t t_wake_ns;
    uint64_t period_ns;
    int64_t  jitter_ns;
} timer_sample_t;

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [-n ticks] [-p period_ns] [-r prio] [-o out.csv]\n"
            "  -n ticks      Number of timer ticks (> 0, default %ld)\n"
            "  -p period_ns  Timer period in nanoseconds (> 0, default %lld)\n"
            "  -r prio       SCHED_FIFO priority (> 0, default %d)\n"
            "  -o out.csv    Output CSV path (default %s)\n",
            prog,
            TIMER_DEFAULT_TICKS,
            TIMER_DEFAULT_PERIOD_NS,
            TIMER_DEFAULT_PRIO,
            TIMER_DEFAULT_OUT);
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

static int cmp_i64(const void *a, const void *b)
{
    const int64_t va = *(const int64_t *)a;
    const int64_t vb = *(const int64_t *)b;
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
    int64_t ticks = (int64_t)TIMER_DEFAULT_TICKS;
    int64_t period_ns = (int64_t)TIMER_DEFAULT_PERIOD_NS;
    int prio = TIMER_DEFAULT_PRIO;
    const char *out_path = TIMER_DEFAULT_OUT;
    int opt;

    while ((opt = getopt(argc, argv, "n:p:r:o:h")) != -1) {
        switch (opt) {
        case 'n':
            if (parse_positive_i64(optarg, &ticks) != 0) {
                fprintf(stderr, "Error: -n ticks must be > 0 (got '%s')\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'p':
            if (parse_positive_i64(optarg, &period_ns) != 0) {
                fprintf(stderr, "Error: -p period_ns must be > 0 (got '%s')\n", optarg);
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

    if (ticks <= 0 || period_ns <= 0) {
        fprintf(stderr, "Error: ticks and period_ns must be > 0\n");
        return EXIT_FAILURE;
    }

    if ((uint64_t)ticks > SIZE_MAX / sizeof(timer_sample_t)) {
        fprintf(stderr, "Error: ticks too large for allocation\n");
        return EXIT_FAILURE;
    }

    timer_sample_t *samples = calloc((size_t)ticks, sizeof(timer_sample_t));
    if (samples == NULL) {
        perror("calloc samples");
        return EXIT_FAILURE;
    }

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    if (sched_setscheduler(0, SCHED_FIFO, &sp) == -1) {
        perror("sched_setscheduler(SCHED_FIFO)");
        free(samples);
        return EXIT_FAILURE;
    }

    if (mlockall(MCL_CURRENT | MCL_FUTURE) == -1) {
        perror("mlockall");
        free(samples);
        return EXIT_FAILURE;
    }

    int chid = ChannelCreate(0);
    if (chid == -1) {
        perror("ChannelCreate");
        free(samples);
        return EXIT_FAILURE;
    }

    int coid = ConnectAttach(ND_LOCAL_NODE, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        perror("ConnectAttach");
        ChannelDestroy(chid);
        free(samples);
        return EXIT_FAILURE;
    }

    struct sigevent ev;
    memset(&ev, 0, sizeof(ev));
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, TIMER_PULSE_CODE, 0);

    timer_t timerid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timerid) == -1) {
        perror("timer_create");
        ConnectDetach(coid);
        ChannelDestroy(chid);
        free(samples);
        return EXIT_FAILURE;
    }

    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = (time_t)(period_ns / (int64_t)NS_PER_SEC);
    its.it_value.tv_nsec = (long)(period_ns % (int64_t)NS_PER_SEC);
    its.it_interval = its.it_value;

    struct timespec ts_start;
    if (clock_gettime(CLOCK_MONOTONIC, &ts_start) == -1) {
        perror("clock_gettime start");
        timer_delete(timerid);
        ConnectDetach(coid);
        ChannelDestroy(chid);
        free(samples);
        return EXIT_FAILURE;
    }
    uint64_t t_start_ns = timespec_to_ns(&ts_start);
    uint64_t t_prev_ns = t_start_ns;

    if (timer_settime(timerid, 0, &its, NULL) == -1) {
        perror("timer_settime");
        timer_delete(timerid);
        ConnectDetach(coid);
        ChannelDestroy(chid);
        free(samples);
        return EXIT_FAILURE;
    }

    int loop_err = 0;
    int64_t completed = 0;

    /* Real-time loop: zero stdio/file I/O or heap operations */
    for (int64_t tick = 0; tick < ticks; ++tick) {
        struct _pulse pulse;
        int rc = MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL);
        if (rc == -1) {
            if (errno == EINTR) {
                --tick;
                continue;
            }
            loop_err = errno;
            break;
        }
        if (pulse.code != TIMER_PULSE_CODE) {
            --tick;
            continue;
        }

        struct timespec ts_wake;
        if (clock_gettime(CLOCK_MONOTONIC, &ts_wake) == -1) {
            loop_err = errno;
            break;
        }

        uint64_t t_wake_ns = timespec_to_ns(&ts_wake);
        uint64_t meas_period_ns = t_wake_ns - t_prev_ns;
        uint64_t t_expected_ns = t_start_ns + (uint64_t)(tick + 1) * (uint64_t)period_ns;
        int64_t jitter_ns = (int64_t)t_wake_ns - (int64_t)t_expected_ns;

        samples[tick].tick = (uint64_t)tick;
        samples[tick].t_wake_ns = t_wake_ns;
        samples[tick].period_ns = meas_period_ns;
        samples[tick].jitter_ns = jitter_ns;

        t_prev_ns = t_wake_ns;
        completed = tick + 1;
    }

    struct itimerspec disarm;
    memset(&disarm, 0, sizeof(disarm));
    timer_settime(timerid, 0, &disarm, NULL);
    timer_delete(timerid);
    ConnectDetach(coid);
    ChannelDestroy(chid);

    if (loop_err != 0) {
        fprintf(stderr, "Error in timer loop after %" PRId64 " ticks: %s\n",
                completed, strerror(loop_err));
        free(samples);
        return EXIT_FAILURE;
    }

    FILE *fp = fopen(out_path, "w");
    if (fp == NULL) {
        perror("fopen out_path");
        free(samples);
        return EXIT_FAILURE;
    }

    fprintf(fp, "tick,t_wake_ns,period_ns,jitter_ns\n");
    for (int64_t i = 0; i < completed; ++i) {
        fprintf(fp, "%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRId64 "\n",
                samples[i].tick,
                samples[i].t_wake_ns,
                samples[i].period_ns,
                samples[i].jitter_ns);
    }
    if (fclose(fp) != 0) {
        perror("fclose");
        free(samples);
        return EXIT_FAILURE;
    }

    size_t n = (size_t)completed;
    size_t start_idx = (n > 1U) ? 1U : 0U;
    size_t stat_n = n - start_idx;
    int64_t *signed_jit = malloc(stat_n * sizeof(int64_t));
    uint64_t *abs_jit = malloc(stat_n * sizeof(uint64_t));
    if (signed_jit == NULL || abs_jit == NULL) {
        perror("malloc summary");
        free(signed_jit);
        free(abs_jit);
        free(samples);
        return EXIT_FAILURE;
    }

    for (size_t i = 0; i < stat_n; ++i) {
        int64_t j = samples[start_idx + i].jitter_ns;
        signed_jit[i] = j;
        abs_jit[i] = (j >= 0) ? (uint64_t)j : (uint64_t)(-(j + 1)) + 1ULL;
    }

    qsort(signed_jit, stat_n, sizeof(int64_t), cmp_i64);
    qsort(abs_jit, stat_n, sizeof(uint64_t), cmp_u64);

    size_t i50 = pct_index(stat_n, 50.0);
    size_t i99 = pct_index(stat_n, 99.0);

    printf("timer_test complete: ticks=%" PRId64 " period_ns=%" PRId64 " prio=%d csv=%s\n",
           completed, period_ns, prio, out_path);
    printf("  |jitter| ns : p50=%" PRIu64 " p99=%" PRIu64 " max=%" PRIu64 "\n",
           abs_jit[i50], abs_jit[i99], abs_jit[stat_n - 1U]);
    printf("  signed   ns : min=%" PRId64 " p50=%" PRId64 " p99=%" PRId64 " max=%" PRId64 "\n",
           signed_jit[0], signed_jit[i50], signed_jit[i99], signed_jit[stat_n - 1U]);

    free(signed_jit);
    free(abs_jit);
    free(samples);
    return EXIT_SUCCESS;
}
