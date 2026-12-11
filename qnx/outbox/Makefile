CC ?= cc
QCC ?= qcc
HOST_CFLAGS ?= -std=c99 -Wall -Wextra -Werror -pedantic -O2
QNX_CFLAGS ?= -std=c99 -D_QNX_SOURCE -Wall -Wextra -Werror -O2
CPPFLAGS = -I../../engine/include -I../ingress -I.
HOST_TEST_LDLIBS = -lpthread

BUILD_DIR = build
LIB_SRCS = outbox.c ../ingress/hmac_sha256.c ../../engine/src/clawx_engine.c
HDRS = outbox.h ../ingress/hmac_sha256.h ../../engine/include/clawx_engine.h

.PHONY: all test x86_64 aarch64le test-x86_64 clean

all: test

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

test: test_outbox.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	$(CC) $(HOST_CFLAGS) $(CPPFLAGS) test_outbox.c $(LIB_SRCS) -o $(BUILD_DIR)/test_outbox $(HOST_TEST_LDLIBS)
	./$(BUILD_DIR)/test_outbox

test-x86_64: test_outbox.c $(LIB_SRCS) $(HDRS) | $(BUILD_DIR)
	$(QCC) -Vgcc_ntox86_64 $(QNX_CFLAGS) $(CPPFLAGS) test_outbox.c $(LIB_SRCS) -o $(BUILD_DIR)/test_outbox_x86_64 -lsocket

x86_64: outbox.c $(HDRS) | $(BUILD_DIR)
	$(QCC) -Vgcc_ntox86_64 $(QNX_CFLAGS) $(CPPFLAGS) -c outbox.c -o $(BUILD_DIR)/outbox_x86_64.o

aarch64le: outbox.c $(HDRS) | $(BUILD_DIR)
	$(QCC) -Vgcc_ntoaarch64le $(QNX_CFLAGS) $(CPPFLAGS) -c outbox.c -o $(BUILD_DIR)/outbox_aarch64le.o

clean:
	rm -rf $(BUILD_DIR)
