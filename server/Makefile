CC ?= gcc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic -D_XOPEN_SOURCE=700 -pthread
LDFLAGS ?= -pthread -lsqlite3
HOLYWISP_INC ?= /home/dev/src/holyWisp/include
HW_INCFLAGS = $(if $(wildcard $(HOLYWISP_INC)/holywisp/app.h),-I$(HOLYWISP_INC),) -Iinclude

TARGET = poppytroppy-server
HW_SO  = libhw_poppytroppy.so
TEST_BIN = test_hw_poppytroppy

all: $(TARGET) $(HW_SO)

$(TARGET): src/main.c src/sfs2x.c src/sfs2x.h src/pt_core.h
	$(CC) $(CFLAGS) src/main.c src/sfs2x.c -o $(TARGET) $(LDFLAGS)

$(HW_SO): src/hw_module.c src/main.c src/sfs2x.c src/sfs2x.h src/pt_core.h include/holywisp/app.h
	$(CC) $(CFLAGS) $(HW_INCFLAGS) -DPOPPYTROPPY_HW_MODULE -fPIC -shared \
		src/hw_module.c src/main.c src/sfs2x.c -o $(HW_SO) $(LDFLAGS)

$(TEST_BIN): test_hw_poppytroppy.c src/sfs2x.c src/sfs2x.h include/holywisp/app.h
	$(CC) $(CFLAGS) $(HW_INCFLAGS) test_hw_poppytroppy.c src/sfs2x.c -o $(TEST_BIN) -pthread -ldl

test: $(HW_SO) $(TEST_BIN)
	./$(TEST_BIN)

clean:
	rm -f $(TARGET) $(HW_SO) $(TEST_BIN)

.PHONY: all test clean
