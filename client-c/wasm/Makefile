EMCC ?= /home/dev/emsdk/upstream/emscripten/emcc

CFLAGS = -std=c11 -O2 -Wall -Wextra -Werror -I../include -Isrc

SRCS = \
	../src/pop_arena.c \
	../src/pop_xml.c \
	../src/pop_scene.c \
	../src/pop_engine.c \
	../src/pop_gaf.c \
	../src/pop_avatar.c \
	src/pop_dom.c \
	src/wasm_main.c

EXPORTED_FUNCS = ["_malloc","_free","_popc_init","_popc_resize","_popc_load_bundle","_popc_load_gaf_layer","_popc_load_rig_bundle","_popc_load_nav_bundle","_popc_load_quickpick_npcs","_popc_load_part_gaf","_popc_get_hit_table_json","_popc_render_hit_gaf","_popc_load_hit_mask","_popc_scene_ready","_popc_ui_event","_popc_login_result","_popc_travel_scene","_popc_get_look_json","_popc_set_look_preset","_popc_set_look_color","_popc_set_look_part","_popc_logout","_popc_mp_peer_update","_popc_mp_peer_remove","_popc_mp_clear","_popc_frame","_popc_key","_popc_pointer","_popc_get_stats"]
EXPORTED_RUNTIME = ["ccall","cwrap","UTF8ToString","stringToUTF8","stringToNewUTF8","lengthBytesUTF8","HEAPU8"]

EMFLAGS = \
	-sWASM=1 \
	-sALLOW_MEMORY_GROWTH=1 \
	-sINITIAL_MEMORY=33554432 \
	-sMODULARIZE=1 \
	-sEXPORT_NAME=PoppyTroppyWasm \
	-sEXPORTED_FUNCTIONS='$(EXPORTED_FUNCS)' \
	-sEXPORTED_RUNTIME_METHODS='$(EXPORTED_RUNTIME)' \
	-lm

DIST_DIR = dist

.PHONY: all clean

all: $(DIST_DIR)/popc.js $(DIST_DIR)/index.html $(DIST_DIR)/pop-config.json $(DIST_DIR)/pm

$(DIST_DIR):
	mkdir -p $(DIST_DIR)

$(DIST_DIR)/popc.js: $(SRCS) | $(DIST_DIR)
	$(EMCC) $(CFLAGS) $(SRCS) $(EMFLAGS) -o $(DIST_DIR)/popc.js

$(DIST_DIR)/index.html: index.html | $(DIST_DIR)
	cp index.html $(DIST_DIR)/index.html

$(DIST_DIR)/pop-config.json: pop-config.json | $(DIST_DIR)
	cp pop-config.json $(DIST_DIR)/pop-config.json

$(DIST_DIR)/pm: pm | $(DIST_DIR)
	rm -rf $(DIST_DIR)/pm
	cp -r pm $(DIST_DIR)/pm

clean:
	rm -rf $(DIST_DIR)
