#ifndef POP_DOM_H
#define POP_DOM_H

#include <stddef.h>
#include <stdint.h>

typedef uint32_t PopElem;

typedef enum PopCursorMode {
    POP_CURSOR_DEFAULT = 0,
    POP_CURSOR_HAND    = 1,
    POP_CURSOR_LOADING = 2,
    POP_CURSOR_TARGET  = 3
} PopCursorMode;

typedef enum PopScreenState {
    POP_SCREEN_TITLE   = 0,
    POP_SCREEN_LOGIN   = 1,
    POP_SCREEN_LOADING = 2,
    POP_SCREEN_WORLD   = 3
} PopScreenState;

typedef enum PopUiEvent {
    POP_UI_PLAY_NOW      = 1,
    POP_UI_OPEN_LOGIN    = 2,
    POP_UI_CLOSE_LOGIN   = 3,
    POP_UI_SUBMIT_LOGIN  = 4,
    POP_UI_CHAR_PREV     = 5,
    POP_UI_CHAR_NEXT     = 6,
    POP_UI_CHAR_PICK_0   = 7,
    POP_UI_CHAR_PICK_1   = 8,
    POP_UI_CHAR_PICK_2   = 9,
    POP_UI_HUD_MAP       = 10,
    POP_UI_HUD_BACKPACK  = 11,
    POP_UI_HUD_MENU      = 12,
    POP_UI_CLOSE_MODAL   = 13,
    POP_UI_TRAVEL_HUB    = 20,
    POP_UI_TRAVEL_CARROT = 21,
    POP_UI_TRAVEL_MYTH   = 22,
    POP_UI_TRAVEL_TIME   = 23,
    POP_UI_TRAVEL_FAIRYTALE = 24,
    POP_UI_TRAVEL_GOOFBALL  = 25,
    POP_UI_TRAVEL_PRISON    = 26,
    POP_UI_TRAVEL_JADE      = 27,
    POP_UI_BACK_TO_TITLE    = 30
} PopUiEvent;

PopElem pop_dom_by_id(const char *id);
void pop_dom_set_display(PopElem el, const char *display);
void pop_dom_set_text(PopElem el, const char *text);
void pop_dom_set_class(PopElem el, const char *cls, int on);
void pop_dom_set_style(PopElem el, const char *prop, const char *value);
void pop_dom_set_cursor(PopCursorMode mode);
int pop_dom_get_value(PopElem el, char *buf, size_t cap);
void pop_dom_set_value(PopElem el, const char *value);
void pop_dom_focus(PopElem el);

#endif
