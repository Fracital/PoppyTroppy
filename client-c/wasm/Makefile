EMCC ?= /home/dev/emsdk/upstream/emscripten/emcc

CFLAGS = -std=c11 -O2 -Wall -Wextra -Werror -I../include

SRCS = \
	../src/pop_arena.c \
	../src/pop_xml.c \
	../src/pop_scene.c \
	../src/pop_engine.c \
	src/wasm_main.c

EXPORTED_FUNCS = ["_malloc","_free","_popc_init","_popc_load_bundle","_popc_frame","_popc_key","_popc_pointer","_popc_get_stats","_popc_resize"]
EXPORTED_RUNTIME = ["ccall","cwrap","UTF8ToString","stringToUTF8","lengthBytesUTF8","HEAPU8"]

EMFLAGS = \
	-sWASM=1 \
	-sALLOW_MEMORY_GROWTH=1 \
	-sINITIAL_MEMORY=16777216 \
	-sMODULARIZE=1 \
	-sEXPORT_NAME=PoppyTroppyWasm \
	-sEXPORTED_FUNCTIONS='$(EXPORTED_FUNCS)' \
	-sEXPORTED_RUNTIME_METHODS='$(EXPORTED_RUNTIME)' \
	-lm

DIST_DIR = dist

.PHONY: all clean

all: $(DIST_DIR)/popc.js $(DIST_DIR)/index.html

$(DIST_DIR):
	mkdir -p $(DIST_DIR)

$(DIST_DIR)/popc.js: $(SRCS) | $(DIST_DIR)
	$(EMCC) $(CFLAGS) $(SRCS) $(EMFLAGS) -o $(DIST_DIR)/popc.js

$(DIST_DIR)/index.html: index.html | $(DIST_DIR)
	cp index.html $(DIST_DIR)/index.html

clean:
	rm -rf $(DIST_DIR)
