#ifndef POP_XML_H
#define POP_XML_H

#include "pop_arena.h"

typedef struct pop_xml_attr {
    pop_str_t name;
    pop_str_t value;
    struct pop_xml_attr *next;
} pop_xml_attr_t;

typedef struct pop_xml_node {
    pop_str_t tag;
    pop_str_t text;
    pop_xml_attr_t *attrs;
    struct pop_xml_node *parent;
    struct pop_xml_node *first_child;
    struct pop_xml_node *last_child;
    struct pop_xml_node *next_sibling;
} pop_xml_node_t;

typedef struct pop_xml_doc {
    pop_xml_node_t *root;
    size_t node_count;
    size_t attr_count;
} pop_xml_doc_t;

/*
 * Parse an XML buffer into an arena-backed tree.
 * Returns true on success; slices point into src unless comments split text,
 * in which case the joined text is copied into the arena.
 */
bool pop_xml_parse(pop_arena_t *arena, const char *src, size_t len, pop_xml_doc_t *out_doc);

const pop_xml_node_t *pop_xml_find_child(const pop_xml_node_t *node, const char *tag);
bool pop_xml_get_attr(const pop_xml_node_t *node, const char *name, pop_str_t *out_val);
pop_str_t pop_xml_child_text(const pop_xml_node_t *node, const char *tag);

#endif
