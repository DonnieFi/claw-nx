QCC ?= qcc
CFLAGS ?= -std=c99 -D_QNX_SOURCE -Wall -Wextra -Werror -O2
CPPFLAGS = -I../../engine/include
LDLIBS = -lslog2

BUILD_DIR = build
SRCS = clawx_ipc_probe.c ../../engine/src/clawx_engine.c
HDRS = ../../engine/include/clawx_engine.h

.PHONY: all x86_64 aarch64le native clean

all: x86_64

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

x86_64: $(SRCS) $(HDRS) | $(BUILD_DIR)
	$(QCC) -Vgcc_ntox86_64 $(CFLAGS) $(CPPFLAGS) $(SRCS) -o $(BUILD_DIR)/clawx_ipc_probe_x86_64 $(LDLIBS)

aarch64le: $(SRCS) $(HDRS) | $(BUILD_DIR)
	$(QCC) -Vgcc_ntoaarch64le $(CFLAGS) $(CPPFLAGS) $(SRCS) -o $(BUILD_DIR)/clawx_ipc_probe_aarch64le $(LDLIBS)

native: $(SRCS) $(HDRS) | $(BUILD_DIR)
	clang $(CFLAGS) $(CPPFLAGS) $(SRCS) -o $(BUILD_DIR)/clawx_ipc_probe $(LDLIBS)

clean:
	rm -rf $(BUILD_DIR)
