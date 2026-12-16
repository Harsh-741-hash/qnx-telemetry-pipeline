@echo off
setlocal
cd /d "%~dp0\.."

if "%PI_HOST%"=="" set "PI_HOST=qnxuser@qnxpi.local"
if "%PI_DIR%"=="" set "PI_DIR=/tmp/qnx_telemetry"
if not "%~1"=="" set "PI_HOST=%~1"
if not "%~2"=="" set "PI_DIR=%~2"

if not exist build mkdir build
set "CFLAGS=-Vgcc_ntoaarch64le -std=c11 -Wall -Wextra -O2"

qcc %CFLAGS% bench\hello.c -o build\hello || exit /b 1
qcc %CFLAGS% bench\timer_test.c -o build\timer_test || exit /b 1
qcc %CFLAGS% bench\ipc_bench.c -o build\ipc_bench || exit /b 1
qcc %CFLAGS% -Iportable portable\crc16.c portable\serialize.c portable\validator.c portable\drive_cycle.c portable\thermal_parser.c portable\ring_buffer.c portable\test_all.c -o build\test_all -lm || exit /b 1
qcc %CFLAGS% -Iportable -Iqnx qnx\telemetry_server.c portable\crc16.c portable\serialize.c portable\validator.c portable\ring_buffer.c -o build\telemetry_server -lm || exit /b 1
qcc %CFLAGS% -Iportable -Iqnx qnx\dashboard_client.c -o build\dashboard_client || exit /b 1
qcc %CFLAGS% -Iportable -Iqnx qnx\sensor_node.c portable\crc16.c portable\serialize.c portable\drive_cycle.c portable\thermal_parser.c portable\ring_buffer.c -o build\sensor_node -lm || exit /b 1
qcc %CFLAGS% -Iqnx qnx\load_gen.c -o build\load_gen || exit /b 1
qcc %CFLAGS% -Iqnx qnx\prio_inversion.c -o build\prio_inversion || exit /b 1

ssh -m hmac-sha2-256 "%PI_HOST%" "mkdir -p %PI_DIR%" || exit /b 1
scp -o MACs=hmac-sha2-256 build\hello build\timer_test build\ipc_bench build\test_all build\telemetry_server build\dashboard_client build\sensor_node build\load_gen build\prio_inversion experiments\run_experiments.sh "%PI_HOST%:%PI_DIR%/" || exit /b 1
ssh -m hmac-sha2-256 "%PI_HOST%" "cd %PI_DIR% && chmod +x hello timer_test ipc_bench test_all telemetry_server dashboard_client sensor_node load_gen prio_inversion run_experiments.sh && ./hello && ./test_all"
