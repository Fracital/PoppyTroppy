CC      ?= cc
CFLAGS  := -std=c11 -O2 -Wall -Wextra -Wpedantic -Iinclude
LDFLAGS := -lm

TARGET        := poppytroppy
LEGACY_TARGET := poppytroppy-client
SRCS          := src/pop_arena.c src/pop_xml.c src/pop_scene.c src/pop_engine.c src/pop_cli.c src/main.c
OBJS          := $(SRCS:.c=.o)
HDRS          := include/pop_arena.h include/pop_xml.h include/pop_scene.h include/pop_engine.h include/pop_cli.h

PREFIX        ?= $(HOME)/.local

.PHONY: all clean install

all: $(TARGET) $(LEGACY_TARGET)

install: $(TARGET)
	install -Dm755 $(TARGET) $(PREFIX)/bin/$(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

$(LEGACY_TARGET): $(TARGET)
	cp -f $(TARGET) $(LEGACY_TARGET)

src/%.o: src/%.c $(HDRS)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) $(TARGET) $(LEGACY_TARGET)
