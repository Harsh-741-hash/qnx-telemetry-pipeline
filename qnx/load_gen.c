#define _QNX_SOURCE

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    unsigned int cpu_id;
    uint64_t     busy_ns;
    uint64_t     idle_ns;
    uint64_t     end_ns;
    int          pin_err;
    uint64_t     windows_run;
} load_worker_arg_t;

static volatile sig_atomic_t g_stop = 0;

static void handle_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static uint64_t now_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void sleep_ns(uint64_t ns)
{
    struct timespec req;
    struct timespec rem;

    if (ns == 0ULL) {
        return;
    }
    req.tv_sec  = (time_t)(ns / 1000000000ULL);
    req.tv_nsec = (long)(ns % 1000000000ULL);

    while (!g_stop) {
        if (nanosleep(&req, &rem) == 0) {
            break;
        }
        if (errno == EINTR) {
            req = rem;
        } else {
            break;
        }
    }
}

static void *worker_thread(void *arg)
{
    load_worker_arg_t *w = (load_worker_arg_t *)arg;
    uintptr_t runmask = (uintptr_t)(1U << w->cpu_id);

    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)runmask) == -1) {
        w->pin_err = errno;
        return NULL;
    }

    while (!g_stop) {
        uint64_t win_start = now_monotonic_ns();
        if (w->end_ns > 0ULL && win_start >= w->end_ns) {
            break;
        }

        uint64_t busy_end = win_start + w->busy_ns;
        if (w->end_ns > 0ULL && busy_end > w->end_ns) {
            busy_end = w->end_ns;
        }

        while (!g_stop) {
            uint64_t cur = now_monotonic_ns();
            if (cur >= busy_end) {
                break;
            }
        }

        if (g_stop) {
            break;
        }

        if (w->idle_ns > 0ULL) {
            uint64_t cur = now_monotonic_ns();
            if (w->end_ns > 0ULL && cur >= w->end_ns) {
                break;
            }
            uint64_t sleep_dur = w->idle_ns;
            if (w->end_ns > 0ULL && cur + sleep_dur > w->end_ns) {
                sleep_dur = w->end_ns - cur;
            }
            sleep_ns(sleep_dur);
        }

        w->windows_run++;
    }

    return NULL;
}

static int parse_int_arg(const char *str, int min_val, int max_val, int *out_val)
{
    char *endptr = NULL;
    long val;

    if (str == NULL || *str == '\0') {
        return -1;
    }
    errno = 0;
    val = strtol(str, &endptr, 10);
    if (errno != 0 || endptr == str || *endptr != '\0') {
        return -1;
    }
    if (val < (long)min_val || val > (long)max_val) {
        return -1;
    }
    *out_val = (int)val;
    return 0;
}

static int parse_mask_arg(const char *str, uint32_t *out_mask)
{
    char *endptr = NULL;
    unsigned long val;

    if (str == NULL || *str == '\0') {
        return -1;
    }
    errno = 0;
    val = strtoul(str, &endptr, 0);
    if (errno != 0 || endptr == str || *endptr != '\0') {
        return -1;
    }
    if (val == 0UL || val > (unsigned long)UINT32_MAX) {
        return -1;
    }
    *out_mask = (uint32_t)val;
    return 0;
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [-c cpu_mask] [-u duty_pct] [-w window_ms] [-d duration_s] [-p prio]\n"
            "  -c cpu_mask    Bitmask of CPUs to load (hex/dec, default: all online CPUs)\n"
            "  -u duty_pct    Busy duty cycle percentage 1..100 (default: 80)\n"
            "  -w window_ms   Duty-cycle window in milliseconds >=1 (default: 10)\n"
            "  -d duration_s  Duration in seconds, 0=until SIGINT/SIGTERM (default: 60)\n"
            "  -p prio        SCHED_FIFO priority (default: 15)\n",
            prog);
}

int main(int argc, char *argv[])
{
    uint32_t num_cpu = (uint32_t)_syspage_ptr->num_cpu;
    if (num_cpu == 0U) {
        num_cpu = 1U;
    }
    uint32_t online_mask = (num_cpu >= 32U) ? 0xFFFFFFFFU : ((1U << num_cpu) - 1U);
    uint32_t cpu_mask    = online_mask;
    int duty_pct         = 80;
    int window_ms        = 10;
    int duration_s       = 60;
    int prio             = 15;
    int opt;

    while ((opt = getopt(argc, argv, "c:u:w:d:p:h")) != -1) {
        switch (opt) {
        case 'c':
            if (parse_mask_arg(optarg, &cpu_mask) != 0) {
                fprintf(stderr, "load_gen: invalid cpu_mask '%s'\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'u':
            if (parse_int_arg(optarg, 1, 100, &duty_pct) != 0) {
                fprintf(stderr, "load_gen: invalid duty_pct '%s' (must be 1..100)\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'w':
            if (parse_int_arg(optarg, 1, 60000, &window_ms) != 0) {
                fprintf(stderr, "load_gen: invalid window_ms '%s' (must be 1..60000)\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'd':
            if (parse_int_arg(optarg, 0, 86400, &duration_s) != 0) {
                fprintf(stderr, "load_gen: invalid duration_s '%s' (must be 0..86400)\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'p':
            if (parse_int_arg(optarg, 1, 255, &prio) != 0) {
                fprintf(stderr, "load_gen: invalid prio '%s'\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'h':
            print_usage(argv[0]);
            return EXIT_SUCCESS;
        default:
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
    }

    int min_prio = sched_get_priority_min(SCHED_FIFO);
    int max_prio = sched_get_priority_max(SCHED_FIFO);
    if (min_prio != -1 && max_prio != -1 && (prio < min_prio || prio > max_prio)) {
        fprintf(stderr, "load_gen: prio %d outside SCHED_FIFO range [%d, %d]\n",
                prio, min_prio, max_prio);
        return EXIT_FAILURE;
    }

    uint32_t active_mask = cpu_mask & online_mask;
    if (active_mask == 0U) {
        fprintf(stderr,
                "load_gen: cpu_mask 0x%" PRIx32 " selects no online CPUs (online_mask=0x%" PRIx32 ")\n",
                cpu_mask, online_mask);
        return EXIT_FAILURE;
    }
    if (active_mask != cpu_mask) {
        fprintf(stderr,
                "load_gen: clamping cpu_mask 0x%" PRIx32 " to online CPUs 0x%" PRIx32 "\n",
                cpu_mask, active_mask);
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) != 0 || sigaction(SIGTERM, &sa, NULL) != 0) {
        perror("load_gen: sigaction");
        return EXIT_FAILURE;
    }

    pthread_attr_t attr;
    int rc = pthread_attr_init(&attr);
    if (rc != 0) {
        fprintf(stderr, "load_gen: pthread_attr_init: %s\n", strerror(rc));
        return EXIT_FAILURE;
    }
    rc = pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    if (rc != 0) {
        fprintf(stderr, "load_gen: pthread_attr_setinheritsched: %s\n", strerror(rc));
        pthread_attr_destroy(&attr);
        return EXIT_FAILURE;
    }
    rc = pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    if (rc != 0) {
        fprintf(stderr, "load_gen: pthread_attr_setschedpolicy: %s\n", strerror(rc));
        pthread_attr_destroy(&attr);
        return EXIT_FAILURE;
    }
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    rc = pthread_attr_setschedparam(&attr, &sp);
    if (rc != 0) {
        fprintf(stderr, "load_gen: pthread_attr_setschedparam: %s\n", strerror(rc));
        pthread_attr_destroy(&attr);
        return EXIT_FAILURE;
    }

    uint64_t window_ns = (uint64_t)window_ms * 1000000ULL;
    uint64_t busy_ns   = (window_ns * (uint64_t)duty_pct) / 100ULL;
    uint64_t idle_ns   = window_ns - busy_ns;
    uint64_t start_ns  = now_monotonic_ns();
    uint64_t end_ns    = (duration_s > 0)
                             ? (start_ns + (uint64_t)duration_s * 1000000000ULL)
                             : 0ULL;

    pthread_t         threads[32];
    load_worker_arg_t args[32];
    size_t            num_workers = 0U;

    for (unsigned int cpu = 0U; cpu < 32U; cpu++) {
        if ((active_mask & (1U << cpu)) == 0U) {
            continue;
        }
        memset(&args[num_workers], 0, sizeof(args[num_workers]));
        args[num_workers].cpu_id  = cpu;
        args[num_workers].busy_ns = busy_ns;
        args[num_workers].idle_ns = idle_ns;
        args[num_workers].end_ns  = end_ns;

        rc = pthread_create(&threads[num_workers], &attr, worker_thread, &args[num_workers]);
        if (rc != 0) {
            fprintf(stderr, "load_gen: pthread_create (cpu %u): %s\n", cpu, strerror(rc));
            g_stop = 1;
            break;
        }
        num_workers++;
    }

    pthread_attr_destroy(&attr);

    if (num_workers == 0U) {
        fprintf(stderr, "load_gen: failed to start any worker threads\n");
        return EXIT_FAILURE;
    }

    printf("load_gen: started %zu workers (mask=0x%" PRIx32 ", duty=%d%%, window=%dms, duration=%ds, prio=%d)\n",
           num_workers, active_mask, duty_pct, window_ms, duration_s, prio);
    fflush(stdout);

    while (!g_stop) {
        if (end_ns > 0ULL) {
            uint64_t now = now_monotonic_ns();
            if (now >= end_ns) {
                break;
            }
            uint64_t rem = end_ns - now;
            if (rem > 100000000ULL) {
                rem = 100000000ULL;
            }
            sleep_ns(rem);
        } else {
            sleep_ns(100000000ULL);
        }
    }

    g_stop = 1;

    int had_pin_err = 0;
    for (size_t i = 0U; i < num_workers; i++) {
        pthread_join(threads[i], NULL);
        if (args[i].pin_err != 0) {
            fprintf(stderr, "load_gen: worker cpu %u ThreadCtl(_NTO_TCTL_RUNMASK) failed: %s\n",
                    args[i].cpu_id, strerror(args[i].pin_err));
            had_pin_err = 1;
        }
    }

    printf("load_gen: stopped (%zu workers joined)\n", num_workers);
    return had_pin_err ? EXIT_FAILURE : EXIT_SUCCESS;
}
