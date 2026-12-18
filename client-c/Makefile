CC          ?= cc
POP_VERSION ?= dev

ifeq ($(OS),Windows_NT)
  POP_PLATFORM_DEFAULT := windows-x64
else
  UNAME_S := $(shell uname -s 2>/dev/null || echo Linux)
  UNAME_M := $(shell uname -m 2>/dev/null || echo x86_64)
  ifeq ($(UNAME_S),Darwin)
    ifeq ($(UNAME_M),arm64)
      POP_PLATFORM_DEFAULT := macos-arm64
    else
      POP_PLATFORM_DEFAULT := macos-x64
    endif
  else ifneq (,$(findstring MINGW,$(UNAME_S))$(findstring MSYS,$(UNAME_S))$(findstring CYGWIN,$(UNAME_S)))
    POP_PLATFORM_DEFAULT := windows-x64
  else
    ifeq ($(UNAME_M),aarch64)
      POP_PLATFORM_DEFAULT := linux-arm64
    else ifeq ($(UNAME_M),arm64)
      POP_PLATFORM_DEFAULT := linux-arm64
    else
      POP_PLATFORM_DEFAULT := linux-x64
    endif
  endif
endif

POP_PLATFORM ?= $(POP_PLATFORM_DEFAULT)

ifeq ($(OS),Windows_NT)
  EXE := .exe
else ifeq ($(POP_PLATFORM),windows-x64)
  EXE := .exe
else
  EXE :=
endif

CFLAGS  := -std=c11 -O2 -Wall -Wextra -Wpedantic -Iinclude \
           -DPOP_VERSION=\"$(POP_VERSION)\" -DPOP_PLATFORM=\"$(POP_PLATFORM)\"
LDFLAGS := -lm

TARGET        := poppytroppy$(EXE)
LEGACY_TARGET := poppytroppy-client$(EXE)
SRCS          := src/pop_arena.c src/pop_xml.c src/pop_scene.c src/pop_engine.c src/pop_assets.c src/pop_cli.c src/pop_update.c src/main.c
HDRS          := include/pop_arena.h include/pop_xml.h include/pop_scene.h include/pop_engine.h include/pop_assets.h include/pop_cli.h include/pop_update.h

GTK_PKGS := gtk+-3.0 cairo libpng zlib
ifneq (,$(filter macos-% windows-%,$(POP_PLATFORM)))
  HAVE_GTK3 ?= 0
else ifeq ($(OS),Windows_NT)
  HAVE_GTK3 ?= 0
else
  HAVE_GTK3 ?= $(shell pkg-config --exists $(GTK_PKGS) 2>/dev/null && echo 1 || echo 0)
endif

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
	mkdir -p $(PREFIX)/bin
	install -m755 $(TARGET) $(PREFIX)/bin/$(TARGET)
	@if [ -z "$(EXE)" ]; then \
	  mkdir -p $(PREFIX)/share/bash-completion/completions; \
	  ./$(TARGET) completion bash > $(PREFIX)/share/bash-completion/completions/poppytroppy; \
	fi

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

$(LEGACY_TARGET): $(TARGET)
	cp -f $(TARGET) $(LEGACY_TARGET)

src/%.o: src/%.c $(HDRS)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f src/*.o $(TARGET) $(LEGACY_TARGET)
