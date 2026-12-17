# QNX OS 8.0 100 Hz Telemetry Pipeline - Notes & Results

- **Board:** Raspberry Pi 5 (`aarch64le`, 4x Cortex-A76 @ 1500 MHz, 8128 MB RAM, active cooler)
- **OS:** `QNX qnxpi 8.0.0 2026/06/05-16:21:14EDT RaspberryPi5 aarch64le`
- **Date:** 2026-12-17

## Setup

`sensor_node` runs at `SCHED_FIFO` priority 30 on a 10 ms `CLOCK_MONOTONIC` pulse timer (`SIGEV_PULSE_INIT` passing priority `30` explicitly) with `mlockall(MCL_CURRENT | MCL_FUTURE)`. On each tick it steps a 50-second simulated drive cycle, packs a 32-byte little-endian frame with CRC-16, and sends it via `MsgSend` to `telemetry_server` (priority 25). `dashboard_client` polls counters at priority 10.

Inside the 100 Hz loop there is no `printf`, `malloc`, or file I/O. `/dev/thermal` is read at 1 Hz by a dedicated priority-10 background thread (`thermal_worker_thread`) and shared with the 100 Hz loop via a lock-free C11 `atomic_uint` snapshot, and tick records stay in RAM until post-run CSV export.

## Measured Results

### Wakeup Jitter and MsgSend Round-Trip Latency

`jitter_ns` reports steady-state period error (`period_ns - 10,000,000 ns` for `tick >= 1`), showing how far each 10 ms interval strays from 10 ms without the constant startup timer offset. All values below are in microseconds (computed with `analysis/analyze_telemetry.py`).

| Run / Metric | n | Min (us) | Mean (us) | p50 (us) | p95 (us) | p99 (us) | Max (us) |
|---|---:|---:|---:|---:|---:|---:|---:|
| Phase 1 `timer_test` `\|jitter\|` | 5999 | 0.00 | 0.97 | 0.72 | 2.69 | 3.61 | 6.15 |
| Phase 1 `timer_test` signed | 5999 | -5.33 | -0.00 | -0.02 | 2.22 | 3.26 | 6.15 |
| E1 idle `\|jitter\|` (`-f 0`) | 4999 | 0.00 | 0.72 | 0.48 | 2.48 | 3.52 | 5.76 |
| E2 loaded `\|jitter\|` (`load_gen -u 85 -p 15`) | 4999 | 0.00 | 1.11 | 0.80 | 3.17 | 3.93 | 7.85 |
| E2 loaded `\|jitter\|` (`load_gen -u 80 -p 40`) | 4999 | 0.00 | 1454.49 | 999.93 | 8001.57 | 8003.02 | 8004.39 |
| E4 soak `\|jitter\|` (`load_gen -u 95 -p 15`) | 5999 | 0.00 | 0.86 | 0.67 | 2.30 | 3.41 | 5.52 |
| Phase 1 `ipc_bench` `MsgSend` RTT | 10000 | 2.13 | 2.33 | 2.31 | 2.33 | 2.35 | 11.04 |
| E1 idle `MsgSend` RTT | 5000 | 3.26 | 4.69 | 4.76 | 5.78 | 6.09 | 7.35 |
| E2 loaded `MsgSend` RTT (`-p 15`) | 5000 | 3.33 | 4.68 | 4.61 | 5.78 | 6.06 | 9.76 |
| E2 loaded `MsgSend` RTT (`-p 40`) | 5000 | 3.30 | 5.32 | 5.41 | 6.09 | 7.48 | 12.50 |
| E4 soak `MsgSend` RTT (`-p 15`) | 6000 | 3.11 | 4.28 | 4.18 | 5.59 | 5.85 | 7.61 |

### Before vs. After Moving `/dev/thermal` I/O Out of the 100 Hz Loop

In the initial version, `sensor_node` read `/dev/thermal` synchronously once per second (`tick = 100k`) inside the priority-30 loop. Under 4-core CPU stress (`load_gen` at priority 15), `rpi_thermal` contended with lower-priority CPU load and stalled `tick = 100k + 1` past the 10 ms period (`4540.22 us` in E2 at `t = 4.015 s`; `4559.48 us` in E4 at `t = 15.015 s`). Offloading `/dev/thermal` to a priority-10 thread with a lock-free `atomic_uint` snapshot eliminated every spike:

| Run (below-sensor load, `-p 15`) | Before: `\|jitter\|` Max (us) | After: `\|jitter\|` Max (us) | Before: `\|jitter\|` Mean (us) | After: `\|jitter\|` Mean (us) | After: `\|jitter\|` p99 (us) |
|---|---:|---:|---:|---:|---:|
| E2 (`load_gen -u 85 -p 15`) | 4540.22 | 7.85 | 8.38 | 1.11 | 3.93 |
| E4 soak (`load_gen -u 95 -p 15`) | 4559.48 | 5.52 | 12.91 | 0.86 | 3.41 |

*(Before-fix logs are preserved in `experiments/results/e2_loaded_before.csv` and `experiments/results/e4_thermal_soak_before.csv`.)*

### E3 Fault Injection (1,000 ticks each)

| Mode | Total | `OK (0)` | `SEQ_GAP (1)` | `ERR_CRC (-2)` | `ERR_RANGE (-3)` | `ERR_SEQ_REPEAT (-4)` |
|---|---:|---:|---:|---:|---:|---:|
| `-f 1` bad CRC | 1000 | 962 | 19 (at `50k+1`) | 19 | 0 | 0 |
| `-f 2` seq gap | 1000 | 981 | 19 | 0 | 0 | 0 |
| `-f 3` seq repeat | 1000 | 962 | 19 (at `50k+1`) | 0 | 0 | 19 |
| `-f 4` range / NaN | 1000 | 962 | 19 (at `50k+1`) | 0 | 19 | 0 |

### E4 Priority Inversion (CPU 0, 30 trials per lock, `low=2000 us`, `med=6000 us`)

| Lock type | Trials | p50 (us) | p99 (us) | Max (us) | Inversion? |
|---|---:|---:|---:|---:|---|
| `semaphore` (`sem_t`) | 30 | 8014.08 | 8080.67 | 8083.43 | Yes (~2 ms + 6 ms) |
| `mutex_none` (`PTHREAD_PRIO_NONE`) | 30 | 8015.58 | 8104.76 | 8133.22 | Yes (~2 ms + 6 ms) |
| `mutex_inherit` (`PTHREAD_PRIO_INHERIT`) | 30 | 2006.64 | 2014.84 | 2015.48 | No (~2 ms only) |

### SoC Temperature (`/dev/thermal`)

- **E1 idle (5000/5000 valid):** 44.42 C min, 46.62 C max (45.52 C -> 46.07 C)
- **E2 loaded `-p 15` (5000/5000 valid):** 48.27 C min, 51.02 C max (49.37 C -> 49.92 C)
- **E2 loaded `-p 40` (5000/5000 valid):** 48.82 C min, 51.02 C max (49.37 C -> 49.92 C)
- **E4 95% soak (6000/6000 valid):** 48.82 C min, 51.57 C max (49.92 C -> 49.92 C)

## Graphs

- `analysis/figures/01_wakeup_jitter_cdf.png`
- `analysis/figures/02_msgsend_rtt_cdf.png`
- `analysis/figures/03_prio_inversion_bar.png`
- `analysis/figures/04_soc_temperature_over_time.png`

## What Stood Out

1. **Idle precision:** `timer_test` stayed between `-5.33` and `+6.15 us` across 5,999 intervals (`0.72 us` p50, `3.61 us` p99), and `E1` stayed within `-5.76` to `+4.70 us` (`0.48 us` p50, `3.52 us` p99). Raw `MsgSend` RTT was `2.31 us` p50, and full frame validation was `4.76 us` p50.
2. **No blocking I/O in the RT loop:** Synchronous 1 Hz `/dev/thermal` reads inside the 100 Hz thread caused `4.54-4.56 ms` overruns on `tick = 100k + 1` under CPU stress. Moving `/dev/thermal` to a priority-10 thread with a lock-free atomic snapshot dropped worst-case jitter to `7.85 us` (E2 `-p 15`) and `5.52 us` (E4 95% soak).
3. **Priority decides under load (E2):** With `load_gen` at priority 15 (below `sensor_node` priority 30), all 4,999 ticks stayed under `7.85 us` (`0.80 us` p50, `3.93 us` p99). Raising `load_gen` to priority 40 (above `sensor_node`) pushed wakeup jitter to `999.93 us` p50 and `8003.02 us` p99 (`8004.39 us` max).
4. **Fault isolation (E3):** All 19 injected faults per run were caught; rejected frames (`-f 1`, `-f 3`, `-f 4`) do not advance `last_seq`, so the following clean tick (`50k+1`) reports `SEQ_GAP`.
5. **Priority inheritance and thermals (E4):** `PTHREAD_PRIO_INHERIT` brought high-priority wait time down from ~8.0 ms (`sem_t` / `PTHREAD_PRIO_NONE`) to ~2.0 ms. Under 95% 4-core load, the Pi 5 reached 51.57 C peak (crossing the 50 C active cooler threshold).
6. **Limits:** vehicle data comes from the deterministic 50 s drive cycle (only `/dev/thermal` is live hardware), all processes shared one Pi 5 with Wi-Fi + `sshd` active, and E2 `-p 40` used an 8 ms busy / 2 ms idle duty cycle rather than 100% continuous starvation.
