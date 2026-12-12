CC     = qcc -Vgcc_ntoaarch64le
CFLAGS = -std=c11 -Wall -Wextra -O2
BUILD  = build

.PHONY: all clean

all: $(BUILD)/hello

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/hello: bench/hello.c | $(BUILD)
	$(CC) $(CFLAGS) $< -o $@

clean:
	rm -rf $(BUILD)
