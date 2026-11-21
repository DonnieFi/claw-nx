QCC ?= qcc
QNX_CFLAGS ?= -std=c99 -D_QNX_SOURCE -Wall -Wextra -Werror -O2
CPPFLAGS = -I../../engine/include -I../ingress -I../buoy -I../light -I../outbox -I.
LDFLAGS ?= -Wl,-z,stack-size=262144
LDLIBS = -lsocket -lslog2

BUILD_DIR = build
SRCS = clawx_daemon.c \
       ../../engine/src/clawx_engine.c \
       ../ingress/hmac_sha256.c \
       ../ingress/sensor_ingress.c \
       ../buoy/buoy_bridge.c \
       ../light/light_adapter.c \
       ../outbox/outbox.c

.PHONY: all x86_64 aarch64le native clean

all: x86_64

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

x86_64: $(SRCS) | $(BUILD_DIR)
	$(QCC) -Vgcc_ntox86_64 $(QNX_CFLAGS) $(CPPFLAGS) $(LDFLAGS) $(SRCS) -o $(BUILD_DIR)/clawx_daemon_x86_64 $(LDLIBS)

aarch64le: $(SRCS) | $(BUILD_DIR)
	$(QCC) -Vgcc_ntoaarch64le $(QNX_CFLAGS) $(CPPFLAGS) $(LDFLAGS) $(SRCS) -o $(BUILD_DIR)/clawx_daemon_aarch64le $(LDLIBS)

native: $(SRCS) | $(BUILD_DIR)
	clang $(QNX_CFLAGS) $(CPPFLAGS) $(LDFLAGS) $(SRCS) -o $(BUILD_DIR)/clawx_daemon $(LDLIBS)

clean:
	rm -rf $(BUILD_DIR)
