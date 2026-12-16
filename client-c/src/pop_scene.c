#include "pop_scene.h"
#include "pop_xml.h"

#include <stdio.h>
#include <string.h>

static bool read_file_into_arena(pop_arena_t *arena, const char *path, char **out_buf, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long fsize = ftell(fp);
    if (fsize <= 0) {
        fclose(fp);
        return false;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }

    size_t len = (size_t)fsize;
    char *buf = (char *)pop_arena_alloc(arena, len + 1, 1);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t nread = fread(buf, 1, len, fp);
    fclose(fp);
    if (nread != len) {
        return false;
    }
    buf[len] = '\0';
    *out_buf = buf;
    *out_len = len;
    return true;
}

static void parse_rect(const pop_xml_node_t *node, pop_rect_t *rect) {
    if (!node || !rect) {
        return;
    }
    pop_str_to_f32(pop_xml_child_text(node, "left"), &rect->left);
    pop_str_to_f32(pop_xml_child_text(node, "top"), &rect->top);
    pop_str_to_f32(pop_xml_child_text(node, "right"), &rect->right);
    pop_str_to_f32(pop_xml_child_text(node, "bottom"), &rect->bottom);
}

static size_t count_children_named(const pop_xml_node_t *parent, const char *tag) {
    size_t n = 0;
    if (!parent) {
        return 0;
    }
    for (const pop_xml_node_t *ch = parent->first_child; ch; ch = ch->next_sibling) {
        if (pop_str_eq(ch->tag, tag)) {
            n++;
        }
    }
    return n;
}

static void parse_csv_assets(pop_arena_t *arena, pop_str_t csv, pop_scene_t *scene) {
    csv = pop_str_trim(csv);
    if (csv.len == 0) {
        return;
    }

    size_t count = 0;
    size_t pos = 0;
    while (pos < csv.len) {
        size_t start = pos;
        while (pos < csv.len && csv.data[pos] != ',') {
            pos++;
        }
        pop_str_t item = { csv.data + start, pos - start };
        if (pop_str_trim(item).len > 0) {
            count++;
        }
        if (pos < csv.len && csv.data[pos] == ',') {
            pos++;
        }
    }
    if (count == 0) {
        return;
    }

    pop_str_t *arr = (pop_str_t *)pop_arena_alloc(arena, count * sizeof(pop_str_t), sizeof(void *));
    if (!arr) {
        return;
    }

    size_t idx = 0;
    pos = 0;
    while (pos < csv.len && idx < count) {
        size_t start = pos;
        while (pos < csv.len && csv.data[pos] != ',') {
            pos++;
        }
        pop_str_t item = pop_str_trim((pop_str_t){ csv.data + start, pos - start });
        if (item.len > 0) {
            arr[idx++] = item;
        }
        if (pos < csv.len && csv.data[pos] == ',') {
            pos++;
        }
    }

    scene->assets = arr;
    scene->asset_count = idx;
}

static void parse_scene_node(pop_arena_t *arena, const pop_xml_node_t *scene_node, pop_scene_t *scene) {
    scene->scene_type = pop_xml_child_text(scene_node, "sceneType");
    parse_rect(pop_xml_find_child(scene_node, "bounds"), &scene->bounds);
    parse_rect(pop_xml_find_child(scene_node, "cameraLimits"), &scene->camera_limits);

    /* Fallback if cameraLimits is omitted in a scene file. */
    if (scene->camera_limits.right <= scene->camera_limits.left &&
        scene->bounds.right > scene->bounds.left) {
        scene->camera_limits = scene->bounds;
    }

    parse_csv_assets(arena, pop_xml_child_text(scene_node, "assets"), scene);

    const pop_xml_node_t *player_node = pop_xml_find_child(scene_node, "player");
    if (player_node) {
        const pop_xml_node_t *pos_node = pop_xml_find_child(player_node, "defaultPosition");
        if (pos_node) {
            pop_str_to_f32(pop_xml_child_text(pos_node, "x"), &scene->player_spawn_x);
            pop_str_to_f32(pop_xml_child_text(pos_node, "y"), &scene->player_spawn_y);
        }
        pop_str_t dir = pop_xml_child_text(player_node, "defaultDirection");
        scene->player_facing_left = pop_str_eq(dir, "left");
    }

    const pop_xml_node_t *layers_node = pop_xml_find_child(scene_node, "layers");
    size_t n = count_children_named(layers_node, "layer");
    if (n > 0) {
        pop_layer_t *layers = (pop_layer_t *)pop_arena_alloc(
            arena, n * sizeof(pop_layer_t), sizeof(void *));
        if (layers) {
            size_t i = 0;
            for (const pop_xml_node_t *ch = layers_node->first_child; ch && i < n; ch = ch->next_sibling) {
                if (!pop_str_eq(ch->tag, "layer")) {
                    continue;
                }
                pop_layer_t *L = &layers[i++];
                pop_xml_get_attr(ch, "id", &L->id);
                pop_xml_get_attr(ch, "event", &L->event);
                pop_str_t hit_attr = { NULL, 0 };
                if (pop_xml_get_attr(ch, "hit", &hit_attr)) {
                    L->is_hit = pop_str_eq(hit_attr, "true");
                }
                L->asset = pop_xml_child_text(ch, "asset");
                pop_str_to_f32(pop_xml_child_text(ch, "offsetX"), &L->offset_x);
                pop_str_to_f32(pop_xml_child_text(ch, "offsetY"), &L->offset_y);
                L->rate = 1.0f;
                pop_str_t rate_txt = pop_xml_child_text(ch, "rate");
                if (rate_txt.len > 0) {
                    pop_str_to_f32(rate_txt, &L->rate);
                }
            }
            scene->layers = layers;
            scene->layer_count = i;
        }
    }
}

static void parse_hits_node(pop_arena_t *arena, const pop_xml_node_t *hits_node, pop_scene_t *scene) {
    size_t n = count_children_named(hits_node, "hit");
    if (n == 0) {
        return;
    }
    pop_hit_t *hits = (pop_hit_t *)pop_arena_alloc(arena, n * sizeof(pop_hit_t), sizeof(void *));
    if (!hits) {
        return;
    }
    size_t i = 0;
    for (const pop_xml_node_t *ch = hits_node->first_child; ch && i < n; ch = ch->next_sibling) {
        if (!pop_str_eq(ch->tag, "hit")) {
            continue;
        }
        pop_hit_t *H = &hits[i++];
        pop_xml_get_attr(ch, "id", &H->id);
        pop_str_t col = { NULL, 0 };
        if (pop_xml_get_attr(ch, "color", &col)) {
            H->has_color = pop_str_to_u32(col, &H->color);
        }
        pop_str_t plat = { NULL, 0 };
        if (pop_xml_get_attr(ch, "platform", &plat)) {
            H->is_platform = pop_str_eq(plat, "true");
        }
        const pop_xml_node_t *comp = pop_xml_find_child(ch, "component");
        if (comp) {
            pop_xml_get_attr(comp, "type", &H->type);
            const pop_xml_node_t *vel = pop_xml_find_child(comp, "velocity");
            if (vel) {
                pop_str_to_f32(pop_xml_child_text(vel, "x"), &H->bounce_vx);
                pop_str_to_f32(pop_xml_child_text(vel, "y"), &H->bounce_vy);
            }
        }
    }
    scene->hits = hits;
    scene->hit_count = i;
}

static void parse_doors_node(pop_arena_t *arena, const pop_xml_node_t *doors_node, pop_scene_t *scene) {
    size_t n = count_children_named(doors_node, "door");
    if (n == 0) {
        return;
    }
    pop_door_t *doors = (pop_door_t *)pop_arena_alloc(arena, n * sizeof(pop_door_t), sizeof(void *));
    if (!doors) {
        return;
    }
    size_t i = 0;
    for (const pop_xml_node_t *ch = doors_node->first_child; ch && i < n; ch = ch->next_sibling) {
        if (!pop_str_eq(ch->tag, "door")) {
            continue;
        }
        pop_door_t *D = &doors[i++];
        pop_xml_get_attr(ch, "id", &D->id);
        D->target_scene = pop_xml_child_text(ch, "scene");
        D->direction = pop_xml_child_text(ch, "direction");
        pop_str_to_f32(pop_xml_child_text(ch, "x"), &D->x);
        pop_str_to_f32(pop_xml_child_text(ch, "y"), &D->y);
        const pop_xml_node_t *lbl = pop_xml_find_child(ch, "label");
        if (lbl) {
            D->label_text = pop_xml_child_text(lbl, "text");
            D->label_type = pop_xml_child_text(lbl, "type");
        }
    }
    scene->doors = doors;
    scene->door_count = i;
}

static void parse_npcs_node(pop_arena_t *arena, const pop_xml_node_t *npcs_node, pop_scene_t *scene) {
    size_t n = count_children_named(npcs_node, "npc");
    if (n == 0) {
        return;
    }
    pop_npc_t *npcs = (pop_npc_t *)pop_arena_alloc(arena, n * sizeof(pop_npc_t), sizeof(void *));
    if (!npcs) {
        return;
    }
    size_t i = 0;
    for (const pop_xml_node_t *ch = npcs_node->first_child; ch && i < n; ch = ch->next_sibling) {
        if (!pop_str_eq(ch->tag, "npc")) {
            continue;
        }
        pop_npc_t *N = &npcs[i++];
        pop_xml_get_attr(ch, "id", &N->id);
        pop_xml_get_attr(ch, "event", &N->event);
        pop_xml_get_attr(ch, "variant", &N->variant);
        pop_xml_get_attr(ch, "questMarker", &N->quest_marker);
        N->movie_clip = pop_str_trim(pop_xml_child_text(ch, "movieClip"));

        const pop_xml_node_t *pos = pop_xml_find_child(ch, "position");
        if (pos) {
            pop_str_to_f32(pop_xml_child_text(pos, "x"), &N->x);
            pop_str_to_f32(pop_xml_child_text(pos, "y"), &N->y);
        }
        const pop_xml_node_t *rng = pop_xml_find_child(ch, "range");
        if (rng) {
            pop_str_to_f32(pop_xml_child_text(rng, "x"), &N->range_x);
            pop_str_to_f32(pop_xml_child_text(rng, "y"), &N->range_y);
        }
        const pop_xml_node_t *skin = pop_xml_find_child(ch, "skin");
        if (skin) {
            pop_str_to_u32(pop_xml_child_text(skin, "skinColor"), &N->skin_color);
            pop_str_to_u32(pop_xml_child_text(skin, "hairColor"), &N->hair_color);
        }
        N->facing_left = pop_str_eq(pop_xml_child_text(ch, "direction"), "left");
    }
    scene->npcs = npcs;
    scene->npc_count = i;
}

static void parse_items_node(pop_arena_t *arena, const pop_xml_node_t *items_node, pop_scene_t *scene) {
    size_t n = count_children_named(items_node, "item");
    if (n == 0) {
        return;
    }
    pop_item_t *items = (pop_item_t *)pop_arena_alloc(arena, n * sizeof(pop_item_t), sizeof(void *));
    if (!items) {
        return;
    }
    memset(items, 0, n * sizeof(pop_item_t));
    size_t i = 0;
    for (const pop_xml_node_t *ch = items_node->first_child; ch && i < n; ch = ch->next_sibling) {
        if (!pop_str_eq(ch->tag, "item")) {
            continue;
        }
        pop_item_t *I = &items[i++];
        I->id = pop_xml_child_text(ch, "id");
        if (I->id.len == 0) {
            pop_xml_get_attr(ch, "id", &I->id);
        }
        I->asset = pop_xml_child_text(ch, "asset");
        pop_str_to_f32(pop_xml_child_text(ch, "x"), &I->x);
        pop_str_to_f32(pop_xml_child_text(ch, "y"), &I->y);
        const pop_xml_node_t *lbl = pop_xml_find_child(ch, "label");
        if (lbl) {
            I->label = pop_xml_child_text(lbl, "text");
        }
    }
    scene->items = items;
    scene->item_count = i;
}

static void parse_dialogs_node(pop_arena_t *arena, const pop_xml_node_t *dialogs_node, pop_scene_t *scene) {
    size_t total = 0;
    for (const pop_xml_node_t *ch = dialogs_node->first_child; ch; ch = ch->next_sibling) {
        if (!pop_str_eq(ch->tag, "character")) {
            continue;
        }
        for (const pop_xml_node_t *item = ch->first_child; item; item = item->next_sibling) {
            if (pop_str_eq(item->tag, "statement") || pop_str_eq(item->tag, "conversation")) {
                total++;
            }
        }
    }
    if (total == 0) {
        return;
    }

    pop_dialog_entry_t *entries = (pop_dialog_entry_t *)pop_arena_alloc(
        arena, total * sizeof(pop_dialog_entry_t), sizeof(void *));
    if (!entries) {
        return;
    }
    memset(entries, 0, total * sizeof(pop_dialog_entry_t));

    size_t idx = 0;
    for (const pop_xml_node_t *ch = dialogs_node->first_child; ch && idx < total; ch = ch->next_sibling) {
        if (!pop_str_eq(ch->tag, "character")) {
            continue;
        }
        pop_str_t char_id = { NULL, 0 };
        pop_xml_get_attr(ch, "id", &char_id);

        for (const pop_xml_node_t *item = ch->first_child; item && idx < total; item = item->next_sibling) {
            bool is_stmt = pop_str_eq(item->tag, "statement");
            bool is_conv = pop_str_eq(item->tag, "conversation");
            if (!is_stmt && !is_conv) {
                continue;
            }
            pop_dialog_entry_t *E = &entries[idx++];
            E->character_id = char_id;
            pop_xml_get_attr(item, "id", &E->id);
            pop_xml_get_attr(item, "event", &E->event);
            pop_xml_get_attr(item, "triggeredByEvent", &E->triggered_by_event);
            pop_xml_get_attr(item, "link", &E->link);
            pop_xml_get_attr(item, "linkEntityId", &E->link_entity_id);
            pop_xml_get_attr(item, "triggerEvent", &E->trigger_event);
            pop_xml_get_attr(item, "triggerEventArgs", &E->trigger_event_args);

            if (is_stmt) {
                E->text = pop_str_trim(item->text);
                E->is_conversation = false;
            } else {
                E->is_conversation = true;
                size_t ex_n = count_children_named(item, "exchange");
                if (ex_n > 0) {
                    pop_dialog_exchange_t *exs = (pop_dialog_exchange_t *)pop_arena_alloc(
                        arena, ex_n * sizeof(pop_dialog_exchange_t), sizeof(void *));
                    if (exs) {
                        memset(exs, 0, ex_n * sizeof(pop_dialog_exchange_t));
                        size_t ei = 0;
                        for (const pop_xml_node_t *ex = item->first_child; ex && ei < ex_n; ex = ex->next_sibling) {
                            if (!pop_str_eq(ex->tag, "exchange")) {
                                continue;
                            }
                            pop_dialog_exchange_t *X = &exs[ei++];
                            const pop_xml_node_t *q = pop_xml_find_child(ex, "question");
                            if (q) {
                                X->question = pop_str_trim(q->text);
                                pop_xml_get_attr(q, "link", &X->question_link);
                                pop_xml_get_attr(q, "linkEntityId", &X->question_link_entity);
                                pop_xml_get_attr(q, "triggerEvent", &X->question_trigger_event);
                                pop_xml_get_attr(q, "triggerEventArgs", &X->question_trigger_args);
                            }
                            const pop_xml_node_t *a = pop_xml_find_child(ex, "answer");
                            if (a) {
                                X->answer = pop_str_trim(a->text);
                                pop_xml_get_attr(a, "link", &X->answer_link);
                                pop_xml_get_attr(a, "linkEntityId", &X->answer_link_entity);
                                pop_xml_get_attr(a, "triggerEvent", &X->answer_trigger_event);
                                pop_xml_get_attr(a, "triggerEventArgs", &X->answer_trigger_args);
                            }
                        }
                        E->exchanges = exs;
                        E->exchange_count = ei;
                    }
                }
            }
        }
    }

    scene->dialogs = entries;
    scene->dialog_count = idx;
}

/*
 * Strip XML comments (<!-- ... -->) in place before DOM parsing so commented
 * tags in merged scene bundles (such as legacy tracks in sounds.xml) cannot
 * leak into parsed scene data.
 */
static void strip_xml_comments_in_place(char *buf, size_t *io_len) {
    size_t len = *io_len;
    size_t r = 0;
    size_t w = 0;
    while (r < len) {
        if (r + 4 <= len && memcmp(buf + r, "<!--", 4) == 0) {
            r += 4;
            while (r + 3 <= len && memcmp(buf + r, "-->", 3) != 0) {
                r++;
            }
            if (r + 3 <= len) {
                r += 3;
            } else {
                r = len;
            }
            continue;
        }
        buf[w++] = buf[r++];
    }
    buf[w] = '\0';
    *io_len = w;
}

bool pop_scene_load_bundle(pop_arena_t *arena, const char *path, pop_scene_t *out_scene) {
    if (!arena || !path || !out_scene) {
        return false;
    }
    memset(out_scene, 0, sizeof(*out_scene));

    char *raw = NULL;
    size_t raw_len = 0;
    if (!read_file_into_arena(arena, path, &raw, &raw_len)) {
        return false;
    }
    strip_xml_comments_in_place(raw, &raw_len);

    char *path_copy = pop_arena_strdup_slice(arena, pop_str_from_cstr(path));
    if (!path_copy) {
        return false;
    }
    out_scene->source_path = pop_str_from_cstr(path_copy);

    pop_xml_doc_t doc;
    if (!pop_xml_parse(arena, raw, raw_len, &doc)) {
        return false;
    }
    out_scene->xml_nodes_parsed = doc.node_count;

    if (pop_str_eq(doc.root->tag, "scene")) {
        parse_scene_node(arena, doc.root, out_scene);
        return true;
    }
    if (!pop_str_eq(doc.root->tag, "merged")) {
        return false;
    }

    for (const pop_xml_node_t *f = doc.root->first_child; f; f = f->next_sibling) {
        if (!pop_str_eq(f->tag, "file")) {
            continue;
        }
        pop_str_t fpath = { NULL, 0 };
        if (!pop_xml_get_attr(f, "path", &fpath)) {
            continue;
        }
        if (pop_str_eq(fpath, "/scene.xml")) {
            const pop_xml_node_t *sn = pop_xml_find_child(f, "scene");
            if (sn) {
                parse_scene_node(arena, sn, out_scene);
            }
        } else if (pop_str_eq(fpath, "/hits.xml")) {
            const pop_xml_node_t *hn = pop_xml_find_child(f, "hits");
            if (hn) {
                parse_hits_node(arena, hn, out_scene);
            }
        } else if (pop_str_eq(fpath, "/doors.xml")) {
            const pop_xml_node_t *dn = pop_xml_find_child(f, "doors");
            if (dn) {
                parse_doors_node(arena, dn, out_scene);
            }
        } else if (pop_str_eq(fpath, "/npcs.xml")) {
            const pop_xml_node_t *nn = pop_xml_find_child(f, "npcs");
            if (nn) {
                parse_npcs_node(arena, nn, out_scene);
            }
        } else if (pop_str_eq(fpath, "/items.xml")) {
            const pop_xml_node_t *in = pop_xml_find_child(f, "items");
            if (in) {
                parse_items_node(arena, in, out_scene);
            }
        } else if (pop_str_eq(fpath, "/dialog.xml")) {
            const pop_xml_node_t *dn = pop_xml_find_child(f, "dialogs");
            if (dn) {
                parse_dialogs_node(arena, dn, out_scene);
            }
        }
    }

    return out_scene->layer_count > 0 || out_scene->bounds.right > out_scene->bounds.left ||
           out_scene->asset_count > 0 || out_scene->scene_type.len > 0;
}
