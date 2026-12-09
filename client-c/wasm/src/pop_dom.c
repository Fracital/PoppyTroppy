#include "pop_dom.h"

#include <emscripten/emscripten.h>
#include <stdlib.h>
#include <string.h>

/*
 * KrunkNative-style EM_JS DOM bridge.
 * Handle 0 represents no element; positive integers map to DOM nodes stored
 * in window.__popDom so C owns all screen and HUD state transitions.
 */

EM_JS(uint32_t, pop_js_by_id, (const char *id_ptr), {
    if (typeof document === 'undefined') return 0;
    var el = document.getElementById(UTF8ToString(id_ptr));
    if (!el) return 0;
    var st = window.__popDom;
    if (!st) {
        st = window.__popDom = { nextId: 1, byId: new Map(), ids: new WeakMap() };
    }
    var id = st.ids.get(el);
    if (!id) {
        id = st.nextId++;
        st.ids.set(el, id);
        st.byId.set(id, el);
    }
    return id;
});

EM_JS(void, pop_js_set_display, (uint32_t handle, const char *val_ptr), {
    var st = typeof window !== 'undefined' ? window.__popDom : null;
    var el = st ? st.byId.get(handle) : null;
    if (el && el.style) el.style.display = UTF8ToString(val_ptr);
});

EM_JS(void, pop_js_set_text, (uint32_t handle, const char *text_ptr), {
    var st = typeof window !== 'undefined' ? window.__popDom : null;
    var el = st ? st.byId.get(handle) : null;
    if (!el) return;
    var s = UTF8ToString(text_ptr);
    var c = el.firstChild;
    if (c && c === el.lastChild && c.nodeType === 3 && c.data === s) return;
    el.textContent = s;
});

EM_JS(void, pop_js_set_class, (uint32_t handle, const char *cls_ptr, int on), {
    var st = typeof window !== 'undefined' ? window.__popDom : null;
    var el = st ? st.byId.get(handle) : null;
    if (el && el.classList) el.classList.toggle(UTF8ToString(cls_ptr), !!on);
});

EM_JS(void, pop_js_set_style, (uint32_t handle, const char *prop_ptr, const char *val_ptr), {
    var st = typeof window !== 'undefined' ? window.__popDom : null;
    var el = st ? st.byId.get(handle) : null;
    if (!el || !el.style) return;
    var p = UTF8ToString(prop_ptr);
    var v = UTF8ToString(val_ptr);
    if (v === "") el.style.removeProperty(p);
    else el.style.setProperty(p, v);
});

EM_JS(void, pop_js_set_cursor, (int mode), {
    if (typeof window !== 'undefined' && typeof window.popcSetCursor === 'function') {
        window.popcSetCursor(mode);
    }
});

EM_JS(char *, pop_js_get_value, (uint32_t handle), {
    var st = typeof window !== 'undefined' ? window.__popDom : null;
    var el = st ? st.byId.get(handle) : null;
    return stringToNewUTF8(el && el.value != null ? String(el.value) : "");
});

EM_JS(void, pop_js_set_value, (uint32_t handle, const char *val_ptr), {
    var st = typeof window !== 'undefined' ? window.__popDom : null;
    var el = st ? st.byId.get(handle) : null;
    if (el && 'value' in el) el.value = UTF8ToString(val_ptr);
});

EM_JS(void, pop_js_focus, (uint32_t handle), {
    var st = typeof window !== 'undefined' ? window.__popDom : null;
    var el = st ? st.byId.get(handle) : null;
    if (el && el.focus) el.focus();
});

PopElem pop_dom_by_id(const char *id) {
    return (id && id[0]) ? pop_js_by_id(id) : 0u;
}

void pop_dom_set_display(PopElem el, const char *display) {
    if (el && display) pop_js_set_display(el, display);
}

void pop_dom_set_text(PopElem el, const char *text) {
    if (el) pop_js_set_text(el, text ? text : "");
}

void pop_dom_set_class(PopElem el, const char *cls, int on) {
    if (el && cls && cls[0]) pop_js_set_class(el, cls, on ? 1 : 0);
}

void pop_dom_set_style(PopElem el, const char *prop, const char *value) {
    if (el && prop && prop[0]) pop_js_set_style(el, prop, value ? value : "");
}

void pop_dom_set_cursor(PopCursorMode mode) {
    pop_js_set_cursor((int)mode);
}

int pop_dom_get_value(PopElem el, char *buf, size_t cap) {
    if (!el) {
        if (buf && cap > 0) buf[0] = '\0';
        return -1;
    }
    char *js = pop_js_get_value(el);
    if (!js) {
        if (buf && cap > 0) buf[0] = '\0';
        return -1;
    }
    size_t len = strlen(js);
    if (buf && cap > 0) {
        size_t copy = len < (cap - 1) ? len : (cap - 1);
        memcpy(buf, js, copy);
        buf[copy] = '\0';
    }
    free(js);
    return (int)len;
}

void pop_dom_set_value(PopElem el, const char *value) {
    if (el) pop_js_set_value(el, value ? value : "");
}

void pop_dom_focus(PopElem el) {
    if (el) pop_js_focus(el);
}
