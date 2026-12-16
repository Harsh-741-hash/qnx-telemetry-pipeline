CC      = qcc -Vgcc_ntoaarch64le
CFLAGS  = -std=c11 -Wall -Wextra -O2
HOST_CC = gcc
BUILD   = build
PI_HOST ?= qnxuser@qnxpi.local
PI_DIR  ?= /tmp/qnx_telemetry

PORTABLE_SRCS = portable/crc16.c portable/serialize.c portable/validator.c \
                portable/drive_cycle.c portable/thermal_parser.c portable/ring_buffer.c

BINS = $(BUILD)/hello $(BUILD)/timer_test $(BUILD)/ipc_bench $(BUILD)/test_all \
       $(BUILD)/telemetry_server $(BUILD)/dashboard_client $(BUILD)/sensor_node \
       $(BUILD)/load_gen $(BUILD)/prio_inversion

.PHONY: all clean host-test deploy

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

$(BUILD)/sensor_node: qnx/sensor_node.c portable/crc16.c portable/serialize.c portable/drive_cycle.c portable/thermal_parser.c portable/ring_buffer.c | $(BUILD)
	$(CC) $(CFLAGS) -Iportable -Iqnx $^ -o $@ -lm

$(BUILD)/load_gen: qnx/load_gen.c | $(BUILD)
	$(CC) $(CFLAGS) -Iqnx $< -o $@

$(BUILD)/prio_inversion: qnx/prio_inversion.c | $(BUILD)
	$(CC) $(CFLAGS) -Iqnx $< -o $@

host-test: | $(BUILD)
	$(HOST_CC) $(CFLAGS) -Iportable portable/test_all.c $(PORTABLE_SRCS) -o $(BUILD)/test_all_host -lm
	./$(BUILD)/test_all_host

deploy: all
	ssh -m hmac-sha2-256 $(PI_HOST) "mkdir -p $(PI_DIR)"
	scp -o MACs=hmac-sha2-256 $(BINS) experiments/run_experiments.sh $(PI_HOST):$(PI_DIR)/
	ssh -m hmac-sha2-256 $(PI_HOST) "chmod +x $(PI_DIR)/* && cd $(PI_DIR) && ./hello && ./test_all"

clean:
	rm -rf $(BUILD)
