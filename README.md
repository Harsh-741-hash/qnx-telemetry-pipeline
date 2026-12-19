# QNX 8.0 100 Hz Telemetry Pipeline (Raspberry Pi 5)

[![CI](https://github.com/Harsh-741-hash/qnx-telemetry-pipeline/actions/workflows/ci.yml/badge.svg)](https://github.com/Harsh-741-hash/qnx-telemetry-pipeline/actions/workflows/ci.yml)

A 100 Hz sensor-to-server-to-dashboard telemetry pipeline built on QNX OS 8.0 and a Raspberry Pi 5 using `MsgSend` IPC. Moving the `/dev/thermal` read out of the prio-30 loop cut worst-case wakeup jitter under CPU stress from 4540.22 us to 7.85 us (E2) and from 4559.48 us to 5.52 us (E4 soak), while `MsgSend` round-trip latency hit 2.31 us p50 (10k RTTs). Priority inheritance cut the blocked high-priority wait from ~8.0 ms to ~2.0 ms p50, and 19/19 injected faults were caught in each E3 run.

Cross-compiled from Windows with `qcc`, deployed over Wi-Fi (`scp`/`ssh`), and analyzed in Python.

## Architecture

- `sensor_node` (`SCHED_FIFO` prio 30): wakes on a 10 ms `CLOCK_MONOTONIC` pulse, steps a 50 s drive cycle, packs an unpadded 32-byte little-endian frame with CRC-16, and sends it via `MsgSend` to `telemetry_server`. A separate prio-10 thread polls `/dev/thermal` at 1 Hz and shares the latest reading via a lock-free `atomic_uint` snapshot.
- `telemetry_server` (prio 25): `name_attach` server validating CRC, range/NaN, and wrap-safe sequence numbers, handling `_IO_CONNECT`, pulses, and client queries, with a prio-10 logger thread.
- `dashboard_client` (prio 10): polls live counters and latest decoded sample (`-S` for shutdown).
- `portable/`: pure C11 modules (`crc16`, `serialize`, `validator`, `drive_cycle`, `thermal_parser`, `ring_buffer`) tested in `test_all.c`.
- `bench/`: `hello.c`, `timer_test.c` (10 ms pulse jitter), `ipc_bench.c` (`MsgSend` RTT).
- `qnx/load_gen.c`, `qnx/prio_inversion.c`, `experiments/run_experiments.sh`: CPU stress, single-CPU priority inversion (`sem_t`, `PTHREAD_PRIO_NONE`, `PTHREAD_PRIO_INHERIT`), and E1-E4 runner.

## Repository layout

```text
qnx-telemetry-pipeline/
├── portable/     # Pure C11 modules (CRC-16, serialize, validator, ring buffer) + test_all.c
├── qnx/          # QNX 8.0 processes (sensor, server, dashboard, load_gen, prio_inversion)
├── bench/        # Bring-up and microbenchmarks (hello, timer_test, ipc_bench)
├── experiments/  # Automated E1-E4 runner script and saved CSV results
├── analysis/     # Python analysis, plotting scripts, report.md, and figures
├── scripts/      # Windows deploy.bat cross-compile and scp helper
└── docs/         # Raspberry Pi 5 QNX flashing and Wi-Fi setup guide
```

## Build & Run

**Run without a Pi:** `make host-test` builds and runs the portable C11 unit tests with the host `gcc` (no QNX SDP needed).

With QNX SDP 8.0 sourced (`qnxsdp-env.bat` or `qnxsdp-env.sh`):

```sh
make
make deploy PI_HOST=qnxuser@qnxpi.local
```

On Windows without GNU `make`, `scripts\deploy.bat qnxuser@qnxpi.local` builds and copies all binaries and runs `hello` + `test_all` on the Pi. See [docs/setup.md](docs/setup.md) for microSD flashing and Wi-Fi setup.

On the Pi (`/tmp/qnx_telemetry`):
```sh
sudo ./timer_test -n 6000 -p 10000000 -r 30 -o timer_test.csv
sudo ./ipc_bench -n 10000 -r 25 -o ipc_bench.csv
sudo BIN_DIR=. OUT_DIR=./results ./run_experiments.sh
```

Analyze logs and regenerate figures:
```sh
pip install -r analysis/requirements.txt
python analysis/analyze_telemetry.py
python analysis/plot_graphs.py
```

## Measured Pi 5 Results

Full tables and notes are in [analysis/report.md](analysis/report.md).

### Key Timing & Before/After Fix

Moving the 1 Hz `/dev/thermal` `open`/`read`/`close` out of the prio-30 periodic loop into a prio-10 background thread eliminated the 4.5 ms worst-case wakeup overruns under CPU stress:

| Run | \|jitter\| p50 (us) | \|jitter\| p99 (us) | \|jitter\| Max (us) | `MsgSend` RTT p50 / Max (us) |
|---|---:|---:|---:|---:|
| Phase 1 `timer_test` (60 s idle) | 0.72 | 3.61 | 6.15 | - |
| Phase 1 `ipc_bench` (10k RTTs) | - | - | - | 2.31 / 11.04 |
| E1 idle (`-f 0`) | 0.48 | 3.52 | 5.76 | 4.76 / 7.35 |
| E2 (`load_gen -u 85 -p 15`, **before**) | 0.63 | 2.87 | **4540.22** | 4.57 / 10.76 |
| E2 (`load_gen -u 85 -p 15`, **after**) | 0.80 | 3.93 | **7.85** | 4.61 / 9.76 |
| E2 (`load_gen -u 80 -p 40`, above sensor) | 999.93 | 8003.02 | 8004.39 | 5.41 / 12.50 |
| E4 soak (`load_gen -u 95 -p 15`, **before**) | 1.04 | 4.89 | **4559.48** | 5.11 / 52.81 |
| E4 soak (`load_gen -u 95 -p 15`, **after**) | 0.67 | 3.41 | **5.52** | 4.18 / 7.61 |

The `-p 40` row is an intentional starvation test: `load_gen` runs at priority 40, above `sensor_node` (30), so the ~1 ms / 8 ms jitter is expected and shows that priority, not CPU load, decides latency.

- **Priority inversion (CPU 0, 30 trials):** `semaphore` p50 `8014.08 us`, `mutex_none` p50 `8015.58 us`, `mutex_inherit` p50 `2006.64 us`.
- **E3 fault injection:** all 19 injected faults caught in each 1,000-tick run (`-f 1..4`).

![Wakeup Jitter CDF](analysis/figures/01_wakeup_jitter_cdf.png)
![MsgSend RTT CDF](analysis/figures/02_msgsend_rtt_cdf.png)
![Priority Inversion Bar Chart](analysis/figures/03_prio_inversion_bar.png)
![SoC Temperature Over Time](analysis/figures/04_soc_temperature_over_time.png)

## Known limitations

- Vehicle signals come from a deterministic 50 s simulated drive cycle; only `/dev/thermal` is live hardware.
- All processes (`sensor_node`, `telemetry_server`, `dashboard_client`, and `load_gen`) shared a single Raspberry Pi 5 with Wi-Fi and `sshd` active.
- The E2 `-p 40` stress run used an 8 ms busy / 2 ms idle duty cycle rather than 100% continuous starvation.

## License

This project is licensed under the MIT License, see LICENSE.

See also: [can-bus-intrusion-detector](https://github.com/Harsh-741-hash/can-bus-intrusion-detector) — CAN bus IDS on Raspberry Pi 5 (`vcan0`, 5 detectors, E1–E4 evaluation).
