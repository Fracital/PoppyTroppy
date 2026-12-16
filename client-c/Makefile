CC      ?= cc
CFLAGS  := -std=c11 -O2 -Wall -Wextra -Wpedantic -Iinclude
LDFLAGS := -lm

TARGET        := poppytroppy
LEGACY_TARGET := poppytroppy-client
SRCS          := src/pop_arena.c src/pop_xml.c src/pop_scene.c src/pop_engine.c src/pop_cli.c src/main.c
HDRS          := include/pop_arena.h include/pop_xml.h include/pop_scene.h include/pop_engine.h include/pop_cli.h

GTK_PKGS := gtk+-3.0 cairo libpng zlib
HAVE_GTK3 ?= $(shell pkg-config --exists $(GTK_PKGS) 2>/dev/null && echo 1 || echo 0)

ifeq ($(HAVE_GTK3),1)
SRCS    += src/pop_gaf.c src/pop_avatar.c src/pop_gui.c
HDRS    += include/pop_gaf.h include/pop_avatar.h include/pop_gui.h
CFLAGS  += -DPOP_HAVE_GTK3 $(shell pkg-config --cflags $(GTK_PKGS))
LDFLAGS := $(shell pkg-config --libs $(GTK_PKGS)) -lm
endif

OBJS   := $(SRCS:.c=.o)
PREFIX ?= $(HOME)/.local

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
	rm -f src/*.o $(TARGET) $(LEGACY_TARGET)
