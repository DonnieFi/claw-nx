CC ?= cc
QCC ?= qcc
HOST_CFLAGS ?= -std=c99 -Wall -Wextra -Werror -pedantic -O2
QNX_CFLAGS ?= -std=c99 -D_QNX_SOURCE -Wall -Wextra -Werror -O2
CPPFLAGS = -I../../engine/include -I../ingress -I.
HOST_TEST_LDLIBS = -lpthread
QNX_LDLIBS = -lsocket -lslog2

BUILD_DIR = build
LIB_SRCS = light_adapter.c ../ingress/hmac_sha256.c
HDRS = light_adapter.h ../ingress/hmac_sha256.h ../../engine/include/clawx_engine.h

.PHONY: all test host x86_64 aarch64le native clean

all: test

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

host: clawx_light_main.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	$(CC) $(HOST_CFLAGS) $(CPPFLAGS) clawx_light_main.c $(LIB_SRCS) -o $(BUILD_DIR)/clawx_light_adapter

test: host test_light_adapter.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	$(CC) $(HOST_CFLAGS) $(CPPFLAGS) test_light_adapter.c $(LIB_SRCS) -o $(BUILD_DIR)/test_light_adapter $(HOST_TEST_LDLIBS)
	./$(BUILD_DIR)/test_light_adapter

x86_64: clawx_light_main.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	$(QCC) -Vgcc_ntox86_64 $(QNX_CFLAGS) $(CPPFLAGS) clawx_light_main.c $(LIB_SRCS) -o $(BUILD_DIR)/clawx_light_adapter_x86_64 $(QNX_LDLIBS)

aarch64le: clawx_light_main.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	$(QCC) -Vgcc_ntoaarch64le $(QNX_CFLAGS) $(CPPFLAGS) clawx_light_main.c $(LIB_SRCS) -o $(BUILD_DIR)/clawx_light_adapter_aarch64le $(QNX_LDLIBS)

native: clawx_light_main.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	clang $(QNX_CFLAGS) $(CPPFLAGS) clawx_light_main.c $(LIB_SRCS) -o $(BUILD_DIR)/clawx_light_adapter $(QNX_LDLIBS)

clean:
	rm -rf $(BUILD_DIR)
