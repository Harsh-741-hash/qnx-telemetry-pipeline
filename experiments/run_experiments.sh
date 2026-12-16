#!/bin/sh
set -eu

if [ -z "${BIN_DIR:-}" ]; then
    if [ -x "./telemetry_server" ]; then
        BIN_DIR="."
    elif [ -x "./build/telemetry_server" ]; then
        BIN_DIR="./build"
    else
        BIN_DIR="."
    fi
fi

OUT_DIR="${OUT_DIR:-experiments/results}"

SERVER_PID=""
LOAD_PID=""

stop_load_gen() {
    if [ -n "$LOAD_PID" ]; then
        kill -TERM "$LOAD_PID" 2>/dev/null || true
        wait "$LOAD_PID" 2>/dev/null || true
        LOAD_PID=""
    fi
}

stop_server() {
    if [ -n "$SERVER_PID" ]; then
        "$BIN_DIR/dashboard_client" -S >/dev/null 2>&1 || kill -TERM "$SERVER_PID" 2>/dev/null || true
        wait "$SERVER_PID" 2>/dev/null || true
        SERVER_PID=""
    fi
}

cleanup() {
    stop_load_gen
    stop_server
}

on_signal() {
    trap - EXIT INT TERM
    cleanup
    exit 1
}

trap cleanup EXIT
trap on_signal INT TERM

for bin in telemetry_server dashboard_client sensor_node load_gen prio_inversion; do
    if [ ! -x "$BIN_DIR/$bin" ]; then
        echo "ERROR: missing executable '$BIN_DIR/$bin' (set BIN_DIR if binaries live elsewhere)" >&2
        exit 1
    fi
done

mkdir -p "$OUT_DIR"

start_server() {
    server_log="$1"
    "$BIN_DIR/telemetry_server" >"$server_log" 2>&1 &
    SERVER_PID=$!
    sleep 1
    if ! kill -0 "$SERVER_PID" 2>/dev/null; then
        echo "ERROR: telemetry_server exited prematurely; see $server_log" >&2
        cat "$server_log" >&2 || true
        SERVER_PID=""
        exit 1
    fi
}

echo "=== E1: Baseline Idle (50 s, fault_mode=0) ==="
start_server "$OUT_DIR/e1_server.log"
"$BIN_DIR/sensor_node" -d 50 -f 0 -o "$OUT_DIR/e1_baseline_sensor.csv"
"$BIN_DIR/dashboard_client" -c 1 >"$OUT_DIR/e1_dashboard.txt"
cat "$OUT_DIR/e1_dashboard.txt"
stop_server

echo "=== E2: Loaded CPU Stress (50 s @ 85% CPU load, fault_mode=0) ==="
start_server "$OUT_DIR/e2_server.log"
"$BIN_DIR/load_gen" -u 85 -d 60 >"$OUT_DIR/e2_load_gen.log" 2>&1 &
LOAD_PID=$!
"$BIN_DIR/sensor_node" -d 50 -f 0 -o "$OUT_DIR/e2_loaded_sensor.csv"
"$BIN_DIR/dashboard_client" -c 1 >"$OUT_DIR/e2_dashboard.txt"
cat "$OUT_DIR/e2_dashboard.txt"
stop_load_gen
stop_server

echo "=== E3: Fault Injection Modes 1..4 (10 s each, isolated server) ==="
for m in 1 2 3 4; do
    case "$m" in
        1) fault_csv="$OUT_DIR/e3_fault1_crc.csv" ;;
        2) fault_csv="$OUT_DIR/e3_fault2_gap.csv" ;;
        3) fault_csv="$OUT_DIR/e3_fault3_repeat.csv" ;;
        4) fault_csv="$OUT_DIR/e3_fault4_range.csv" ;;
    esac
    echo "--- E3 fault mode $m -> $fault_csv ---"
    start_server "$OUT_DIR/e3_fault${m}_server.log"
    "$BIN_DIR/sensor_node" -d 10 -f "$m" -o "$fault_csv"
    "$BIN_DIR/dashboard_client" -c 1 >"$OUT_DIR/e3_fault${m}_dashboard.txt"
    cat "$OUT_DIR/e3_fault${m}_dashboard.txt"
    stop_server
done

echo "=== E4: Priority Inversion & Thermal Soak ==="
"$BIN_DIR/prio_inversion" -o "$OUT_DIR/e4_prio_inversion.csv"

start_server "$OUT_DIR/e4_server.log"
"$BIN_DIR/load_gen" -u 95 -d 65 >"$OUT_DIR/e4_load_gen.log" 2>&1 &
LOAD_PID=$!
"$BIN_DIR/sensor_node" -d 60 -f 0 -o "$OUT_DIR/e4_thermal_soak.csv"
"$BIN_DIR/dashboard_client" -c 1 >"$OUT_DIR/e4_dashboard.txt"
cat "$OUT_DIR/e4_dashboard.txt"
stop_load_gen
stop_server

echo "=== All experiments complete. Outputs in: $OUT_DIR ==="
