CC      = qcc -Vgcc_ntoaarch64le
CFLAGS  = -std=c11 -Wall -Wextra -O2
HOST_CC = gcc
BUILD   = build

PORTABLE_SRCS = portable/crc16.c portable/serialize.c portable/validator.c \
                portable/drive_cycle.c portable/thermal_parser.c portable/ring_buffer.c

BINS = $(BUILD)/hello $(BUILD)/timer_test $(BUILD)/ipc_bench $(BUILD)/test_all \
       $(BUILD)/telemetry_server $(BUILD)/dashboard_client

.PHONY: all clean host-test

all: $(BINS)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/hello: bench/hello.c | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD)/timer_test: bench/timer_test.c | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD)/ipc_bench: bench/ipc_bench.c | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD)/test_all: portable/test_all.c $(PORTABLE_SRCS) | $(BUILD)
	$(CC) $(CFLAGS) -Iportable $^ -o $@ -lm

$(BUILD)/telemetry_server: qnx/telemetry_server.c portable/crc16.c portable/serialize.c portable/validator.c portable/ring_buffer.c | $(BUILD)
	$(CC) $(CFLAGS) -Iportable -Iqnx $^ -o $@ -lm

$(BUILD)/dashboard_client: qnx/dashboard_client.c qnx/telemetry_ipc.h portable/telemetry_types.h | $(BUILD)
	$(CC) $(CFLAGS) -Iportable -Iqnx $< -o $@

host-test: | $(BUILD)
	$(HOST_CC) $(CFLAGS) -Iportable portable/test_all.c $(PORTABLE_SRCS) -o $(BUILD)/test_all_host -lm
	./$(BUILD)/test_all_host

clean:
	rm -rf $(BUILD)
