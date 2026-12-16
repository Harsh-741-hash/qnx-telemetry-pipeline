#define _QNX_SOURCE

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <time.h>
#include <unistd.h>

typedef enum {
    MODE_SEMAPHORE     = 0,
    MODE_MUTEX_NONE    = 1,
    MODE_MUTEX_INHERIT = 2
} inv_mode_t;

typedef struct {
    const char *mode_name;
    int         trial;
    uint64_t    wait_ns;
    uint64_t    low_work_ns;
    uint64_t    med_work_ns;
} inv_record_t;

typedef struct {
    inv_mode_t    mode;
    const char   *mode_name;
    unsigned int  cpu;
    int           trials;
    uint64_t      low_iters;
    uint64_t      med_iters;

    sem_t           test_sem;
    pthread_mutex_t test_mutex;

    sem_t high_ready;
    sem_t med_ready;
    sem_t high_go;
    sem_t med_go;
    sem_t high_done;
    sem_t med_done;

    volatile int stop_flag;
    volatile int abort_flag;

    uint64_t cur_wait_ns;
    uint64_t cur_low_work_ns;
    uint64_t cur_med_work_ns;

    int low_err;
    int med_err;
    int high_err;

    inv_record_t *records;
} inv_ctx_t;

static volatile uint64_t g_busy_sink = 0ULL;

static uint64_t now_monotonic_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int sem_wait_retry(sem_t *s)
{
    while (sem_wait(s) == -1) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return 0;
}

static uint64_t burn_iters(uint64_t iters)
{
    uint64_t acc = 0x9E3779B97F4A7C15ULL;
    for (uint64_t i = 0ULL; i < iters; i++) {
        acc = (acc * 6364136223846793005ULL) + 1442695040888963407ULL + i;
        g_busy_sink = acc;
    }
    return acc;
}

static uint64_t calibrate_iters_for_us(uint64_t low_us, uint64_t med_us,
                                       uint64_t *out_low_iters, uint64_t *out_med_iters)
{
    /* Warmup instruction cache and branch predictor */
    (void)burn_iters(100000ULL);

    uint64_t cal_iters  = 200000ULL;
    uint64_t elapsed_ns = 0ULL;

    for (int step = 0; step < 16; step++) {
        uint64_t t0 = now_monotonic_ns();
        (void)burn_iters(cal_iters);
        uint64_t t1 = now_monotonic_ns();
        elapsed_ns = (t1 > t0) ? (t1 - t0) : 1ULL;
        if (elapsed_ns >= 25000000ULL) { /* >= 25 ms */
            break;
        }
        if (cal_iters > (UINT64_MAX / 4ULL)) {
            break;
        }
        cal_iters *= 2ULL;
    }

    double iters_per_us = ((double)cal_iters * 1000.0) / (double)elapsed_ns;
    if (iters_per_us < 1.0) {
        iters_per_us = 1.0;
    }

    uint64_t li = (uint64_t)((double)low_us * iters_per_us + 0.5);
    uint64_t mi = (uint64_t)((double)med_us * iters_per_us + 0.5);
    *out_low_iters = (li > 0ULL) ? li : 1ULL;
    *out_med_iters = (mi > 0ULL) ? mi : 1ULL;
    return (uint64_t)(iters_per_us + 0.5);
}

static int pin_current_thread(unsigned int cpu)
{
    uintptr_t runmask = (uintptr_t)(1U << cpu);
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)runmask) == -1) {
        return errno;
    }
    return 0;
}

static int lock_contested(inv_ctx_t *ctx)
{
    if (ctx->mode == MODE_SEMAPHORE) {
        return sem_wait_retry(&ctx->test_sem);
    }
    int rc = pthread_mutex_lock(&ctx->test_mutex);
    if (rc != 0) {
        errno = rc;
        return -1;
    }
    return 0;
}

static int unlock_contested(inv_ctx_t *ctx)
{
    if (ctx->mode == MODE_SEMAPHORE) {
        return sem_post(&ctx->test_sem);
    }
    int rc = pthread_mutex_unlock(&ctx->test_mutex);
    if (rc != 0) {
        errno = rc;
        return -1;
    }
    return 0;
}

static void *high_thread(void *arg)
{
    inv_ctx_t *ctx = (inv_ctx_t *)arg;
    int pin_rc = pin_current_thread(ctx->cpu);
    if (pin_rc != 0) {
        ctx->high_err   = pin_rc;
        ctx->abort_flag = 1;
        sem_post(&ctx->high_ready);
        return NULL;
    }

    sem_post(&ctx->high_ready);

    for (;;) {
        if (sem_wait_retry(&ctx->high_go) != 0) {
            ctx->high_err = errno;
            break;
        }
        if (ctx->stop_flag || ctx->abort_flag) {
            break;
        }

        uint64_t t_req = now_monotonic_ns();
        if (lock_contested(ctx) != 0) {
            ctx->high_err   = errno;
            ctx->abort_flag = 1;
            sem_post(&ctx->high_done);
            break;
        }
        uint64_t t_acq = now_monotonic_ns();
        ctx->cur_wait_ns = (t_acq >= t_req) ? (t_acq - t_req) : 0ULL;

        if (unlock_contested(ctx) != 0) {
            ctx->high_err   = errno;
            ctx->abort_flag = 1;
        }
        sem_post(&ctx->high_done);
    }

    return NULL;
}

static void *med_thread(void *arg)
{
    inv_ctx_t *ctx = (inv_ctx_t *)arg;
    int pin_rc = pin_current_thread(ctx->cpu);
    if (pin_rc != 0) {
        ctx->med_err    = pin_rc;
        ctx->abort_flag = 1;
        sem_post(&ctx->med_ready);
        return NULL;
    }

    sem_post(&ctx->med_ready);

    for (;;) {
        if (sem_wait_retry(&ctx->med_go) != 0) {
            ctx->med_err = errno;
            break;
        }
        if (ctx->stop_flag || ctx->abort_flag) {
            break;
        }

        uint64_t t0 = now_monotonic_ns();
        (void)burn_iters(ctx->med_iters);
        uint64_t t1 = now_monotonic_ns();
        ctx->cur_med_work_ns = (t1 >= t0) ? (t1 - t0) : 0ULL;

        sem_post(&ctx->med_done);
    }

    return NULL;
}

static void *low_thread(void *arg)
{
    inv_ctx_t *ctx = (inv_ctx_t *)arg;
    int pin_rc = pin_current_thread(ctx->cpu);
    if (pin_rc != 0) {
        ctx->low_err    = pin_rc;
        ctx->abort_flag = 1;
    }

    /* Wait for High and Med to pin themselves and block on their start gates */
    (void)sem_wait_retry(&ctx->high_ready);
    (void)sem_wait_retry(&ctx->med_ready);

    if (!ctx->abort_flag) {
        for (int i = 0; i < ctx->trials; i++) {
            if (ctx->abort_flag) {
                break;
            }
            ctx->cur_wait_ns     = 0ULL;
            ctx->cur_low_work_ns = 0ULL;
            ctx->cur_med_work_ns = 0ULL;

            /* 1. Low acquires the contested lock/semaphore */
            if (lock_contested(ctx) != 0) {
                ctx->low_err    = errno;
                ctx->abort_flag = 1;
                break;
            }

            /* 2. Low wakes High FIRST; High preempts Low and blocks on lock */
            sem_post(&ctx->high_go);

            /* 3. Low resumes and wakes Med */
            sem_post(&ctx->med_go);

            /* Low performs low_us work (after Med in non-PI, before Med in PI) */
            uint64_t t0 = now_monotonic_ns();
            (void)burn_iters(ctx->low_iters);
            uint64_t t1 = now_monotonic_ns();
            ctx->cur_low_work_ns = (t1 >= t0) ? (t1 - t0) : 0ULL;

            /* Low releases the contested lock -> High immediately acquires */
            if (unlock_contested(ctx) != 0) {
                ctx->low_err    = errno;
                ctx->abort_flag = 1;
                break;
            }

            /* 4. Per-trial completion barrier: wait for BOTH High and Med */
            if (sem_wait_retry(&ctx->high_done) != 0 ||
                sem_wait_retry(&ctx->med_done) != 0) {
                ctx->low_err    = errno;
                ctx->abort_flag = 1;
                break;
            }

            ctx->records[i].mode_name   = ctx->mode_name;
            ctx->records[i].trial       = i;
            ctx->records[i].wait_ns     = ctx->cur_wait_ns;
            ctx->records[i].low_work_ns = ctx->cur_low_work_ns;
            ctx->records[i].med_work_ns = ctx->cur_med_work_ns;
        }
    }

    ctx->stop_flag = 1;
    sem_post(&ctx->high_go);
    sem_post(&ctx->med_go);
    return NULL;
}

static int create_fifo_thread(pthread_t *tid, int prio, void *(*fn)(void *), void *arg)
{
    pthread_attr_t attr;
    int rc = pthread_attr_init(&attr);
    if (rc != 0) {
        return rc;
    }

    rc = pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    if (rc == 0) {
        rc = pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    }
    if (rc == 0) {
        struct sched_param sp;
        memset(&sp, 0, sizeof(sp));
        sp.sched_priority = prio;
        rc = pthread_attr_setschedparam(&attr, &sp);
    }
    if (rc == 0) {
        rc = pthread_create(tid, &attr, fn, arg);
    }

    pthread_attr_destroy(&attr);
    return rc;
}

static int run_mode(inv_mode_t mode, const char *mode_name, unsigned int cpu, int trials,
                    uint64_t low_iters, uint64_t med_iters, inv_record_t *out_records)
{
    inv_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mode      = mode;
    ctx.mode_name = mode_name;
    ctx.cpu       = cpu;
    ctx.trials    = trials;
    ctx.low_iters = low_iters;
    ctx.med_iters = med_iters;
    ctx.records   = out_records;

    if (sem_init(&ctx.high_ready, 0, 0) != 0 ||
        sem_init(&ctx.med_ready, 0, 0) != 0 ||
        sem_init(&ctx.high_go, 0, 0) != 0 ||
        sem_init(&ctx.med_go, 0, 0) != 0 ||
        sem_init(&ctx.high_done, 0, 0) != 0 ||
        sem_init(&ctx.med_done, 0, 0) != 0) {
        perror("prio_inversion: sem_init");
        return -1;
    }

    if (mode == MODE_SEMAPHORE) {
        if (sem_init(&ctx.test_sem, 0, 1) != 0) {
            perror("prio_inversion: sem_init(test_sem)");
            return -1;
        }
    } else {
        pthread_mutexattr_t mattr;
        int rc = pthread_mutexattr_init(&mattr);
        if (rc != 0) {
            fprintf(stderr, "prio_inversion: pthread_mutexattr_init: %s\n", strerror(rc));
            return -1;
        }
        int proto = (mode == MODE_MUTEX_INHERIT) ? PTHREAD_PRIO_INHERIT : PTHREAD_PRIO_NONE;
        rc = pthread_mutexattr_setprotocol(&mattr, proto);
        if (rc != 0) {
            fprintf(stderr, "prio_inversion: pthread_mutexattr_setprotocol: %s\n", strerror(rc));
            pthread_mutexattr_destroy(&mattr);
            return -1;
        }
        rc = pthread_mutex_init(&ctx.test_mutex, &mattr);
        pthread_mutexattr_destroy(&mattr);
        if (rc != 0) {
            fprintf(stderr, "prio_inversion: pthread_mutex_init: %s\n", strerror(rc));
            return -1;
        }
    }

    pthread_t tid_high;
    pthread_t tid_med;
    pthread_t tid_low;
    int rc_h = create_fifo_thread(&tid_high, 28, high_thread, &ctx);
    int rc_m = create_fifo_thread(&tid_med,  20, med_thread,  &ctx);
    int rc_l = create_fifo_thread(&tid_low,  12, low_thread,  &ctx);

    if (rc_h != 0 || rc_m != 0 || rc_l != 0) {
        fprintf(stderr, "prio_inversion: thread creation failed (H=%d, M=%d, L=%d)\n",
                rc_h, rc_m, rc_l);
        ctx.abort_flag = 1;
        ctx.stop_flag  = 1;
        sem_post(&ctx.high_ready);
        sem_post(&ctx.med_ready);
        sem_post(&ctx.high_go);
        sem_post(&ctx.med_go);
        if (rc_h == 0) {
            pthread_join(tid_high, NULL);
        }
        if (rc_m == 0) {
            pthread_join(tid_med, NULL);
        }
        if (rc_l == 0) {
            pthread_join(tid_low, NULL);
        }
        return -1;
    }

    pthread_join(tid_low, NULL);
    pthread_join(tid_med, NULL);
    pthread_join(tid_high, NULL);

    if (mode == MODE_SEMAPHORE) {
        sem_destroy(&ctx.test_sem);
    } else {
        pthread_mutex_destroy(&ctx.test_mutex);
    }

    sem_destroy(&ctx.high_ready);
    sem_destroy(&ctx.med_ready);
    sem_destroy(&ctx.high_go);
    sem_destroy(&ctx.med_go);
    sem_destroy(&ctx.high_done);
    sem_destroy(&ctx.med_done);

    if (ctx.abort_flag || ctx.low_err != 0 || ctx.med_err != 0 || ctx.high_err != 0) {
        fprintf(stderr, "prio_inversion: mode '%s' failed (L=%d, M=%d, H=%d)\n",
                mode_name, ctx.low_err, ctx.med_err, ctx.high_err);
        return -1;
    }

    return 0;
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

static void print_mode_summary(const char *mode_name, const inv_record_t *recs, int trials)
{
    uint64_t *vals = malloc((size_t)trials * sizeof(*vals));
    if (vals == NULL) {
        return;
    }
    for (int i = 0; i < trials; i++) {
        vals[i] = recs[i].wait_ns;
    }
    qsort(vals, (size_t)trials, sizeof(*vals), cmp_u64);

    size_t p50_idx = (size_t)((trials - 1) * 50) / 100U;
    size_t p99_idx = (size_t)((trials - 1) * 99) / 100U;

    printf("  %-14s wait_us: min=%.1f  p50=%.1f  p99=%.1f  max=%.1f\n",
           mode_name,
           (double)vals[0] / 1000.0,
           (double)vals[p50_idx] / 1000.0,
           (double)vals[p99_idx] / 1000.0,
           (double)vals[trials - 1] / 1000.0);
    free(vals);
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

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [-c cpu] [-t trials] [-l low_us] [-m med_us] [-o out.csv]\n"
            "  -c cpu       CPU index to pin main and workers (default: 0)\n"
            "  -t trials    Trials per synchronization mode (default: 30)\n"
            "  -l low_us    Low-priority critical-section work in us (default: 2000)\n"
            "  -m med_us    Medium-priority interference work in us (default: 6000)\n"
            "  -o out.csv   Output CSV path (default: prio_inversion.csv)\n",
            prog);
}

int main(int argc, char *argv[])
{
    int cpu             = 0;
    int trials          = 30;
    int low_us          = 2000;
    int med_us          = 6000;
    const char *out_csv = "prio_inversion.csv";
    int opt;

    while ((opt = getopt(argc, argv, "c:t:l:m:o:h")) != -1) {
        switch (opt) {
        case 'c':
            if (parse_int_arg(optarg, 0, 31, &cpu) != 0) {
                fprintf(stderr, "prio_inversion: invalid cpu '%s'\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 't':
            if (parse_int_arg(optarg, 1, 10000, &trials) != 0) {
                fprintf(stderr, "prio_inversion: invalid trials '%s'\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'l':
            if (parse_int_arg(optarg, 10, 1000000, &low_us) != 0) {
                fprintf(stderr, "prio_inversion: invalid low_us '%s'\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'm':
            if (parse_int_arg(optarg, 10, 1000000, &med_us) != 0) {
                fprintf(stderr, "prio_inversion: invalid med_us '%s'\n", optarg);
                return EXIT_FAILURE;
            }
            break;
        case 'o':
            if (optarg == NULL || *optarg == '\0') {
                fprintf(stderr, "prio_inversion: empty output path\n");
                return EXIT_FAILURE;
            }
            out_csv = optarg;
            break;
        case 'h':
            print_usage(argv[0]);
            return EXIT_SUCCESS;
        default:
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
    }

    uint32_t num_cpu = (uint32_t)_syspage_ptr->num_cpu;
    if (num_cpu > 0U && (uint32_t)cpu >= num_cpu) {
        fprintf(stderr, "prio_inversion: cpu %d out of range (num_cpu=%" PRIu32 ")\n",
                cpu, num_cpu);
        return EXIT_FAILURE;
    }

    int pin_rc = pin_current_thread((unsigned int)cpu);
    if (pin_rc != 0) {
        fprintf(stderr, "prio_inversion: main ThreadCtl(_NTO_TCTL_RUNMASK) failed: %s\n",
                strerror(pin_rc));
        return EXIT_FAILURE;
    }

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = 30;
    if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0) {
        perror("prio_inversion: sched_setscheduler");
        return EXIT_FAILURE;
    }

    uint64_t low_iters = 0ULL;
    uint64_t med_iters = 0ULL;
    uint64_t iters_per_us = calibrate_iters_for_us((uint64_t)low_us, (uint64_t)med_us,
                                                   &low_iters, &med_iters);

    printf("prio_inversion: cpu=%d trials=%d low_us=%d med_us=%d (cal=%" PRIu64 " iters/us)\n",
           cpu, trials, low_us, med_us, iters_per_us);

    size_t total_records = (size_t)trials * 3U;
    inv_record_t *records = calloc(total_records, sizeof(*records));
    if (records == NULL) {
        fprintf(stderr, "prio_inversion: out of memory\n");
        return EXIT_FAILURE;
    }

    static const struct {
        inv_mode_t  mode;
        const char *name;
    } modes[3] = {
        { MODE_SEMAPHORE,     "semaphore"     },
        { MODE_MUTEX_NONE,    "mutex_none"    },
        { MODE_MUTEX_INHERIT, "mutex_inherit" }
    };

    for (size_t m = 0U; m < 3U; m++) {
        inv_record_t *slice = &records[m * (size_t)trials];
        if (run_mode(modes[m].mode, modes[m].name, (unsigned int)cpu, trials,
                     low_iters, med_iters, slice) != 0) {
            free(records);
            return EXIT_FAILURE;
        }
        print_mode_summary(modes[m].name, slice, trials);
    }

    FILE *fp = fopen(out_csv, "w");
    if (fp == NULL) {
        fprintf(stderr, "prio_inversion: failed to open '%s': %s\n", out_csv, strerror(errno));
        free(records);
        return EXIT_FAILURE;
    }

    fprintf(fp, "mode,trial,wait_ns,low_work_ns,med_work_ns\n");
    for (size_t i = 0U; i < total_records; i++) {
        fprintf(fp, "%s,%d,%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
                records[i].mode_name,
                records[i].trial,
                records[i].wait_ns,
                records[i].low_work_ns,
                records[i].med_work_ns);
    }

    if (fclose(fp) != 0) {
        fprintf(stderr, "prio_inversion: failed to close '%s': %s\n", out_csv, strerror(errno));
        free(records);
        return EXIT_FAILURE;
    }

    printf("prio_inversion: wrote %zu rows to %s\n", total_records, out_csv);
    free(records);
    return EXIT_SUCCESS;
}
