CC ?= gcc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Wpedantic -D_XOPEN_SOURCE=700 -pthread
LDFLAGS ?= -pthread -lsqlite3

TARGET = poppytroppy-server

all: $(TARGET)

$(TARGET): src/main.c src/sfs2x.c src/sfs2x.h
	$(CC) $(CFLAGS) src/main.c src/sfs2x.c -o $(TARGET) $(LDFLAGS)

clean:
	rm -f $(TARGET)

.PHONY: all clean
