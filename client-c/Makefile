CC      ?= cc
CFLAGS  := -std=c11 -O2 -Wall -Wextra -Wpedantic -Iinclude
LDFLAGS := -lm

TARGET  := poppytroppy-client
SRCS    := src/pop_arena.c src/pop_xml.c src/pop_scene.c src/pop_engine.c src/main.c
OBJS    := $(SRCS:.c=.o)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

src/%.o: src/%.c include/pop_arena.h include/pop_xml.h include/pop_scene.h include/pop_engine.h
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) $(TARGET)
