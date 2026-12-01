#include "inputsink.h"
#include "types.h"
#include "spinlock.h"
#include "vmm.h"
#include "string.h"
#include "serial.h"
#include "io.h"
#include "pit.h"
#include "debug.h"
 
#include "stdio.h"
 
static struct input_sink *active_sink = NULL;
 
/* num lock starts on so the keypad types digits by default */
static struct kbd_state kbd_state = { .numlock = true };
 
/* tracks which keys are physically down, so typematic repeats of toggle
 * keys (caps/num/scroll lock) don't flip the state over and over */
static bool key_down[KEY_COUNT];
 
 
static spinlock_t input_focus_lock = {0};
void get_active_sink(struct input_sink **out) {
    spinlock_acquire(&input_focus_lock);
    memcpy(out, &active_sink, sizeof(struct input_sink*));
    spinlock_release(&input_focus_lock);
}
 
void create_input_sink(struct input_sink *sink, void (*handle_key_event)(struct input_sink *, struct key_event *), void (*handle_mouse_event)(struct input_sink *, struct mouse_event *)) {
    sink->handle_key_event = handle_key_event;
    sink->handle_mouse_event = handle_mouse_event;
}


 
void set_active_sink(struct input_sink *sink) {
    spinlock_acquire(&input_focus_lock);
    active_sink = sink;
    spinlock_release(&input_focus_lock);
}
 
spinlock_t kbd_state_lock = {0};
void get_kbd_state(struct kbd_state *state) {
    spinlock_acquire(&kbd_state_lock);
    memcpy(state, &kbd_state, sizeof(struct kbd_state));
    spinlock_release(&kbd_state_lock);
}
void set_kbd_state(struct kbd_state *state) {
    spinlock_acquire(&kbd_state_lock);
    memcpy(&kbd_state, state, sizeof(struct kbd_state));
    spinlock_release(&kbd_state_lock);
}
void update_kbd_state(struct key_event *ev) {
    struct kbd_state new_state;
    get_kbd_state(&new_state);
 
    bool pressed = ev->pressed;
 
    /* true only for the first press, not for typematic repeats */
    bool fresh = pressed;
    if (ev->code > KEY_none && ev->code < KEY_COUNT) {
        fresh = pressed && !key_down[ev->code];
        key_down[ev->code] = pressed;
    }
 
    switch (ev->code) {
        case KEY_lshift:
            new_state.lshift = pressed;
            break;
        case KEY_rshift:
            new_state.rshift = pressed;
            break;
        case KEY_lctrl:
            new_state.lctrl = pressed;
            break;
        case KEY_rctrl:
            new_state.rctrl = pressed;
            break;
        case KEY_lalt:
            new_state.lalt = pressed;
            break;
        case KEY_ralt:                  // AltGr
            new_state.ralt = pressed;
            break;
        case KEY_cmd:
            new_state.lmeta = pressed;
            break;
        case KEY_rcmd:
            new_state.rmeta = pressed;
            break;
 
        /* toggle keys: flip once per physical press */
        case KEY_capslock:
            if (fresh) new_state.capslock = !new_state.capslock;
            break;
        case KEY_numlock:
            if (fresh) new_state.numlock = !new_state.numlock;
            break;
        case KEY_scrolllock:
            if (fresh) new_state.scrolllock = !new_state.scrolllock;
            break;
        default:
            break; // Other keys don't affect state
    }
 
    // Update combined states
    new_state.shift = new_state.lshift || new_state.rshift;
    new_state.ctrl  = new_state.lctrl  || new_state.rctrl;
    new_state.alt   = new_state.lalt   || new_state.ralt;
    new_state.meta  = new_state.lmeta  || new_state.rmeta;
 
    set_kbd_state(&new_state);
}
 
 
 
void dispatch_key_event(struct key_event *ev) {
    struct input_sink *active_sink;
    get_active_sink(&active_sink);
    if (active_sink && active_sink->handle_key_event) {
        active_sink->handle_key_event(active_sink, ev);
    }
}
 
void dispatch_mouse_event(struct mouse_event *ev) {
    struct input_sink *active_sink;
    get_active_sink(&active_sink);
    if (active_sink && active_sink->handle_mouse_event) {
        active_sink->handle_mouse_event(active_sink, ev);
    }
}
 
/* true for every key that can produce a character */
bool is_keycode_char(enum keycode code) {
    return (code >= KEY_a && code <= KEY_z) ||
           (code >= KEY_0 && code <= KEY_9) ||
           (code >= KEY_kp_0 && code <= KEY_kp_9) ||
           code == KEY_space || code == KEY_enter || code == KEY_tab ||
           code == KEY_backspace ||
           code == KEY_dot || code == KEY_slash || code == KEY_backslash ||
           code == KEY_dash || code == KEY_comma || code == KEY_equals ||
           code == KEY_semicolon || code == KEY_apostrophe ||
           code == KEY_lbracket || code == KEY_rbracket ||
           code == KEY_grave || code == KEY_intl_backslash ||
           code == KEY_kp_dot || code == KEY_kp_slash ||
           code == KEY_kp_asterisk || code == KEY_kp_minus ||
           code == KEY_kp_plus || code == KEY_kp_enter ||
           code == KEY_kp_equals || code == KEY_kp_comma;
}
 
/* returns the shifted or unshifted variant */
#define PICK(normal, shifted) (state.shift ? (shifted) : (normal))
 
/* Base translation, US layout. Returns 0 for keys that produce no character. */
static char keycode_to_base_char(enum keycode key, struct kbd_state state)
{
    /* Letters: shift XOR caps lock */
    if (key >= KEY_a && key <= KEY_z) {
        bool upper = state.shift != state.capslock;
        return (upper ? 'A' : 'a') + (key - KEY_a);
    }
 
    /* Top-row numbers */
    if (key >= KEY_0 && key <= KEY_9) {
        static const char normal[]  = {'0','1','2','3','4','5','6','7','8','9'};
        static const char shifted[] = {')','!','@','#','$','%','^','&','*','('};
        return state.shift ? shifted[key - KEY_0] : normal[key - KEY_0];
    }
 
    /* Keypad digits: only with num lock on, otherwise navigation (returns 0) */
    if (key >= KEY_kp_0 && key <= KEY_kp_9) {
        return state.numlock ? (char)('0' + (key - KEY_kp_0)) : 0;
    }
 
    switch (key) {
    /* Whitespace / editing */
    case KEY_space:         return ' ';
    case KEY_enter:         return '\n';
    case KEY_kp_enter:      return '\n';
    case KEY_backspace:     return '\b';
    case KEY_tab:           return '\t';
    case KEY_escape:        return 0x1B;
 
    /* Main-block symbols */
    case KEY_dash:          return PICK('-',  '_');
    case KEY_equals:        return PICK('=',  '+');
    case KEY_lbracket:      return PICK('[',  '{');
    case KEY_rbracket:      return PICK(']',  '}');
    case KEY_backslash:     return PICK('\\', '|');
    case KEY_semicolon:     return PICK(';',  ':');
    case KEY_apostrophe:    return PICK('\'', '"');
    case KEY_grave:         return PICK('`',  '~');
    case KEY_comma:         return PICK(',',  '<');
    case KEY_dot:           return PICK('.',  '>');
    case KEY_slash:         return PICK('/',  '?');
    case KEY_intl_backslash:return PICK('<',  '>');     /* ISO extra key */
 
    /* Keypad operators work regardless of num lock */
    case KEY_kp_slash:      return '/';
    case KEY_kp_asterisk:   return '*';
    case KEY_kp_minus:      return '-';
    case KEY_kp_plus:       return '+';
    case KEY_kp_equals:     return '=';
    case KEY_kp_comma:      return ',';
    case KEY_kp_dot:        return state.numlock ? '.' : 0;
 
    default:
        /* modifiers, function keys, navigation, media, ... */
        return 0;
    }
}
 
char keycode_to_char(enum keycode key, struct kbd_state state)
{
    char c = keycode_to_base_char(key, state);
 
    /* Ctrl+letter and Ctrl+@ [ \ ] ^ _  ->  control codes 0x00..0x1F
     * (Ctrl+C = 0x03, Ctrl+D = 0x04, Ctrl+[ = ESC, ...) */
    if (state.ctrl && c) {
        if (c >= 'a' && c <= 'z') return c & 0x1F;
        if (c >= '@' && c <= '_') return c & 0x1F;
    }
 
    return c;
}
 
void handle_key_event(struct key_event *ev) {
    // ctrl+alt+del to reboot
    struct kbd_state state;
    get_kbd_state(&state);
 
    if (ev->code == KEY_r && ev->pressed) {
        if (state.ctrl && state.alt) {
            serial_print("REBOOT!");
            outb(0x64, 0xFE);
            return;
        }
    }else if(ev->code == KEY_f1 && ev->pressed){
        KeBugCheck(0,"user initiated",0);
    }else if(ev->code == KEY_1 && ev->pressed){
        if(state.ralt){
            uint32_t freq = get_pit_frequency();
            pit_init(freq+=5);
            serial_print("pit frequency: %d hz\n",get_pit_frequency());
            return;
        }
    }else if(ev->code == KEY_2 && ev->pressed){
        if(state.ralt){
            uint32_t freq = get_pit_frequency();
            if(freq <= 16){return;}
            pit_init(freq-=5);
            serial_print("pit frequency: %d hz\n",get_pit_frequency());
            return;
        }
    }else if(ev->code == KEY_0 && ev->pressed){
        if(state.ralt){
            pit_init(16);
            serial_print("pit frequency: %d hz\n",get_pit_frequency());
        }
    }else if(ev->code == KEY_r && ev->pressed){
        if(state.ralt){
            pit_init(105);
            serial_print("pit frequency: %d hz\n",get_pit_frequency());
        }
    }
 
    if(is_keycode_char(ev->code) && ev->pressed){
        char c = keycode_to_char(ev->code, state);
        if (c){
            ev->text = (uint32_t)c;
        }
    }

 
    update_kbd_state(ev);
    dispatch_key_event(ev);
}
 
 
 
void handle_mouse_event(struct mouse_event *ev) {
    dispatch_mouse_event(ev);
}
 