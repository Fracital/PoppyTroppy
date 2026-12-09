#include "pop_xml.h"

#include <ctype.h>
#include <string.h>

typedef struct xml_cursor {
    const char *src;
    size_t len;
    size_t pos;
} xml_cursor_t;

static void skip_ws(xml_cursor_t *c) {
    while (c->pos < c->len && isspace((unsigned char)c->src[c->pos])) {
        c->pos++;
    }
}

static bool starts_with(const xml_cursor_t *c, const char *lit) {
    size_t n = strlen(lit);
    if (c->pos + n > c->len) {
        return false;
    }
    return memcmp(c->src + c->pos, lit, n) == 0;
}

static bool is_name_char(unsigned char ch) {
    return isalnum(ch) || ch == '_' || ch == '-' || ch == ':' || ch == '.';
}

static pop_str_t read_name(xml_cursor_t *c) {
    size_t start = c->pos;
    while (c->pos < c->len && is_name_char((unsigned char)c->src[c->pos])) {
        c->pos++;
    }
    pop_str_t out;
    out.data = c->src + start;
    out.len = c->pos - start;
    return out;
}

static void append_child(pop_xml_node_t *parent, pop_xml_node_t *child) {
    child->parent = parent;
    if (!parent->first_child) {
        parent->first_child = child;
        parent->last_child = child;
    } else {
        parent->last_child->next_sibling = child;
        parent->last_child = child;
    }
}

static void append_text(pop_arena_t *arena, pop_xml_node_t *node, pop_str_t chunk) {
    if (chunk.len == 0) {
        return;
    }
    if (node->text.len == 0) {
        node->text = chunk;
        return;
    }
    /* Concatenate in arena when an XML comment splits a single text body. */
    size_t total = node->text.len + chunk.len;
    char *joined = (char *)pop_arena_alloc(arena, total + 1, 1);
    if (!joined) {
        return;
    }
    memcpy(joined, node->text.data, node->text.len);
    memcpy(joined + node->text.len, chunk.data, chunk.len);
    joined[total] = '\0';
    node->text.data = joined;
    node->text.len = total;
}

static bool skip_until(xml_cursor_t *c, const char *delim) {
    size_t dlen = strlen(delim);
    while (c->pos + dlen <= c->len) {
        if (memcmp(c->src + c->pos, delim, dlen) == 0) {
            c->pos += dlen;
            return true;
        }
        c->pos++;
    }
    c->pos = c->len;
    return false;
}

bool pop_xml_parse(pop_arena_t *arena, const char *src, size_t len, pop_xml_doc_t *out_doc) {
    if (!arena || !src || !out_doc) {
        return false;
    }
    memset(out_doc, 0, sizeof(*out_doc));

    xml_cursor_t c;
    c.src = src;
    c.len = len;
    c.pos = 0;

    /* Strip UTF-8 BOM if present. */
    if (c.len >= 3 && (unsigned char)c.src[0] == 0xEF &&
        (unsigned char)c.src[1] == 0xBB && (unsigned char)c.src[2] == 0xBF) {
        c.pos = 3;
    }

    pop_xml_node_t *current = NULL;

    while (c.pos < c.len) {
        if (c.src[c.pos] != '<') {
            size_t start = c.pos;
            while (c.pos < c.len && c.src[c.pos] != '<') {
                c.pos++;
            }
            if (current) {
                pop_str_t chunk;
                chunk.data = c.src + start;
                chunk.len = c.pos - start;
                pop_str_t trimmed = pop_str_trim(chunk);
                if (trimmed.len > 0) {
                    append_text(arena, current, chunk);
                }
            }
            continue;
        }

        if (starts_with(&c, "<!--")) {
            c.pos += 4;
            if (!skip_until(&c, "-->")) {
                return false;
            }
            continue;
        }

        if (starts_with(&c, "<![CDATA[")) {
            c.pos += 9;
            size_t start = c.pos;
            if (!skip_until(&c, "]]>")) {
                return false;
            }
            if (current) {
                pop_str_t chunk;
                chunk.data = c.src + start;
                chunk.len = (c.pos - 3) - start;
                append_text(arena, current, chunk);
            }
            continue;
        }

        if (starts_with(&c, "<?")) {
            c.pos += 2;
            if (!skip_until(&c, "?>")) {
                return false;
            }
            continue;
        }

        if (starts_with(&c, "<!")) {
            c.pos += 2;
            if (!skip_until(&c, ">")) {
                return false;
            }
            continue;
        }

        if (starts_with(&c, "</")) {
            c.pos += 2;
            skip_ws(&c);
            pop_str_t close_tag = read_name(&c);
            skip_ws(&c);
            if (c.pos < c.len && c.src[c.pos] == '>') {
                c.pos++;
            }
            /* Unwind to matching open element if tags are mildly imbalanced. */
            pop_xml_node_t *walk = current;
            while (walk && !pop_str_eq_slice(walk->tag, close_tag)) {
                walk = walk->parent;
            }
            if (walk) {
                walk->text = pop_str_trim(walk->text);
                current = walk->parent;
            }
            continue;
        }

        /* Opening element tag. */
        c.pos++; /* consume '<' */
        skip_ws(&c);
        pop_str_t tag = read_name(&c);
        if (tag.len == 0) {
            return false;
        }

        pop_xml_node_t *node = (pop_xml_node_t *)pop_arena_alloc(
            arena, sizeof(pop_xml_node_t), sizeof(void *));
        if (!node) {
            return false;
        }
        node->tag = tag;
        out_doc->node_count++;

        pop_xml_attr_t *last_attr = NULL;
        bool self_closing = false;

        while (c.pos < c.len) {
            skip_ws(&c);
            if (c.pos >= c.len) {
                return false;
            }
            if (c.src[c.pos] == '>') {
                c.pos++;
                break;
            }
            if (c.src[c.pos] == '/' && c.pos + 1 < c.len && c.src[c.pos + 1] == '>') {
                c.pos += 2;
                self_closing = true;
                break;
            }

            pop_str_t aname = read_name(&c);
            if (aname.len == 0) {
                return false;
            }
            skip_ws(&c);

            pop_str_t aval = { NULL, 0 };
            if (c.pos < c.len && c.src[c.pos] == '=') {
                c.pos++;
                skip_ws(&c);
                if (c.pos < c.len && (c.src[c.pos] == '"' || c.src[c.pos] == '\'')) {
                    char quote = c.src[c.pos++];
                    size_t vstart = c.pos;
                    while (c.pos < c.len && c.src[c.pos] != quote) {
                        c.pos++;
                    }
                    aval.data = c.src + vstart;
                    aval.len = c.pos - vstart;
                    if (c.pos < c.len && c.src[c.pos] == quote) {
                        c.pos++;
                    }
                }
            }

            pop_xml_attr_t *attr = (pop_xml_attr_t *)pop_arena_alloc(
                arena, sizeof(pop_xml_attr_t), sizeof(void *));
            if (!attr) {
                return false;
            }
            attr->name = aname;
            attr->value = aval;
            if (!node->attrs) {
                node->attrs = attr;
            } else {
                last_attr->next = attr;
            }
            last_attr = attr;
            out_doc->attr_count++;
        }

        if (current) {
            append_child(current, node);
        } else if (!out_doc->root) {
            out_doc->root = node;
        }

        if (!self_closing) {
            current = node;
        }
    }

    return out_doc->root != NULL;
}

const pop_xml_node_t *pop_xml_find_child(const pop_xml_node_t *node, const char *tag) {
    if (!node || !tag) {
        return NULL;
    }
    for (const pop_xml_node_t *ch = node->first_child; ch; ch = ch->next_sibling) {
        if (pop_str_eq(ch->tag, tag)) {
            return ch;
        }
    }
    return NULL;
}

bool pop_xml_get_attr(const pop_xml_node_t *node, const char *name, pop_str_t *out_val) {
    if (!node || !name) {
        return false;
    }
    for (const pop_xml_attr_t *a = node->attrs; a; a = a->next) {
        if (pop_str_eq(a->name, name)) {
            if (out_val) {
                *out_val = a->value;
            }
            return true;
        }
    }
    return false;
}

pop_str_t pop_xml_child_text(const pop_xml_node_t *node, const char *tag) {
    const pop_xml_node_t *ch = pop_xml_find_child(node, tag);
    if (!ch) {
        pop_str_t empty = { NULL, 0 };
        return empty;
    }
    return ch->text;
}
