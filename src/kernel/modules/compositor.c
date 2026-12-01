/*
 * compositor.c - full-screen terminal renderer
 *
 * Layers (kept separate so the terminal can become a window later):
 *
 *   MODEL     cell ring buffer (scrollback + live screen), cursor, attributes
 *   PARSER    byte stream -> control chars / ESC / CSI / OSC state machine
 *   RENDERER  per-terminal surface image, row-range damage, pixel scrolling
 *   PRESENT   copies the damaged rows of the surface to the framebuffer
 *   DRIVER    compositor_main(): drains the tty, applies scroll requests
 *
 * Performance notes
 *   - Scrolling a line is O(cols): the ring head moves, nothing is copied.
 *   - On screen, a batch of N scrolled lines is ONE pixel copy (ping-pong
 *     between two surfaces) plus repainting only the N new rows.
 *   - Same-format pixel copies use raw row transfers; glyph color is packed
 *     once per character rather than once per foreground pixel.
 *   - Output is batched: everything pending on the tty is parsed first, then
 *     rendered and presented once.
 *   - Drawing a cell = one solid-colour copy_rect + one glyph.
 *   - Present copies only the dirty row span, full width (contiguous rows).
 *
 * Supported: printable bytes (raw 8-bit glyphs), case-insensitive named
 * foreground tags ($RED$, $BRIGHT_GREEN$, $RESET$/$DEFAULT$), \n \r \b \t \v \f,
 * BEL/NUL
 * ignored, deferred autowrap, ESC [ A B C D E F G H f J K L M P @ X d m s u,
 * ESC [ ? 25 h/l, ESC 7/8/c/D/E/M, OSC strings skipped, 16-colour SGR
 * (incl. bold-bright, reverse, 38/48;5;n for n<16).
 */

#include "types.h"

#include "serial.h"
#include "sleep.h"
#include "task.h"
#include "tty.h"
#include "vmm.h"
#include "spinlock.h"
#include "string.h"
#include "ps2_mouse.h"
#include "pit.h"

#include "video.h"
#include "psf.h"
#include "compositor.h"
#include "bitmap.h"
#include "inputsink.h"


/* ------------------------------------------------------------------ */
/* Configuration                                                       */
/* ------------------------------------------------------------------ */

#ifndef SCROLLBACK_LINES
#define SCROLLBACK_LINES   1000     /* lines kept above the live screen   */
#endif
#define TAB_WIDTH          8
#define LF_IMPLIES_CR      1        /* your tty sends bare '\n'           */
#define BS_REVERSE_WRAP    1        /* \b at column 0 goes to prev line   */
#define MAX_DRAIN          8192     /* bytes parsed per render batch      */
#define MAX_PARAMS         8
#define COLOR_TAG_MAX      16

/* what to do when idle (yield to the scheduler) */
#ifndef COMPOSITOR_IDLE
#define COMPOSITOR_IDLE() __asm__ __volatile__("int $32")
#endif

/* ------------------------------------------------------------------ */
/* Palette (ANSI order, 8 normal + 8 bright)                           */
/* ------------------------------------------------------------------ */

#define DEFAULT_FG 0
#define DEFAULT_BG 255

static const struct color_rgba g_palette[16] = {
    {  0,   0,   0, 255}, {170,   0,   0, 255}, {  0, 170,   0, 255}, {170,  85,   0, 255},
    {  0,   0, 170, 255}, {170,   0, 170, 255}, {  0, 170, 170, 255}, {170, 170, 170, 255},
    { 85,  85,  85, 255}, {255,  85,  85, 255}, { 85, 255,  85, 255}, {255, 255,  85, 255},
    { 85,  85, 255, 255}, {255,  85, 255, 255}, { 85, 255, 255, 255}, {255, 255, 255, 255},
};

/* ------------------------------------------------------------------ */
/* Types                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t ch;
    uint8_t fg;         /* resolved palette index 0..15 */
    uint8_t bg;
    uint8_t attr;       /* reserved (underline, blink...) */
} cell_t;

typedef struct { int a, b; } range_t;       /* half-open row range [a,b) */

enum { ST_NORMAL, ST_ESC, ST_ESC_SKIP, ST_CSI, ST_OSC, ST_COLOR_TAG, ST_COLOR_TAG_LITERAL };

typedef struct {
    /* geometry; px/py is where the surface lands on screen (window later) */
    int cols, rows;
    int px, py;

    /* model: ring of `total` lines; live screen = lines head .. head+rows-1 */
    cell_t *cells;
    int total, head;
    int sb_count, sb_max;       /* valid scrollback lines / capacity */
    int view_off;               /* 0 = live, >0 = lines scrolled back */

    /* renderer */
    struct image *surface;
    struct image *scratch;
    int     pending_scroll;     /* lines scrolled but not yet pixel-moved */
    range_t dirty;              /* rows needing present                   */
    range_t stale;              /* rows needing repaint (while scrolling) */
    bool    cursor_shown;
    int     cur_r, cur_c;       /* where the cursor is currently painted  */

    /* cursor + attributes */
    int  row, col;              /* col == cols means "wrap pending"       */
    uint8_t fg, bg;
    bool bold, reverse, cursor_visible;
    int  s_row, s_col;
    uint8_t s_fg, s_bg;
    bool s_bold, s_reverse;

    /* parser */
    int  state;
    int  params[MAX_PARAMS];
    int  np;
    bool priv, inter;
    char color_tag[COLOR_TAG_MAX];
    uint8_t color_tag_len;
} term_t;

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

#define COMPOSITOR_FONT_SCALE 1u

static struct image        hardware_buffer = {0};
static struct pixel_format g_pixfmt = {0};
static psf_font_t          g_font = {0};
static int                 g_fw = 0, g_fh = 0;
static struct image       *g_swatch[16];        /* solid glyph-cell colours */
static term_t              g_term;

/* requests from other tasks (keyboard handler etc.) */
static spinlock_t g_req_lock = {0};
static int        g_req_lines = 0;
static bool       g_req_bottom = false;
static bool       g_req_clear = false;
static volatile bool g_req_any = false;
static int        g_page_lines = 1;


/* mouse state kept for the PS/2 driver and other modules */
int16_t mouse_pos_x = 10;
int16_t mouse_pos_y = 10;
int16_t mouse_min_x = 0;
int16_t mouse_min_y = 0;
int16_t mouse_max_x = 100;
int16_t mouse_max_y = 100;

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }
static inline int iclamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static inline bool range_empty(const range_t *r) { return r->b <= r->a; }
static inline void range_clear(range_t *r) { r->a = r->b = 0; }

static void range_add(range_t *r, int a, int b)
{
    if (b <= a) return;
    if (range_empty(r)) { r->a = a; r->b = b; return; }
    if (a < r->a) r->a = a;
    if (b > r->b) r->b = b;
}

/* content moved up one row */
static void range_shift_up(range_t *r)
{
    if (range_empty(r)) return;
    r->a--; r->b--;
    if (r->a < 0) r->a = 0;
    if (r->b <= r->a) range_clear(r);
}

/* ------------------------------------------------------------------ */
/* MODEL: ring buffer access                                           */
/* ------------------------------------------------------------------ */

/* logical line l: 0..rows-1 = live screen, negative = scrollback */
static inline cell_t *ring_line(term_t *t, int l)
{
    int idx = (t->head + t->total + l) % t->total;
    return &t->cells[(size_t)idx * (size_t)t->cols];
}

static inline cell_t *row_ptr(term_t *t, int r) { return ring_line(t, r); }

static inline cell_t make_cell(const term_t *t, uint8_t ch)
{
    uint8_t f = t->fg, b = t->bg;
    if (t->bold && f < 8) f += 8;
    if (t->reverse) { uint8_t x = f; f = b; b = x; }
    cell_t c = { ch, f, b, 0 };
    return c;
}

static inline cell_t blank_cell(const term_t *t)
{
    cell_t c = { ' ', DEFAULT_FG, t->bg, 0 };
    return c;
}

/* ------------------------------------------------------------------ */
/* RENDERER                                                            */
/* ------------------------------------------------------------------ */

static void paint_cell(term_t *t, int r, int c, const cell_t *cl, bool invert)
{
    uint8_t fg = cl->fg, bg = cl->bg;
    if (invert) { uint8_t x = fg; fg = bg; bg = x; }

    int x = c * g_fw, y = r * g_fh;
    copy_rect(g_swatch[bg & 15], t->surface, 0, 0, x, y, g_fw, g_fh);
    if (cl->ch != ' ' && cl->ch != 0 && fg != bg)
        draw_psf1_char_scaled(*t->surface, &g_font, x, y, cl->ch,
                              COMPOSITOR_FONT_SCALE, COMPOSITOR_FONT_SCALE,
                              g_palette[fg & 15]);
}

static void paint_line(term_t *t, int r, const cell_t *line)
{
    for (int c = 0; c < t->cols; c++)
        paint_cell(t, r, c, &line[c], false);
}

/* a span of live rows changed in the model */
static void rows_changed(term_t *t, int r0, int r1)
{
    if (t->pending_scroll) {
        range_add(&t->stale, r0, r1);
        return;
    }
    for (int r = r0; r < r1; r++)
        paint_line(t, r, row_ptr(t, r));
    range_add(&t->dirty, r0, r1);
}

static void put_cell(term_t *t, int r, int c, cell_t cl)
{
    row_ptr(t, r)[c] = cl;
    if (t->pending_scroll) {
        range_add(&t->stale, r, r + 1);
    } else {
        paint_cell(t, r, c, &cl, false);
        range_add(&t->dirty, r, r + 1);
    }
}

static void cursor_erase(term_t *t)
{
    if (!t->cursor_shown) return;
    paint_cell(t, t->cur_r, t->cur_c, &row_ptr(t, t->cur_r)[t->cur_c], false);
    range_add(&t->dirty, t->cur_r, t->cur_r + 1);
    t->cursor_shown = false;
}

static void cursor_draw(term_t *t)
{
    if (!t->cursor_visible || t->view_off) return;
    int c = imin(t->col, t->cols - 1);
    paint_cell(t, t->row, c, &row_ptr(t, t->row)[c], true);
    range_add(&t->dirty, t->row, t->row + 1);
    t->cursor_shown = true;
    t->cur_r = t->row;
    t->cur_c = c;
}

/* perform deferred scrolling: one pixel move + repaint of stale rows */
static void term_flush(term_t *t)
{
    if (!t->pending_scroll) return;

    int n = t->pending_scroll;
    t->pending_scroll = 0;

    if (n >= t->rows) {
        range_clear(&t->stale);
        range_add(&t->stale, 0, t->rows);
    } else {
        copy_rect(t->surface, t->scratch,
                  0, n * g_fh, 0, 0,
                  t->cols * g_fw, (t->rows - n) * g_fh);
        struct image *tmp = t->surface;
        t->surface = t->scratch;
        t->scratch = tmp;
    }

    for (int r = t->stale.a; r < t->stale.b; r++)
        paint_line(t, r, row_ptr(t, r));

    range_clear(&t->stale);
    range_clear(&t->dirty);
    range_add(&t->dirty, 0, t->rows);
}

static void term_present(term_t *t)
{
    if (range_empty(&t->dirty)) return;
    int y0 = imax(t->dirty.a, 0);
    int y1 = imin(t->dirty.b, t->rows);
    range_clear(&t->dirty);
    if (y1 <= y0) return;

    copy_rect(t->surface, &hardware_buffer,
              0, y0 * g_fh,
              t->px, t->py + y0 * g_fh,
              t->cols * g_fw, (y1 - y0) * g_fh);
}

/* repaint everything from the ring at the given scrollback offset */
static void term_set_view(term_t *t, int off)
{
    off = iclamp(off, 0, t->sb_count);
    if (off == t->view_off) return;

    t->view_off = off;
    for (int r = 0; r < t->rows; r++)
        paint_line(t, r, ring_line(t, r - off));

    range_clear(&t->stale);
    range_clear(&t->dirty);
    range_add(&t->dirty, 0, t->rows);
    t->cursor_shown = false;
}

/* ------------------------------------------------------------------ */
/* MODEL operations                                                    */
/* ------------------------------------------------------------------ */

static void scroll_up(term_t *t)
{
    t->head = (t->head + 1) % t->total;
    if (t->sb_count < t->sb_max) t->sb_count++;

    cell_t b = blank_cell(t);
    cell_t *line = row_ptr(t, t->rows - 1);
    for (int c = 0; c < t->cols; c++) line[c] = b;

    if (t->pending_scroll < t->rows) t->pending_scroll++;
    range_shift_up(&t->stale);
    range_add(&t->stale, t->rows - 1, t->rows);
}

static void linefeed(term_t *t)
{
    if (t->row + 1 < t->rows) t->row++;
    else scroll_up(t);
}

static void set_pos(term_t *t, int r, int c)
{
    t->row = iclamp(r, 0, t->rows - 1);
    t->col = iclamp(c, 0, t->cols - 1);
}

static void fill_cells(term_t *t, int r, int c0, int c1)
{
    cell_t b = blank_cell(t);
    for (int c = c0; c < c1; c++)
        put_cell(t, r, c, b);
}

static void put_printable(term_t *t, uint8_t ch)
{
    if (t->col >= t->cols) {            /* deferred autowrap */
        t->col = 0;
        linefeed(t);
    }
    put_cell(t, t->row, t->col, make_cell(t, ch));
    t->col++;
}

static void term_reset(term_t *t)
{
    t->fg = DEFAULT_FG;  t->bg = DEFAULT_BG;
    t->bold = t->reverse = false;
    t->cursor_visible = true;
    for (int r = 0; r < t->rows; r++)
        fill_cells(t, r, 0, t->cols);
    set_pos(t, 0, 0);
}

/* ------------------------------------------------------------------ */
/* PARSER                                                              */
/* ------------------------------------------------------------------ */

static void control(term_t *t, uint8_t c)
{
    switch (c) {
    case '\n': case 0x0B: case 0x0C:
#if LF_IMPLIES_CR
        t->col = 0;
#endif
        linefeed(t);
        break;
    case '\r':
        t->col = 0;
        break;
    case '\b':
        if (t->col >= t->cols)      t->col = t->cols - 1;
        else if (t->col > 0)        t->col--;
#if BS_REVERSE_WRAP
        else if (t->row > 0)      { t->row--; t->col = t->cols - 1; }
#endif
        break;
    case '\t': {
        int next = (imin(t->col, t->cols - 1) / TAB_WIDTH + 1) * TAB_WIDTH;
        t->col = imin(next, t->cols - 1);
        break;
    }
    default:                            /* BEL, NUL, SO/SI, DEL ... ignored */
        break;
    }
}

static inline int getp(const term_t *t, int i, int def)
{
    return (i < t->np && t->params[i] >= 0) ? t->params[i] : def;
}

static inline int getn(const term_t *t, int i)      /* count: 0 means 1 */
{
    int v = getp(t, i, 1);
    return v < 1 ? 1 : v;
}

static void sgr(term_t *t)
{
    for (int i = 0; i < t->np; i++) {
        int p = t->params[i] < 0 ? 0 : t->params[i];
        if (p == 0)                { t->fg = DEFAULT_FG; t->bg = DEFAULT_BG;
                                     t->bold = t->reverse = false; }
        else if (p == 1)             t->bold = true;
        else if (p == 22)            t->bold = false;
        else if (p == 7)             t->reverse = true;
        else if (p == 27)            t->reverse = false;
        else if (p >= 30 && p <= 37) t->fg = (uint8_t)(p - 30);
        else if (p == 39)            t->fg = DEFAULT_FG;
        else if (p >= 40 && p <= 47) t->bg = (uint8_t)(p - 40);
        else if (p == 49)            t->bg = DEFAULT_BG;
        else if (p >= 90 && p <= 97)   t->fg = (uint8_t)(p - 90 + 8);
        else if (p >= 100 && p <= 107) t->bg = (uint8_t)(p - 100 + 8);
        else if (p == 38 || p == 48) {
            int mode = (i + 1 < t->np) ? t->params[i + 1] : -1;
            if (mode == 5) {
                int n = (i + 2 < t->np) ? t->params[i + 2] : -1;
                if (n >= 0 && n < 16) { if (p == 38) t->fg = (uint8_t)n; else t->bg = (uint8_t)n; }
                i += 2;
            } else if (mode == 2) {
                i += 4;
            } else {
                i = t->np;
            }
        }
    }
}

static void csi_dispatch(term_t *t, uint8_t f)
{
    if (t->inter) return;

    if (t->priv) {                              /* DEC private modes */
        if ((f == 'h' || f == 'l') && getp(t, 0, 0) == 25)
            t->cursor_visible = (f == 'h');
        return;
    }

    int cc = imin(t->col, t->cols - 1);
    int n  = getn(t, 0);

    switch (f) {
    case 'A': set_pos(t, t->row - n, cc); break;
    case 'B': set_pos(t, t->row + n, cc); break;
    case 'C': set_pos(t, t->row, cc + n); break;
    case 'D': set_pos(t, t->row, cc - n); break;
    case 'E': set_pos(t, t->row + n, 0);  break;
    case 'F': set_pos(t, t->row - n, 0);  break;
    case 'G': set_pos(t, t->row, n - 1);  break;
    case 'd': set_pos(t, n - 1, cc);      break;
    case 'H': case 'f':
        set_pos(t, getn(t, 0) - 1, getn(t, 1) - 1);
        break;

    case 'J': {                                 /* erase in display */
        int m = getp(t, 0, 0);
        if (m == 0) {
            fill_cells(t, t->row, cc, t->cols);
            for (int r = t->row + 1; r < t->rows; r++) fill_cells(t, r, 0, t->cols);
        } else if (m == 1) {
            for (int r = 0; r < t->row; r++) fill_cells(t, r, 0, t->cols);
            fill_cells(t, t->row, 0, cc + 1);
        } else if (m == 2 || m == 3) {
            for (int r = 0; r < t->rows; r++) fill_cells(t, r, 0, t->cols);
            if (m == 3) t->sb_count = 0;
        }
        break;
    }
    case 'K': {                                 /* erase in line */
        int m = getp(t, 0, 0);
        if (m == 0)      fill_cells(t, t->row, cc, t->cols);
        else if (m == 1) fill_cells(t, t->row, 0, cc + 1);
        else if (m == 2) fill_cells(t, t->row, 0, t->cols);
        break;
    }
    case 'X':                                   /* erase characters */
        fill_cells(t, t->row, cc, imin(cc + n, t->cols));
        break;
    case 'P': {                                 /* delete characters */
        cell_t *l = row_ptr(t, t->row);
        n = imin(n, t->cols - cc);
        memmove(&l[cc], &l[cc + n], (size_t)(t->cols - cc - n) * sizeof(cell_t));
        cell_t b = blank_cell(t);
        for (int c = t->cols - n; c < t->cols; c++) l[c] = b;
        rows_changed(t, t->row, t->row + 1);
        break;
    }
    case '@': {                                 /* insert characters */
        cell_t *l = row_ptr(t, t->row);
        n = imin(n, t->cols - cc);
        memmove(&l[cc + n], &l[cc], (size_t)(t->cols - cc - n) * sizeof(cell_t));
        cell_t b = blank_cell(t);
        for (int c = cc; c < cc + n; c++) l[c] = b;
        rows_changed(t, t->row, t->row + 1);
        break;
    }
    case 'L': {                                 /* insert lines */
        n = imin(n, t->rows - t->row);
        for (int r = t->rows - 1; r >= t->row + n; r--)
            memmove(row_ptr(t, r), row_ptr(t, r - n), (size_t)t->cols * sizeof(cell_t));
        cell_t b = blank_cell(t);
        for (int r = t->row; r < t->row + n; r++)
            for (int c = 0; c < t->cols; c++) row_ptr(t, r)[c] = b;
        t->col = 0;
        rows_changed(t, t->row, t->rows);
        break;
    }
    case 'M': {                                 /* delete lines */
        n = imin(n, t->rows - t->row);
        for (int r = t->row; r < t->rows - n; r++)
            memmove(row_ptr(t, r), row_ptr(t, r + n), (size_t)t->cols * sizeof(cell_t));
        cell_t b = blank_cell(t);
        for (int r = t->rows - n; r < t->rows; r++)
            for (int c = 0; c < t->cols; c++) row_ptr(t, r)[c] = b;
        t->col = 0;
        rows_changed(t, t->row, t->rows);
        break;
    }
    case 'm': sgr(t); break;
    case 's':
        t->s_row = t->row; t->s_col = cc;
        t->s_fg = t->fg;   t->s_bg = t->bg;
        t->s_bold = t->bold; t->s_reverse = t->reverse;
        break;
    case 'u':
        set_pos(t, t->s_row, t->s_col);
        t->fg = t->s_fg;   t->bg = t->s_bg;
        t->bold = t->s_bold; t->reverse = t->s_reverse;
        break;
    default:
        break;                                  /* unknown: ignored cleanly */
    }
}

static bool color_tag_equal(const char *tag, uint8_t tag_len, const char *name)
{
    uint8_t i = 0;
    while (i < tag_len && name[i]) {
        char ch = tag[i];
        if (ch >= 'a' && ch <= 'z')
            ch = (char)(ch - 'a' + 'A');
        if (ch != name[i])
            return false;
        i++;
    }
    return i == tag_len && name[i] == '\0';
}

static bool color_tag_lookup(const char *tag, uint8_t tag_len, uint8_t *color)
{
    static const struct {
        const char *name;
        uint8_t color;
    } colors[] = {
        { "BLACK", 0 }, { "RED", 1 }, { "GREEN", 2 }, { "YELLOW", 3 },
        { "BLUE", 4 }, { "MAGENTA", 5 }, { "CYAN", 6 }, { "WHITE", 7 },
        { "BRIGHT_BLACK", 8 }, { "BRIGHT_RED", 9 }, { "BRIGHT_GREEN", 10 },
        { "BRIGHT_YELLOW", 11 }, { "BRIGHT_BLUE", 12 },
        { "BRIGHT_MAGENTA", 13 }, { "BRIGHT_CYAN", 14 }, { "BRIGHT_WHITE", 15 },
    };

    if (color_tag_equal(tag, tag_len, "RESET") ||
        color_tag_equal(tag, tag_len, "DEFAULT")) {
        *color = DEFAULT_FG;
        return true;
    }

    for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); i++) {
        if (color_tag_equal(tag, tag_len, colors[i].name)) {
            *color = colors[i].color;
            return true;
        }
    }
    return false;
}

static void emit_color_tag_prefix(term_t *t)
{
    put_printable(t, '$');
    for (uint8_t i = 0; i < t->color_tag_len; i++)
        put_printable(t, (uint8_t)t->color_tag[i]);
}

static void csi_begin(term_t *t)
{
    for (int i = 0; i < MAX_PARAMS; i++) t->params[i] = -1;
    t->np = 1;
    t->priv = t->inter = false;
    t->state = ST_CSI;
}

static void term_putc(term_t *t, uint8_t c)
{
    switch (t->state) {

    case ST_COLOR_TAG:
        if (c == '$') {
            uint8_t color;
            if (color_tag_lookup(t->color_tag, t->color_tag_len, &color))
                t->fg = color;
            else {
                emit_color_tag_prefix(t);
                put_printable(t, '$');
            }
            t->color_tag_len = 0;
            t->state = ST_NORMAL;
        } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_') {
            if (t->color_tag_len < sizeof(t->color_tag) - 1) {
                t->color_tag[t->color_tag_len++] = (char)c;
            } else {
                emit_color_tag_prefix(t);
                put_printable(t, c);
                t->color_tag_len = 0;
                t->state = ST_COLOR_TAG_LITERAL;
            }
        } else {
            emit_color_tag_prefix(t);
            t->color_tag_len = 0;
            t->state = ST_NORMAL;
            term_putc(t, c);
        }
        return;

    case ST_COLOR_TAG_LITERAL:
        if (c == '$') {
            put_printable(t, c);
            t->state = ST_NORMAL;
        } else if (c < 0x20 || c == 0x7F) {
            t->state = ST_NORMAL;
            term_putc(t, c);
        } else {
            put_printable(t, c);
        }
        return;

    case ST_ESC:
        t->state = ST_NORMAL;
        switch (c) {
        case '[': csi_begin(t); break;
        case ']': t->state = ST_OSC; break;
        case '(': case ')': case '*': case '+': case '#':
            t->state = ST_ESC_SKIP; break;          /* charset select etc. */
        case 'c': term_reset(t); break;
        case '7':
            t->s_row = t->row; t->s_col = imin(t->col, t->cols - 1);
            t->s_fg = t->fg; t->s_bg = t->bg;
            t->s_bold = t->bold; t->s_reverse = t->reverse;
            break;
        case '8':
            set_pos(t, t->s_row, t->s_col);
            t->fg = t->s_fg; t->bg = t->s_bg;
            t->bold = t->s_bold; t->reverse = t->s_reverse;
            break;
        case 'D': linefeed(t); break;
        case 'E': t->col = 0; linefeed(t); break;
        case 'M': if (t->row > 0) t->row--; break;
        default: break;
        }
        return;

    case ST_ESC_SKIP:
        t->state = ST_NORMAL;
        return;

    case ST_OSC:                                    /* skip until BEL or ESC \ */
        if (c == 0x07)      t->state = ST_NORMAL;
        else if (c == 0x1B) t->state = ST_ESC;
        return;

    case ST_CSI:
        if (c >= '0' && c <= '9') {
            int *p = &t->params[t->np - 1];
            if (*p < 0) *p = 0;
            if (*p < 9999) *p = *p * 10 + (c - '0');
        } else if (c == ';') {
            if (t->np < MAX_PARAMS) t->params[t->np++] = -1;
        } else if (c == '?' || c == '<' || c == '=' || c == '>') {
            t->priv = true;
        } else if (c >= 0x20 && c <= 0x2F) {
            t->inter = true;
        } else if (c >= 0x40 && c <= 0x7E) {
            csi_dispatch(t, c);
            t->state = ST_NORMAL;
        } else if (c == 0x1B) {
            t->state = ST_ESC;
        } else if (c == 0x18 || c == 0x1A) {
            t->state = ST_NORMAL;
        } else if (c < 0x20) {
            control(t, c);                          /* controls run inside CSI */
        }
        return;

    default:
        break;
    }

    /* ST_NORMAL */
    if (c == '$')        { t->color_tag_len = 0; t->state = ST_COLOR_TAG; }
    else if (c == 0x1B)  t->state = ST_ESC;
    else if (c < 0x20)   control(t, c);
    else if (c == 0x7F)  { /* DEL ignored */ }
    else                 put_printable(t, c);
}

static void term_write(term_t *t, const char *s)
{
    while (*s) term_putc(t, (uint8_t)*s++);
}

/* ------------------------------------------------------------------ */
/* Batch bracket: erase cursor -> mutate -> flush -> draw cursor -> show */
/* ------------------------------------------------------------------ */

static void term_begin(term_t *t)
{
    cursor_erase(t);
}

static void term_end(term_t *t)
{
    term_flush(t);
    cursor_draw(t);
    term_present(t);
}

/* ------------------------------------------------------------------ */
/* Init                                                                */
/* ------------------------------------------------------------------ */

static bool term_init(term_t *t, int cols, int rows, int sb_lines, int px, int py)
{
    memset(t, 0, sizeof(*t));
    t->cols = cols;
    t->rows = rows;
    t->px = px;
    t->py = py;
    t->sb_max = sb_lines;
    t->total  = rows + sb_lines;

    t->cells   = kmalloc((size_t)t->total * (size_t)cols * sizeof(cell_t));
    t->surface = image_create(cols * g_fw, rows * g_fh, &g_pixfmt);
    t->scratch = image_create(cols * g_fw, rows * g_fh, &g_pixfmt);
    if (!t->cells || !t->surface || !t->scratch)
        return false;

    cell_t b = { ' ', DEFAULT_FG, DEFAULT_BG, 0 };
    for (size_t i = 0; i < (size_t)t->total * (size_t)cols; i++)
        t->cells[i] = b;

    t->fg = DEFAULT_FG;
    t->bg = DEFAULT_BG;
    t->cursor_visible = true;
    t->state = ST_NORMAL;

    for (int r = 0; r < rows; r++){
        paint_line(t, r, row_ptr(t, r));
    }
    
    range_add(&t->dirty, 0, rows);
    return true;
}

void compositor_handle_key_event(struct input_sink *self, struct key_event *ev) {
    struct kbd_state state;
    get_kbd_state(&state);

    if(ev->pressed && ev->code == KEY_pageup){
        serial_print("PAGEUP!");
    }

    if (ev->pressed) {

        char c = (char)ev->text;
        if (c == 0) { return; }

        tty_t* active_tty = get_active_tty();
        active_tty->input_sink.handle_key_event(&active_tty->input_sink, ev);
       
    }
}

static bool compositor_init(void)
{
    struct framebuffer fb = get_framebuffer();
    serial_print("framebuffer at 0x%x\n", fb.addr);

    mouse_max_x = (int16_t)fb.width;
    mouse_max_y = (int16_t)fb.height;

    g_pixfmt.bpp        = fb.fmt.bpp;
    g_pixfmt.red_pos    = fb.fmt.red_pos;
    g_pixfmt.red_bits   = fb.fmt.red_bits;
    g_pixfmt.green_pos  = fb.fmt.green_pos;
    g_pixfmt.green_bits = fb.fmt.green_bits;
    g_pixfmt.blue_pos   = fb.fmt.blue_pos;
    g_pixfmt.blue_bits  = fb.fmt.blue_bits;

    hardware_buffer = image_wrap(fb.addr, fb.width, fb.height, fb.pitch, &g_pixfmt);

    load_psf1_font(&g_font, "/sys/fonts/templeos-8x8-512.psf1");
    if (!g_font.width || !g_font.height) {
        serial_print("ERR: compositor font unavailable\n");
        return false;
    }
    g_fw = (int)(g_font.width * COMPOSITOR_FONT_SCALE);
    g_fh = (int)(g_font.height * COMPOSITOR_FONT_SCALE);

    for (int i = 0; i < 16; i++) {
        g_swatch[i] = image_create(g_fw, g_fh, &g_pixfmt);
        if (!g_swatch[i]) {
            serial_print("ERR: compositor swatch allocation failed\n");
            return false;
        }
        image_clear(g_swatch[i], g_palette[i]);
    }

    int cols = (int)hardware_buffer.width  / g_fw;
    int rows = (int)hardware_buffer.height / g_fh;
    if (cols < 1 || rows < 1) {
        serial_print("ERR: framebuffer too small for terminal\n");
        return false;
    }

    if (!term_init(&g_term, cols, rows, SCROLLBACK_LINES, 0, 0)) {
        serial_print("ERR: terminal allocation failed\n");
        return false;
    }
    g_page_lines = imax(1, rows - 1);

    image_clear(&hardware_buffer, g_palette[DEFAULT_BG & 15]);   /* margins */
    term_present(&g_term);

    struct input_sink *sink = kmalloc(sizeof(struct input_sink));

    create_input_sink(sink, compositor_handle_key_event, NULL);
    set_active_sink(sink);
    

    return true;
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

/* Scroll the view. lines > 0 = towards older output, < 0 = towards newer.
 * Safe to call from a keyboard handler: it only records a request. */
void compositor_scroll_lines(int lines)
{
    spinlock_acquire(&g_req_lock);
    g_req_lines += lines;
    g_req_any = true;
    spinlock_release(&g_req_lock);
}

void compositor_scroll_page_up(void)   { compositor_scroll_lines( g_page_lines); }
void compositor_scroll_page_down(void) { compositor_scroll_lines(-g_page_lines); }

void compositor_scroll_bottom(void)
{
    spinlock_acquire(&g_req_lock);
    g_req_bottom = true;
    g_req_any = true;
    spinlock_release(&g_req_lock);
}

void compositor_clear_screen(void)
{
    spinlock_acquire(&g_req_lock);
    g_req_clear = true;
    g_req_any = true;
    spinlock_release(&g_req_lock);
}

/* blocking read, kept because other modules may still call it */
char read_tty_output(tty_t *tty)
{
    while (tty->output_head == tty->output_tail) {
        tty->task_backend_wait = current_task;
        block_task(current_task);
        if (tty->output_head != tty->output_tail)
            wake_task(current_task);
        if (current_task->state == TASK_BLOCKED)
            __asm__ __volatile__("int $32");
    }
    if (tty->task_backend_wait == current_task)
        tty->task_backend_wait = NULL;

    spinlock_acquire(&tty->output_lock);
    char c = tty->output_buff[tty->output_tail];
    tty->output_tail = (tty->output_tail + 1) % TTY_OUTPUT_BUFF_SIZE;
    spinlock_release(&tty->output_lock);
    return c;
}

/* ------------------------------------------------------------------ */
/* Driver loop                                                         */
/* ------------------------------------------------------------------ */

static bool tty_pop(tty_t *tty, char *out)
{
    if (tty->output_head == tty->output_tail)
        return false;
    spinlock_acquire(&tty->output_lock);
    *out = tty->output_buff[tty->output_tail];
    tty->output_tail = (tty->output_tail + 1) % TTY_OUTPUT_BUFF_SIZE;
    spinlock_release(&tty->output_lock);
    return true;
}

void compositor_main(void)
{
    if (!compositor_init())
        return;

    term_t *t = &g_term;
    serial_print("terminal %dx%d, %d scrollback lines\n",
                 t->cols, t->rows, t->sb_max);

    for (;;) {
        tty_t *tty = get_active_tty();
        bool has = tty && tty->output_head != tty->output_tail;

        if (!has && !g_req_any) {
            COMPOSITOR_IDLE();
            continue;
        }

        /* grab pending requests */
        int  req_lines = 0;
        bool req_bottom = false, req_clear = false;
        if (g_req_any) {
            spinlock_acquire(&g_req_lock);
            req_lines  = g_req_lines;  g_req_lines  = 0;
            req_bottom = g_req_bottom; g_req_bottom = false;
            req_clear  = g_req_clear;  g_req_clear  = false;
            g_req_any  = false;
            spinlock_release(&g_req_lock);
        }

        term_begin(t);

        if (req_lines)
            term_set_view(t, t->view_off + req_lines);
        if (req_bottom)
            term_set_view(t, 0);

        /* new output or a clear always returns to the live view */
        if ((has || req_clear) && t->view_off)
            term_set_view(t, 0);

        if (req_clear)
            term_write(t, "\x1b[2J\x1b[H");

        if (has) {
            char c;
            int  n = 0;
            while (n < MAX_DRAIN && tty_pop(tty, &c)) {
                term_putc(t, (uint8_t)c);
                n++;
            }
        }

        term_end(t);
    }
}