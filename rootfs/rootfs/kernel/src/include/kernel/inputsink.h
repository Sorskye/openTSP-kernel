#ifndef INPUT_H
#define INPUT_H

#include "types.h"

enum keycode {
    KEY_none = 0,
 
    /* Letters */
    KEY_a, KEY_b, KEY_c, KEY_d, KEY_e, KEY_f, KEY_g, KEY_h, KEY_i,
    KEY_j, KEY_k, KEY_l, KEY_m, KEY_n, KEY_o, KEY_p, KEY_q, KEY_r,
    KEY_s, KEY_t, KEY_u, KEY_v, KEY_w, KEY_x, KEY_y, KEY_z,
 
    /* Numbers (top row) */
    KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
 
    /* Function keys */
    KEY_f1, KEY_f2, KEY_f3, KEY_f4, KEY_f5, KEY_f6,
    KEY_f7, KEY_f8, KEY_f9, KEY_f10, KEY_f11, KEY_f12,
 
    /* Symbols (original) */
    KEY_dot,
    KEY_slash,
    KEY_backslash,
    KEY_dash,               /* '-' */
 
    /* Control keys */
    KEY_escape,
    KEY_tab,
    KEY_capslock,
    KEY_lshift,
    KEY_rshift,
    KEY_lctrl,
    KEY_rctrl,
    KEY_lalt,
    KEY_ralt,               /* AltGr on most international layouts */
    KEY_space,
    KEY_enter,
    KEY_backspace,
 
    /* Navigation */
    KEY_up,
    KEY_down,
    KEY_left,
    KEY_right,
 
    /* Misc */
    KEY_insert,
    KEY_delete,
    KEY_home,
    KEY_end,
    KEY_pageup,
    KEY_pagedown,
    KEY_cmd,                /* left Super / Windows / Command */
 
    /* ============================================================ */
    /* Added keys                                                   */
    /* ============================================================ */
 
    /* Remaining main-block symbols */
    KEY_comma,              /* ,  */
    KEY_semicolon,          /* ;  (ö on Swedish) */
    KEY_apostrophe,         /* '  (ä on Swedish) */
    KEY_equals,             /* =  */
    KEY_lbracket,           /* [  (å on Swedish) */
    KEY_rbracket,           /* ]  */
    KEY_grave,              /* `  / ~ (§ on Nordic) */
    KEY_intl_backslash,     /* extra key left of Z on ISO boards (< > |) */
 
    /* Modifiers / system */
    KEY_rcmd,               /* right Super / Windows / Command */
    KEY_menu,               /* context-menu / application key */
    KEY_numlock,
    KEY_scrolllock,
    KEY_printscreen,        /* PrtSc / SysRq */
    KEY_pause,              /* Pause / Break */
 
    /* Extended function keys */
    KEY_f13, KEY_f14, KEY_f15, KEY_f16, KEY_f17, KEY_f18,
    KEY_f19, KEY_f20, KEY_f21, KEY_f22, KEY_f23, KEY_f24,
 
    /* Keypad */
    KEY_kp_0, KEY_kp_1, KEY_kp_2, KEY_kp_3, KEY_kp_4,
    KEY_kp_5, KEY_kp_6, KEY_kp_7, KEY_kp_8, KEY_kp_9,
    KEY_kp_dot,             /* '.' or ',' depending on layout */
    KEY_kp_slash,
    KEY_kp_asterisk,
    KEY_kp_minus,
    KEY_kp_plus,
    KEY_kp_enter,
    KEY_kp_equals,
    KEY_kp_comma,
 
    /* Media */
    KEY_mute,
    KEY_volume_down,
    KEY_volume_up,
    KEY_media_play_pause,
    KEY_media_stop,
    KEY_media_next,
    KEY_media_prev,
    KEY_eject,
 
    /* Power */
    KEY_power,
    KEY_sleep,
    KEY_wake,
 
    /* Brightness */
    KEY_brightness_down,
    KEY_brightness_up,
 
    /* Application / browser launch keys */
    KEY_calculator,
    KEY_mail,
    KEY_my_computer,
    KEY_browser_home,
    KEY_browser_back,
    KEY_browser_forward,
    KEY_browser_refresh,
    KEY_browser_stop,
    KEY_browser_search,
    KEY_browser_favorites,
 
    /* International (JIS / Korean) */
    KEY_intl_ro,            /* Japanese Ro / Brazilian '/' */
    KEY_yen,
    KEY_henkan,
    KEY_muhenkan,
    KEY_kana,
    KEY_hangul,
    KEY_hanja,
 
    KEY_COUNT               /* number of keycodes; use for table sizes */
};


struct key_event{
    enum keycode code;
    uint32_t text;
    bool pressed; 
};

struct mouse_event {
    int     dx;
    int     dy;
    int     scroll_delta;
    uint8_t buttons;           // full held state — check this for drag
    uint8_t pressed_buttons;   // edges: newly pressed this packet
    uint8_t released_buttons;  // edges: newly released this packet
    bool    pressed;           // true if any button newly pressed
};


struct kbd_state {


    // Left/right variants (important at OS level)
    bool shift;
    bool lshift;
    bool rshift;

    bool ctrl;
    bool lctrl;
    bool rctrl;

    bool alt;
    bool lalt;
    bool ralt;

    bool meta;
    bool lmeta;
    bool rmeta;

    // Toggle keys
    bool capslock;
    bool numlock;
    bool scrolllock;
};


struct input_sink {
    void (*handle_key_event)(struct input_sink *self, struct key_event *ev);
    void (*handle_mouse_event)(struct input_sink *self, struct mouse_event *ev);
};

//api for input sinks
void get_kbd_state(struct kbd_state *state);
void update_kbd_state(struct key_event *ev);

void get_active_sink(struct input_sink **out);
void set_active_sink(struct input_sink *sink);
void create_input_sink(struct input_sink *sink, void (*handle_key_event)(struct input_sink *, struct key_event *), void (*handle_mouse_event)(struct input_sink *, struct mouse_event *));

char keycode_to_char(enum keycode key, struct kbd_state state);
bool is_keycode_char(enum keycode code);

void handle_key_event(struct key_event *ev);
void handle_mouse_event(struct mouse_event *ev);

#endif