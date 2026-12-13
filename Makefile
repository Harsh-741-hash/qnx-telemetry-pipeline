CC     = qcc -Vgcc_ntoaarch64le
CFLAGS = -std=c11 -Wall -Wextra -O2
BUILD  = build

BINS = $(BUILD)/hello $(BUILD)/timer_test $(BUILD)/ipc_bench

.PHONY: all clean

all: $(BINS)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/hello: bench/hello.c | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD)/timer_test: bench/timer_test.c | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@

$(BUILD)/ipc_bench: bench/ipc_bench.c | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@

clean:
	rm -rf $(BUILD)
