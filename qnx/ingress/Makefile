CC ?= cc
QCC ?= qcc
HOST_CFLAGS ?= -std=c99 -Wall -Wextra -Werror -pedantic -O2
QNX_CFLAGS ?= -std=c99 -D_QNX_SOURCE -Wall -Wextra -Werror -O2
CPPFLAGS = -I../../engine/include -I.
QNX_LDLIBS = -lsocket -lslog2

BUILD_DIR = build
LIB_SRCS = hmac_sha256.c sensor_ingress.c ../../engine/src/clawx_engine.c
HDRS = hmac_sha256.h sensor_ingress.h ../../engine/include/clawx_engine.h

.PHONY: all test host x86_64 aarch64le native clean

all: test

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

host: clawx_ingress_main.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	$(CC) $(HOST_CFLAGS) $(CPPFLAGS) clawx_ingress_main.c $(LIB_SRCS) -o $(BUILD_DIR)/clawx_sensor_ingress

test: host test_sensor_ingress.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	$(CC) $(HOST_CFLAGS) $(CPPFLAGS) test_sensor_ingress.c $(LIB_SRCS) -o $(BUILD_DIR)/test_sensor_ingress
	./$(BUILD_DIR)/test_sensor_ingress

x86_64: clawx_ingress_main.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	$(QCC) -Vgcc_ntox86_64 $(QNX_CFLAGS) $(CPPFLAGS) clawx_ingress_main.c $(LIB_SRCS) -o $(BUILD_DIR)/clawx_sensor_ingress_x86_64 $(QNX_LDLIBS)

aarch64le: clawx_ingress_main.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	$(QCC) -Vgcc_ntoaarch64le $(QNX_CFLAGS) $(CPPFLAGS) clawx_ingress_main.c $(LIB_SRCS) -o $(BUILD_DIR)/clawx_sensor_ingress_aarch64le $(QNX_LDLIBS)

native: clawx_ingress_main.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	clang $(QNX_CFLAGS) $(CPPFLAGS) clawx_ingress_main.c $(LIB_SRCS) -o $(BUILD_DIR)/clawx_sensor_ingress $(QNX_LDLIBS)

clean:
	rm -rf $(BUILD_DIR)
