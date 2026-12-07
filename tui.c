/*
 * tui.c - Terminal graphics: cell buffer, coloured text, panels, event log
 *         and the channel widgets.
 *
 * What the terminal can show is decided once, from the environment (see
 * tui_caps_detect in tui.h): the drawing code always uses the 256-colour
 * palette and Unicode, and the output is adapted when it is sent: 16
 * colours, no colours (attributes only: bold, faint, reverse), the code
 * page 437 of the Linux console, or plain ASCII.
 *
 * Two variants for the classic demos, chosen with environment variables:
 *   RDT_PANE=left|right  the program draws in one half of the terminal only,
 *                        which it shares with the other program ("split" mode
 *                        of demo.sh, without tmux): left and right halves; if
 *                        the window is narrow and tall, top and bottom
 *   RDT_BASIC=1|0        16 colours and only code page 437 characters, for
 *                        the Linux text console (on by itself with
 *                        TERM=linux; 0 turns it off)
 */
#include "tui.h"
#include "i18n.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

typedef struct {
    char   ch[5];                   /* one UTF-8 character; "" = right half of a wide one */
    tstyle st;
} tcell;

enum { MODE_OFF, MODE_SCREEN, MODE_TEXT, MODE_VIRTUAL };
enum { PANE_NONE, PANE_LEFT, PANE_RIGHT };

static int    g_mode = MODE_OFF;
static int    g_w, g_h;             /* drawing area */
static int    g_bw, g_bh;           /* buffer: the area plus the separator row/column, if any */
static int    g_x0, g_y0;           /* screen position where the buffer starts */
static int    g_pane = PANE_NONE;
static tcell *g_cur, *g_prev;       /* frame being built / already on screen */
static int    g_full_redraw, g_clear;
static int    g_title_set, g_title_pushed;
static long long g_t0;

static tui_caps g_caps;
static int      g_caps_done;
static int      g_force = -1;       /* --color: -1 auto, 0 never, 1 always */
static int      g_mouse_want, g_mouse_on;

static struct termios g_term_orig;
static int            g_term_saved;

static volatile sig_atomic_t g_winch, g_quit;

/* Boxes drawn in this frame, for tui_check_frame */
typedef struct { int x, y, w, h; } boxrec;
#define MAX_BOXES 256
static boxrec g_box[MAX_BOXES];
static int    g_nbox;

/* Clipping rectangles: [x0, x1) x [y0, y1) */
typedef struct { int x0, y0, x1, y1; } cliprec;
#define MAX_CLIP 8
static cliprec g_clip[MAX_CLIP + 1];
static int     g_nclip;

/* ------------------------------------------------------------------ */
/* What the terminal can show                                         */
/* ------------------------------------------------------------------ */

static const char *real_getenv(const char *name)
{
    return getenv(name);
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int has_ci(const char *hay, const char *needle)
{
    size_t i, k, n = strlen(needle);

    for (i = 0; hay[i]; i++) {
        for (k = 0; k < n && hay[i + k] && lower((unsigned char)hay[i + k]) == lower((unsigned char)needle[k]); k++)
            ;
        if (k == n)
            return 1;
    }
    return 0;
}

static int word_is(const char *v, const char *list)
{
    char w[16];
    const char *p = list;

    while (*p) {
        size_t k = 0;
        while (*p && *p != ' ' && k + 1 < sizeof(w))
            w[k++] = *p++;
        w[k] = '\0';
        while (*p == ' ')
            p++;
        if (strlen(v) == k) {
            size_t i;
            for (i = 0; i < k && lower((unsigned char)v[i]) == w[i]; i++)
                ;
            if (i == k)
                return 1;
        }
    }
    return 0;
}

#define OFF_WORDS "0 no off false never none mono monochrome"
#define ON_WORDS  "1 yes on true always force"

void tui_caps_detect(tui_caps *c, tui_getenv_fn env)
{
    const char *term, *v;
    static const char *const loc[] = { "LC_ALL", "LC_CTYPE", "LANG" };
    size_t i;

    if (!env)
        env = real_getenv;
    term = env("TERM");
    if (!term)
        term = "";
    c->color = TUI_COLOR_256;
    c->glyphs = TUI_GLYPH_UTF8;
    c->screen = 1;
    c->mouse = 1;

    if (!strcmp(term, "dumb")) {
        c->screen = 0;
        c->color = TUI_COLOR_NONE;
    } else if (!strncmp(term, "linux", 5) || !strncmp(term, "cons", 4)) {
        c->color = TUI_COLOR_16;                 /* the Linux text console */
        c->glyphs = TUI_GLYPH_CP437;
    } else if (term[0] == 'v' && term[1] == 't' && term[2] >= '0' && term[2] <= '9') {
        c->color = TUI_COLOR_NONE;               /* vt100, vt220: no colour, no Unicode */
        c->glyphs = TUI_GLYPH_ASCII;
    } else if (!strcmp(term, "xterm-color") || !strcmp(term, "xterm-16color") || !strncmp(term, "ansi", 4) ||
               !strcmp(term, "rxvt") || !strncmp(term, "eterm", 5) || !strcmp(term, "cygwin")) {
        c->color = TUI_COLOR_16;
    }

    /* the locale says which characters the terminal expects: one that is
     * set and is not UTF-8 gets plain ASCII (none set: assume UTF-8) */
    for (i = 0; i < sizeof(loc) / sizeof(loc[0]); i++) {
        v = env(loc[i]);
        if (v && *v) {
            if (c->glyphs == TUI_GLYPH_UTF8 && !has_ci(v, "utf-8") && !has_ci(v, "utf8"))
                c->glyphs = TUI_GLYPH_ASCII;
            break;
        }
    }

    v = env("RDT_BASIC");
    if (v && *v) {
        if (strcmp(v, "0") != 0) {
            c->color = TUI_COLOR_16;
            c->glyphs = TUI_GLYPH_CP437;
        } else if (c->glyphs == TUI_GLYPH_CP437) {
            c->color = TUI_COLOR_256;
            c->glyphs = TUI_GLYPH_UTF8;
        }
    }
    v = env("HOPLAB_ASCII");
    if (v && *v) {
        if (word_is(v, OFF_WORDS)) {
            if (c->glyphs == TUI_GLYPH_ASCII)
                c->glyphs = TUI_GLYPH_UTF8;
        } else {
            c->glyphs = TUI_GLYPH_ASCII;
        }
    }
    v = env("NO_COLOR");                        /* https://no-color.org */
    if (v && *v)
        c->color = TUI_COLOR_NONE;
    v = env("HOPLAB_COLOR");                    /* the user's own choice wins over NO_COLOR */
    if (v && *v) {
        if (word_is(v, OFF_WORDS))
            c->color = TUI_COLOR_NONE;
        else if (word_is(v, "16 basic 8"))
            c->color = TUI_COLOR_16;
        else if (word_is(v, "256 " ON_WORDS " truecolor 24bit"))
            c->color = TUI_COLOR_256;
    }
    v = env("HOPLAB_MOUSE");
    if (v && *v)
        c->mouse = !word_is(v, OFF_WORDS);
}

const tui_caps *tui_get_caps(void)
{
    if (!g_caps_done) {
        tui_caps_detect(&g_caps, NULL);
        g_caps_done = 1;
    }
    return &g_caps;
}

void tui_set_caps(const tui_caps *c)
{
    g_caps = *c;
    g_caps_done = 1;
}

int tui_color_option(const char *when)
{
    tui_caps c;

    if (!when)
        return -1;
    tui_get_caps();
    if (!strcmp(when, "auto")) {
        tui_caps_detect(&c, NULL);
        g_caps.color = c.color;
        g_force = -1;
    } else if (word_is(when, OFF_WORDS)) {
        g_caps.color = TUI_COLOR_NONE;
        g_force = 0;
    } else if (word_is(when, ON_WORDS)) {
        if (g_caps.color == TUI_COLOR_NONE)
            g_caps.color = TUI_COLOR_256;
        g_force = 1;
    } else if (!strcmp(when, "16")) {
        g_caps.color = TUI_COLOR_16;
        g_force = 1;
    } else if (!strcmp(when, "256")) {
        g_caps.color = TUI_COLOR_256;
        g_force = 1;
    } else {
        return -1;
    }
    return 0;
}

int tui_stream_color(FILE *f)
{
    const tui_caps *c = tui_get_caps();

    if (g_force == 0)
        return TUI_COLOR_NONE;
    if (g_force == 1)
        return c->color;
    return f && isatty(fileno(f)) && c->screen ? c->color : TUI_COLOR_NONE;
}

int tui_screen_ok(void)
{
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) && tui_get_caps()->screen;
}

/* ------------------------------------------------------------------ */
/* Buffered output: one frame = a single write()                      */
/* ------------------------------------------------------------------ */

static char  *g_out;
static size_t g_out_len, g_out_cap;

static void out_add(const char *s, size_t n)
{
    if (g_out_len + n > g_out_cap) {
        size_t cap = g_out_cap ? g_out_cap : 65536;
        char *p;
        while (cap < g_out_len + n)
            cap *= 2;
        p = realloc(g_out, cap);
        if (!p)
            return;
        g_out = p;
        g_out_cap = cap;
    }
    memcpy(g_out + g_out_len, s, n);
    g_out_len += n;
}

static void out_str(const char *s)
{
    out_add(s, strlen(s));
}

/* A write() to a terminal does not mix with those of other processes,
 * provided no signal breaks it: in split mode the other program writes to
 * the same terminal, so signals stay blocked. */
static void out_flush(void)
{
    sigset_t block, old;
    size_t off = 0;

    if (g_mode == MODE_VIRTUAL)
        return;                         /* kept for tui_virtual_output */
    sigemptyset(&block);
    sigaddset(&block, SIGWINCH);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGHUP);
    sigprocmask(SIG_BLOCK, &block, &old);
    while (off < g_out_len) {
        ssize_t n = write(STDOUT_FILENO, g_out + off, g_out_len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        off += (size_t)n;
    }
    sigprocmask(SIG_SETMASK, &old, NULL);
    g_out_len = 0;
}

/* ------------------------------------------------------------------ */
/* Life cycle                                                         */
/* ------------------------------------------------------------------ */

static void on_winch(int sig) { (void)sig; g_winch = 1; }
static void on_quit(int sig)  { (void)sig; g_quit = 1; }

static int alloc_buffers(void)
{
    free(g_cur);
    free(g_prev);
    g_cur  = calloc((size_t)g_bw * (size_t)g_bh + 1, sizeof(tcell));
    g_prev = calloc((size_t)g_bw * (size_t)g_bh + 1, sizeof(tcell));
    return g_cur && g_prev;
}

static void resize(void)
{
    struct winsize ws;
    int w = 80, h = 24;

    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        w = ws.ws_col;
        h = ws.ws_row;
    }
    if (w > 1000) w = 1000;
    if (h > 500)  h = 500;

    /* half screen: side by side if there is room in width, otherwise one
     * above the other. An empty column (or row) separates the two areas: the
     * first program draws it, so nothing old is left after a resize. Both
     * decide from the same dimensions. */
    g_x0 = g_y0 = 0;
    g_bw = w;
    g_bh = h;
    if (g_pane != PANE_NONE) {
        int first = g_pane == PANE_LEFT;
        if (w >= 2 * TUI_MIN_W + 1 || h < 2 * TUI_MIN_H + 1) {
            int sep = (w - 1) / 2;
            if (first) {
                g_bw = sep + 1;
                w = sep;
            } else {
                g_x0 = sep + 1;
                w = w - sep - 1;
                g_bw = w;
            }
        } else {
            int sep = (h - 1) / 2;
            if (first) {
                g_bh = sep + 1;
                h = sep;
            } else {
                g_y0 = sep + 1;
                h = h - sep - 1;
                g_bh = h;
            }
        }
    }

    if (!alloc_buffers()) {
        tui_shutdown();
        fprintf(stderr, "%s", _("out of memory\n"));
        exit(EXIT_FAILURE);
    }
    g_w = w;
    g_h = h;
    g_full_redraw = 1;
}

void tui_enable_mouse(int on)
{
    g_mouse_want = on;
}

int tui_init(void)
{
    const char *pane = getenv("RDT_PANE");
    struct sigaction sa;
    static int exit_hook;

    tui_get_caps();
    g_t0 = rdt_now_ms();
    g_pane = pane && strcmp(pane, "left") == 0  ? PANE_LEFT
           : pane && strcmp(pane, "right") == 0 ? PANE_RIGHT : PANE_NONE;

    /* no SA_RESTART: poll() is interrupted at once and the loop reacts */
    memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_quit;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    if (!isatty(STDOUT_FILENO) || !g_caps.screen) {
        g_mode = MODE_TEXT;
        return 0;
    }

    sa.sa_handler = on_winch;
    sigaction(SIGWINCH, &sa, NULL);

    g_mode = MODE_SCREEN;
    g_title_set = 0;
    if (!exit_hook) {
        atexit(tui_shutdown);
        exit_hook = 1;
    }

    /* in half-screen mode terminal and keyboard belong to whoever split the screen */
    if (g_pane == PANE_NONE) {
        /* keyboard without echo and without waiting for Enter */
        if (isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &g_term_orig) == 0) {
            struct termios t = g_term_orig;
            t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
            t.c_iflag &= ~(tcflag_t)(ICRNL | IXON);   /* Enter reads as \r; Ctrl+S, Ctrl+Q are keys */
            t.c_cc[VMIN]  = 0;
            t.c_cc[VTIME] = 0;
            tcsetattr(STDIN_FILENO, TCSANOW, &t);
            g_term_saved = 1;
        }
        /* alternate screen, hidden cursor, no automatic line wrap */
        out_str("\033[?1049h\033[?25l\033[?7l\033[2J");
        g_mouse_on = g_mouse_want && g_caps.mouse && g_term_saved;
        if (g_mouse_on)
            out_str("\033[?1000h\033[?1006h");     /* clicks and wheel, SGR coordinates */
        out_flush();
    }
    resize();
    return 1;
}

void tui_shutdown(void)
{
    if (g_mode == MODE_SCREEN && g_pane != PANE_NONE) {
        /* the final summary must not land on the other half of the screen:
         * it goes to the file named by demo.sh (RDT_PANE_LOG) */
        const char *log = getenv("RDT_PANE_LOG");
        int fd;

        out_str("\033[0m");
        out_flush();
        fflush(stdout);
        fd = open(log && *log ? log : "/dev/null", O_WRONLY | O_APPEND | O_CREAT, 0600);
        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            close(fd);
        }
    } else if (g_mode == MODE_SCREEN) {
        if (g_mouse_on)
            out_str("\033[?1006l\033[?1000l");
        g_mouse_on = 0;
        out_str("\033[0m\033[?7h\033[?25h\033[?1049l");
        if (g_title_pushed)
            out_str("\033[23;0t");               /* the title the window had before */
        g_title_pushed = 0;
        if (g_caps.glyphs == TUI_GLYPH_CP437)
            out_str("\033[2J\033[H");     /* the Linux console has no alternate screen */
        out_flush();
        if (g_term_saved)
            tcsetattr(STDIN_FILENO, TCSANOW, &g_term_orig);
        g_term_saved = 0;
    }
    g_mode = MODE_OFF;
}

int tui_interactive(void)  { return g_mode == MODE_SCREEN; }
int tui_should_quit(void)  { return g_quit; }
int tui_width(void)        { return g_w; }
int tui_height(void)       { return g_h; }

long long tui_elapsed_ms(void)
{
    return rdt_now_ms() - g_t0;
}

void tui_set_title(const char *title)
{
    char t[200];
    size_t k = 0;

    if (g_mode != MODE_SCREEN || g_pane != PANE_NONE || g_caps.glyphs == TUI_GLYPH_CP437 || !title)
        return;
    for (; *title && k + 1 < sizeof(t); title++)
        if ((unsigned char)*title >= 0x20 && *title != 0x7F)
            t[k++] = *title;
    t[k] = '\0';
    if (!g_title_pushed) {
        out_str("\033[22;0t");                     /* keep the old title, to put it back */
        g_title_pushed = 1;
    }
    out_str("\033]2;");
    out_str(t);
    out_str("\007");
    g_title_set = 1;
}

void tui_redraw(void)
{
    g_full_redraw = 1;
    g_clear = 1;
}

void tui_wait(int fd, int ms)
{
    struct pollfd p[2];
    nfds_t n = 0;

    if (fd >= 0) {
        p[n].fd = fd;
        p[n].events = POLLIN;
        n++;
    }
    if (g_mode == MODE_SCREEN && g_term_saved) {
        p[n].fd = STDIN_FILENO;
        p[n].events = POLLIN;
        n++;
    }
    poll(p, n, ms);
}

/* ------------------------------------------------------------------ */
/* Keyboard and mouse                                                 */
/* ------------------------------------------------------------------ */

static unsigned char g_in[512];
static int           g_in_len;
static tui_mouse_ev  g_mouse;

static int mouse_report(int btn, int x, int y, int press, tui_mouse_ev *m)
{
    if (btn & 32)
        return TK_NONE;                     /* motion */
    if (btn & 64) {
        if ((btn & 3) > 1)
            return TK_NONE;                 /* horizontal wheel */
        m->button = TUI_MB_WHEEL_UP + (btn & 1);
        m->press = 1;
    } else {
        m->button = btn & 3;
        m->press = press && (btn & 3) != 3;
        if ((btn & 3) == 3)
            m->button = TUI_MB_LEFT;        /* X10 release: which button is not said */
    }
    m->x = x;
    m->y = y;
    return TK_MOUSE;
}

/* ESC [ ... : parameters, intermediates, one final byte */
static int parse_csi(const unsigned char *b, int n, int *used, tui_mouse_ev *m)
{
    int i = 2, p[8] = { 0 }, np = 0, priv = 0;
    unsigned char fin;

    if (n < 3)
        return TK_MORE;
    if (b[2] == 'M') {                      /* X10 mouse: ESC [ M button x y, each + 32 */
        if (n < 6)
            return TK_MORE;
        *used = 6;
        return mouse_report(b[3] - 32, b[4] - 33, b[5] - 33, 1, m);
    }
    if (b[2] == '[') {                      /* the Linux console: F1-F5 are ESC [ [ A-E */
        if (n < 4)
            return TK_MORE;
        *used = 4;
        return b[3] == 'A' ? TK_F1 : TK_NONE;
    }
    if (b[2] == '<' || b[2] == '?' || b[2] == '>' || b[2] == '=') {
        priv = b[2];
        i = 3;
    }
    for (; i < n; i++) {
        unsigned char c = b[i];

        if (c >= '0' && c <= '9') {
            if (np == 0)
                np = 1;
            if (p[np - 1] < 100000)
                p[np - 1] = p[np - 1] * 10 + (c - '0');
        } else if (c == ';' || c == ':') {
            if (np == 0)
                np = 1;
            if (np < 8)
                np++;
        } else if (c >= 0x20 && c <= 0x2F) {
            ;                               /* intermediate byte */
        } else if (c >= 0x40 && c <= 0x7E) {
            break;
        } else {
            *used = i;                      /* not a sequence after all: drop what was read */
            return TK_NONE;
        }
        if (i >= 48) {                      /* absurdly long: discard it */
            *used = i + 1;
            return TK_NONE;
        }
    }
    if (i >= n)
        return TK_MORE;
    *used = i + 1;
    fin = b[i];
    if (priv == '<') {
        if ((fin != 'M' && fin != 'm') || np < 3)
            return TK_NONE;
        return mouse_report(p[0], p[1] - 1, p[2] - 1, fin == 'M', m);
    }
    if (priv)
        return TK_NONE;
    switch (fin) {
    case 'A': return TK_UP;
    case 'B': return TK_DOWN;
    case 'C': return TK_RIGHT;
    case 'D': return TK_LEFT;
    case 'H': return TK_HOME;
    case 'F': return TK_END;
    case 'Z': return TK_BTAB;
    case 'P': return TK_F1;
    case '~':
        switch (np ? p[0] : 0) {
        case 1: case 7: return TK_HOME;
        case 4: case 8: return TK_END;
        case 2:         return TK_INSERT;
        case 3:         return TK_DEL;
        case 5:         return TK_PGUP;
        case 6:         return TK_PGDN;
        case 11:        return TK_F1;
        default:        return TK_NONE;      /* other function keys, paste markers */
        }
    default:
        return TK_NONE;                     /* focus reports and the like */
    }
}

int tui_key_parse(const unsigned char *b, int n, int *used, tui_mouse_ev *m)
{
    tui_mouse_ev dummy;
    unsigned c;

    *used = 0;
    if (!m)
        m = &dummy;
    if (n <= 0)
        return TK_NONE;
    c = b[0];
    if (c != 27) {
        int need, i;
        unsigned cp;

        if (c == '\r' || c == '\n') {
            *used = 1;
            return TK_ENTER;
        }
        if (c == 8 || c == 127) {
            *used = 1;
            return TK_BACKSPACE;
        }
        if (c < 0x80) {
            *used = 1;
            return (int)c;
        }
        need = (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!need) {
            *used = 1;                      /* stray continuation byte or invalid lead */
            return TK_NONE;
        }
        cp = c & (0x7Fu >> need);
        for (i = 1; i < need; i++) {
            if (i >= n)
                return TK_MORE;
            if ((b[i] & 0xC0) != 0x80) {
                *used = i;                  /* broken character: drop what we have */
                return TK_NONE;
            }
            cp = cp << 6 | (b[i] & 0x3Fu);
        }
        *used = need;
        if ((need == 2 && cp < 0x80) || (need == 3 && cp < 0x800) || (need == 4 && cp < 0x10000) ||
            (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF || cp < 0xA0)
            return TK_NONE;                 /* overlong, surrogate, out of range, C1 control */
        return (int)(TK_UTF8 | cp);
    }
    if (n == 1)
        return TK_MORE;
    if (b[1] == '[')
        return parse_csi(b, n, used, m);
    if (b[1] == 'O') {                      /* SS3: application cursor keys, F1-F4 */
        if (n < 3)
            return TK_MORE;
        *used = 3;
        switch (b[2]) {
        case 'A': return TK_UP;
        case 'B': return TK_DOWN;
        case 'C': return TK_RIGHT;
        case 'D': return TK_LEFT;
        case 'H': return TK_HOME;
        case 'F': return TK_END;
        case 'P': return TK_F1;
        case 'M': return TK_ENTER;          /* keypad Enter */
        default:  return TK_NONE;
        }
    }
    /* Esc followed by anything else stands alone (Alt+key arrives as Esc, key) */
    *used = 1;
    return TK_ESC;
}

static int in_fill(int wait_ms)
{
    ssize_t n;

    if (g_mode != MODE_SCREEN || !g_term_saved || g_in_len >= (int)sizeof(g_in))
        return 0;
    if (wait_ms > 0) {
        struct pollfd p;
        p.fd = STDIN_FILENO;
        p.events = POLLIN;
        if (poll(&p, 1, wait_ms) <= 0)
            return 0;
    }
    n = read(STDIN_FILENO, g_in + g_in_len, sizeof(g_in) - (size_t)g_in_len);
    if (n <= 0)
        return 0;
    g_in_len += (int)n;
    return 1;
}

int tui_key(void)
{
    for (;;) {
        int used = 0, k;

        if (g_in_len == 0 && !in_fill(0))
            return TK_NONE;
        k = tui_key_parse(g_in, g_in_len, &used, &g_mouse);
        if (k == TK_MORE) {
            /* the rest of a sequence may still be on its way (slow links) */
            if (in_fill(30))
                continue;
            /* it is not: a lone Esc; any other partial input is dropped */
            k = g_in[0] == 27 ? TK_ESC : TK_NONE;
            used = 1;
        }
        if (used <= 0)
            used = 1;
        memmove(g_in, g_in + used, (size_t)(g_in_len - used));
        g_in_len -= used;
        if (k == TK_MOUSE) {
            g_mouse.x -= g_x0;
            g_mouse.y -= g_y0;
            if (!g_mouse.press)
                continue;                   /* releases mean nothing here */
        }
        if (k != TK_NONE)
            return k;
    }
}

const tui_mouse_ev *tui_last_mouse(void)
{
    return &g_mouse;
}

void tui_set_last_mouse(const tui_mouse_ev *m)
{
    if (m)
        g_mouse = *m;
}

int tui_key_utf8(int key, char out[5])
{
    unsigned cp;

    if (key >= 0x20 && key < 0x7F) {
        out[0] = (char)key;
        out[1] = '\0';
        return 1;
    }
    if (key < 0 || !(key & TK_UTF8))
        return 0;
    cp = (unsigned)key & 0x1FFFFF;
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | cp >> 6);
        out[1] = (char)(0x80 | (cp & 0x3F));
        out[2] = '\0';
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | cp >> 12);
        out[1] = (char)(0x80 | (cp >> 6 & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        out[3] = '\0';
        return 3;
    }
    out[0] = (char)(0xF0 | cp >> 18);
    out[1] = (char)(0x80 | (cp >> 12 & 0x3F));
    out[2] = (char)(0x80 | (cp >> 6 & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    out[4] = '\0';
    return 4;
}

/* ---- clickable regions ---- */

typedef struct { int x, y, w, h, id; } region;

#define MAX_REGIONS 768
static region g_rgn[MAX_REGIONS];
static int    g_nrgn;

void tui_region(int x, int y, int w, int h, int id)
{
    if (w <= 0 || h <= 0 || g_nrgn >= MAX_REGIONS)
        return;
    g_rgn[g_nrgn].x = x;
    g_rgn[g_nrgn].y = y;
    g_rgn[g_nrgn].w = w;
    g_rgn[g_nrgn].h = h;
    g_rgn[g_nrgn].id = id;
    g_nrgn++;
}

int tui_region_at(int x, int y)
{
    int i;

    for (i = g_nrgn - 1; i >= 0; i--)
        if (x >= g_rgn[i].x && x < g_rgn[i].x + g_rgn[i].w && y >= g_rgn[i].y && y < g_rgn[i].y + g_rgn[i].h)
            return g_rgn[i].id;
    return -1;
}

int tui_click_key(const tui_mouse_ev *m)
{
    int id;

    if (!m || m->button != TUI_MB_LEFT || !m->press)
        return TK_NONE;
    id = tui_region_at(m->x, m->y);
    return id >= TUI_REGION_KEY ? id - TUI_REGION_KEY : TK_NONE;
}

/* ------------------------------------------------------------------ */
/* Cells and frames                                                   */
/* ------------------------------------------------------------------ */

static int style_eq(tstyle a, tstyle b)
{
    return a.fg == b.fg && a.bg == b.bg && a.attr == b.attr;
}

/* Length in bytes of the UTF-8 character that starts at s */
static int cp_len(const char *s)
{
    unsigned char c = (unsigned char)*s;
    int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    int i;

    for (i = 1; i < n; i++)
        if ((s[i] & 0xC0) != 0x80)
            return 1;
    return n;
}

/* Code point of the n-byte character at s (0xFFFD if it is not valid UTF-8) */
static unsigned cp_decode(const char *s, int n)
{
    const unsigned char *u = (const unsigned char *)s;

    if (n == 1)
        return u[0] < 0x80 ? u[0] : 0xFFFD;
    if (n == 2)
        return (u[0] & 0x1Fu) << 6 | (u[1] & 0x3Fu);
    if (n == 3)
        return (u[0] & 0x0Fu) << 12 | (u[1] & 0x3Fu) << 6 | (u[2] & 0x3Fu);
    return (u[0] & 0x07u) << 18 | (u[1] & 0x3Fu) << 12 | (u[2] & 0x3Fu) << 6 | (u[3] & 0x3Fu);
}

int tui_cp_width(unsigned cp)
{
    if (cp < 0x300)
        return 1;
    if ((cp >= 0x300 && cp <= 0x36F) || (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x20D0 && cp <= 0x20FF) ||
        (cp >= 0xFE00 && cp <= 0xFE0F) || cp == 0xFEFF)
        return 0;                           /* combining marks, zero-width spaces, variation selectors */
    if ((cp >= 0x1100 && cp <= 0x115F) || cp == 0x2329 || cp == 0x232A ||
        (cp >= 0x2E80 && cp <= 0x303E) || (cp >= 0x3041 && cp <= 0x33FF) || (cp >= 0x3400 && cp <= 0x4DBF) ||
        (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0xA000 && cp <= 0xA4CF) || (cp >= 0xAC00 && cp <= 0xD7A3) ||
        (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
        (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1F64F) || (cp >= 0x1F900 && cp <= 0x1F9FF) ||
        (cp >= 0x20000 && cp <= 0x3FFFD))
        return 2;                           /* East Asian wide and full-width, emoji */
    return 1;
}

/* Columns of the n-byte character at s */
static int glyph_w(const char *s, int n)
{
    return (unsigned char)s[0] < 0x80 ? 1 : tui_cp_width(cp_decode(s, n));
}

static int cell_is_wide(const tcell *c)
{
    return (unsigned char)c->ch[0] >= 0x80 && glyph_w(c->ch, (int)strlen(c->ch)) == 2;
}

static void set_cell(int x, int y, const char *s, int n, tstyle st)
{
    tcell *c;
    unsigned cp;
    int w;

    if (x < 0 || y < 0 || x >= g_w || y >= g_h || n <= 0 || n > 4 || !g_cur)
        return;
    if (g_nclip && (x < g_clip[g_nclip].x0 || x >= g_clip[g_nclip].x1 || y < g_clip[g_nclip].y0 ||
                    y >= g_clip[g_nclip].y1))
        return;
    cp = cp_decode(s, n);
    /* control characters must never reach the terminal (a scenario file
     * could carry escape sequences): they become blanks */
    if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0)) {
        s = " ";
        n = 1;
        cp = ' ';
    } else if (cp == 0xFFFD && n == 1) {
        s = "?";                            /* a byte that is not UTF-8 */
    }
    w = tui_cp_width(cp);
    if (w == 0)
        return;
    if (w == 2 && x + 1 >= g_w) {           /* half a wide character would not show */
        s = " ";
        n = 1;
        w = 1;
    }
    c = &g_cur[y * g_bw + x];
    /* overwriting half of a wide character leaves the other half blank */
    if (c->ch[0] == '\0' && x > 0) {
        strcpy(c[-1].ch, " ");
    } else if (x + 1 < g_w && cell_is_wide(c)) {
        strcpy(c[1].ch, " ");
        c[1].st = c->st;
    }
    memcpy(c->ch, s, (size_t)n);
    c->ch[n] = '\0';
    c->st = st;
    if (w == 2) {
        if (x + 2 < g_w && cell_is_wide(&c[1]))
            strcpy(c[2].ch, " ");
        c[1].ch[0] = '\0';
        c[1].st = st;
    }
}

int tui_frame_begin(void)
{
    int i;

    if (g_mode != MODE_SCREEN && g_mode != MODE_VIRTUAL)
        return 0;
    if (g_winch && g_mode == MODE_SCREEN) {
        g_winch = 0;
        resize();
        g_clear = 1;
    }
    /* in half-screen mode not everything is cleared: only our own area is redrawn */
    if (g_clear && g_mode == MODE_SCREEN && g_pane == PANE_NONE)
        out_str("\033[0m\033[2J");
    g_clear = 0;
    if (g_mode == MODE_VIRTUAL)
        g_out_len = 0;
    for (i = 0; i < g_bw * g_bh; i++) {
        g_cur[i].ch[0] = ' ';
        g_cur[i].ch[1] = '\0';
        g_cur[i].st = TS(C_DEFAULT, C_DEFAULT, 0);
    }
    g_nrgn = 0;
    g_nbox = 0;
    g_nclip = 0;
    return 1;
}

/* ---- characters the terminal can show ---- */

/* Linux console: characters replaced with others found in the console fonts
 * (code page 437); the rest, such as accented letters, stay as they are. */
static const char *const CP437_GLYPHS[][2] = {
    { "╭", "┌" }, { "╮", "┐" }, { "╰", "└" }, { "╯", "┘" },
    { "┃", "║" }, { "━", "═" }, { "┗", "╚" }, { "┛", "╝" }, { "┄", "·" },
    { "▶", "►" }, { "◀", "◄" }, { "▸", "►" }, { "◂", "◄" }, { "▾", "▼" }, { "⇒", "→" }, { "⇄", "↔" },
    { "↻", "»" }, { "↵", "¶" }, { "↕", "↕" },
    { "✓", "√" }, { "✗", "x" }, { "×", "x" }, { "↯", "!" }, { "≠", "#" }, { "‖", "║" }, { "∥", "║" },
    { "◷", "○" }, { "●", "•" }, { "◉", "◙" }, { "◆", "♦" }, { "▣", "■" },
    { "…", "~" }, { "−", "-" }, { "—", "-" }, { "–", "-" }, { "╲", "\\" }, { "╱", "/" },
    { "▏", " " }, { "▎", " " }, { "▍", "▌" }, { "▋", "▌" }, { "▊", "█" }, { "▉", "█" },
    { "▁", "_" }, { "▂", "▄" }, { "▃", "▄" }, { "▅", "▄" }, { "▆", "█" }, { "▇", "█" },
};

/* Plain ASCII: one character for one, so that the layout does not move */
static const char *const ASCII_GLYPHS[][2] = {
    { "─", "-" }, { "━", "=" }, { "┄", "-" }, { "═", "=" }, { "│", "|" }, { "┃", "|" }, { "║", "|" },
    { "╭", "+" }, { "╮", "+" }, { "╰", "+" }, { "╯", "+" }, { "┌", "+" }, { "┐", "+" }, { "└", "+" },
    { "┘", "+" }, { "┗", "+" }, { "┛", "+" }, { "╚", "+" }, { "╝", "+" }, { "├", "+" }, { "┤", "+" },
    { "┬", "+" }, { "┴", "+" }, { "┼", "+" }, { "╱", "/" }, { "╲", "\\" }, { "╷", "|" }, { "╵", "|" },
    { "→", ">" }, { "⇒", ">" }, { "▶", ">" }, { "►", ">" }, { "▸", ">" }, { "⇉", ">" }, { "»", ">" },
    { "←", "<" }, { "◀", "<" }, { "◄", "<" }, { "◂", "<" }, { "«", "<" },
    { "↑", "^" }, { "▲", "^" }, { "↓", "v" }, { "▼", "v" }, { "▾", "v" }, { "↔", "=" }, { "⇄", "=" },
    { "↕", "|" }, { "↵", "<" }, { "↻", "@" }, { "◷", "@" },
    { "●", "o" }, { "◉", "@" }, { "○", "o" }, { "•", "*" }, { "◆", "*" }, { "♦", "*" }, { "◈", "*" },
    { "▣", "#" }, { "■", "#" }, { "◙", "#" }, { "□", "#" },
    { "✓", "+" }, { "√", "+" }, { "✗", "x" }, { "×", "x" }, { "↯", "!" }, { "≠", "#" }, { "‖", "=" },
    { "∥", "=" }, { "…", "~" }, { "·", "." }, { "—", "-" }, { "–", "-" }, { "−", "-" },
    { "≤", "<" }, { "≥", ">" }, { "≈", "~" }, { "∞", "~" }, { "∝", "~" }, { "∈", "E" },
    { "⊕", "+" }, { "⊔", "U" }, { "µ", "u" }, { "²", "2" }, { "⁶", "6" }, { "⁹", "9" }, { "§", "S" },
    { "¶", "P" }, { "λ", "l" }, { "β", "b" }, { "ε", "e" }, { "φ", "f" }, { "€", "E" },
    { "█", "#" }, { "▉", "#" }, { "▊", "#" }, { "▇", "#" }, { "▆", "=" }, { "▅", "=" }, { "▄", "=" },
    { "▃", "-" }, { "▂", "_" }, { "▁", "_" }, { "▀", "\"" }, { "░", "." }, { "▒", ":" }, { "▓", "#" },
    { "▐", " " }, { "▌", " " }, { "▍", " " }, { "▋", " " }, { "▎", " " }, { "▏", " " },
};

/* Latin-1 letters 0xC0..0xFF without their accents */
static const char FOLD[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";

const char *tui_glyph_out(const char *ch)
{
    static char one[2];
    size_t i;
    unsigned cp;

    if ((unsigned char)ch[0] < 0x80 || g_caps.glyphs == TUI_GLYPH_UTF8)
        return ch;
    if (g_caps.glyphs == TUI_GLYPH_CP437) {
        for (i = 0; i < sizeof(CP437_GLYPHS) / sizeof(CP437_GLYPHS[0]); i++)
            if (strcmp(ch, CP437_GLYPHS[i][0]) == 0)
                return CP437_GLYPHS[i][1];
        return ch;
    }
    for (i = 0; i < sizeof(ASCII_GLYPHS) / sizeof(ASCII_GLYPHS[0]); i++)
        if (strcmp(ch, ASCII_GLYPHS[i][0]) == 0)
            return ASCII_GLYPHS[i][1];
    cp = cp_decode(ch, cp_len(ch));
    one[0] = cp >= 0xC0 && cp <= 0xFF ? FOLD[cp - 0xC0] : cp == 0xA0 ? ' ' : '?';
    one[1] = '\0';
    return one;
}

/* Output of one cell: its glyph in the terminal's characters; a wide
 * character that becomes a narrow one is padded to keep the columns */
static const char *cell_out(const tcell *c, int wide, char *buf)
{
    const char *g = tui_glyph_out(c->ch);

    if (wide && g_caps.glyphs != TUI_GLYPH_UTF8 && g != c->ch) {
        snprintf(buf, 8, "%s ", g);
        return buf;
    }
    return g;
}

/* ---- styles ---- */

/* Colour of the 256 palette -> one of the 16 of the console (backgrounds only
 * 0..7). The interface colours have a hand-picked mapping, so that they stay
 * distinguishable; the others go to the nearest one. */
static int color16(int c, int bg)
{
    static const short FG[][2] = {
        { 16, 0 }, { 231, 15 }, { 255, 15 }, { 252, 7 }, { 250, 7 }, { 151, 15 },
        { 244, 8 }, { 240, 8 }, { 239, 8 }, { 75, 12 }, { 114, 10 },
    };
    static const short BG[][2] = {
        { 22, 2 }, { 25, 4 }, { 28, 2 }, { 30, 6 }, { 97, 5 }, { 114, 6 }, { 75, 4 },
        { 160, 1 }, { 178, 3 }, { 221, 3 }, { 120, 2 }, { 203, 1 }, { 117, 6 }, { 177, 5 },
        { 233, 0 }, { 234, 0 }, { 235, 0 }, { 236, 0 }, { 237, 0 }, { 238, 7 }, { 250, 7 },
    };
    static const unsigned char VGA[16][3] = {
        {0,0,0}, {170,0,0}, {0,170,0}, {170,85,0}, {0,0,170}, {170,0,170}, {0,170,170}, {170,170,170},
        {85,85,85}, {255,85,85}, {85,255,85}, {255,255,85}, {85,85,255}, {255,85,255}, {85,255,255}, {255,255,255},
    };
    int r, g, b, i, best = 0, nmax = bg ? 8 : 16;
    long bestd = -1;

    for (i = 0; i < (bg ? (int)(sizeof(BG) / sizeof(BG[0])) : (int)(sizeof(FG) / sizeof(FG[0]))); i++)
        if ((bg ? BG[i][0] : FG[i][0]) == c)
            return bg ? BG[i][1] : FG[i][1];
    if (c < 16)
        return bg ? c & 7 : c;
    if (c < 232) {
        static const int lv[6] = { 0, 95, 135, 175, 215, 255 };
        r = lv[(c - 16) / 36];
        g = lv[(c - 16) / 6 % 6];
        b = lv[(c - 16) % 6];
    } else {
        r = g = b = 8 + 10 * (c - 232);
    }
    for (i = 0; i < nmax; i++) {
        long d = (long)(r - VGA[i][0]) * (r - VGA[i][0]) + (long)(g - VGA[i][1]) * (g - VGA[i][1]) +
                 (long)(b - VGA[i][2]) * (b - VGA[i][2]);
        if (bestd < 0 || d < bestd) {
            bestd = d;
            best = i;
        }
    }
    return best;
}

/* Without colours a highlighted background (selection, chips, active tabs)
 * becomes reverse video; the dark ones of bars and panels disappear. */
static int mono_highlight(short bg)
{
    return bg >= 0 && bg != 0 && bg != 16 && !(bg >= 232 && bg <= 236);
}

static int mono_faint(short fg)
{
    return fg >= 232 && fg <= 246;
}

/* SGR sequence that sets style s in colour depth `color` */
static size_t sgr(tstyle s, int color, char *b, size_t size)
{
    size_t n = (size_t)snprintf(b, size, "\033[0");

#define ADD(...) (n += (size_t)snprintf(b + n, size > n ? size - n : 0, __VA_ARGS__))
    if (color == TUI_COLOR_NONE) {
        int hl = mono_highlight(s.bg);
        if (s.attr & TA_BOLD)                                 ADD(";1");
        if (((s.attr & TA_DIM) || mono_faint(s.fg)) && !hl)   ADD(";2");
        if (s.attr & TA_ITALIC)                               ADD(";3");
        if (s.attr & TA_UNDER)                                ADD(";4");
        if (hl != !!(s.attr & TA_REVERSE))                    ADD(";7");
    } else if (color == TUI_COLOR_16) {
        int fg = s.fg >= 0 ? color16(s.fg, 0) : -1;
        int bg = s.bg >= 0 ? color16(s.bg, 1) : -1;

        /* text hard to read on its background: black on light ones, white on dark ones */
        if (bg >= 0 && fg >= 0) {
            int light = bg == 2 || bg == 3 || bg == 6 || bg == 7;
            if (fg == bg || (bg == 7 && fg == 15))
                fg = light ? 0 : 15;
            else if (!light && fg == 0)
                fg = 15;
        }
        if (s.attr & TA_BOLD)    ADD(";1");
        if (s.attr & TA_REVERSE) ADD(";7");
        if (fg >= 0)             ADD(";%d", fg < 8 ? 30 + fg : 90 + fg - 8);
        if (bg >= 0)             ADD(";%d", 40 + bg);
    } else {
        if (s.attr & TA_BOLD)    ADD(";1");
        if (s.attr & TA_DIM)     ADD(";2");
        if (s.attr & TA_ITALIC)  ADD(";3");
        if (s.attr & TA_UNDER)   ADD(";4");
        if (s.attr & TA_REVERSE) ADD(";7");
        if (s.fg >= 0)           ADD(";38;5;%d", s.fg);
        if (s.bg >= 0)           ADD(";48;5;%d", s.bg);
    }
    ADD("m");
#undef ADD
    return n < size ? n : size - 1;
}

static void emit_style(tstyle s)
{
    char b[80];

    out_add(b, sgr(s, g_caps.color, b, sizeof(b)));
}

void tui_frame_end(void)
{
    tstyle cur = TS(-2, -2, 255);
    int x, y, cx = -1, cy = -1, any = 0;
    char b[32], pad[8];

    if (g_mode != MODE_SCREEN && g_mode != MODE_VIRTUAL)
        return;

    for (y = 0; y < g_bh; y++) {
        for (x = 0; x < g_bw; x++) {
            tcell *c = &g_cur[y * g_bw + x];
            tcell *p = &g_prev[y * g_bw + x];
            int wide;

            if (!g_full_redraw && style_eq(c->st, p->st) && strcmp(c->ch, p->ch) == 0)
                continue;
            if (c->ch[0] == '\0') {         /* right half of a wide character: sent with it */
                *p = *c;
                continue;
            }
            if (!any) {
                out_str("\033[?2026h");          /* synchronized update */
                any = 1;
            }
            if (y != cy || x != cx) {
                snprintf(b, sizeof(b), "\033[%d;%dH", g_y0 + y + 1, g_x0 + x + 1);
                out_str(b);
            }
            if (!style_eq(c->st, cur)) {
                emit_style(c->st);
                cur = c->st;
            }
            wide = x + 1 < g_bw && c[1].ch[0] == '\0';
            out_str(cell_out(c, wide, pad));
            *p = *c;
            cx = x + 1 + wide;
            cy = y;
        }
    }
    if (any) {
        out_str("\033[0m\033[?2026l");
        out_flush();
    }
    g_full_redraw = 0;
}

/* ------------------------------------------------------------------ */
/* Off-screen rendering                                               */
/* ------------------------------------------------------------------ */

int tui_init_virtual(int w, int h)
{
    tui_get_caps();
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w > 1000) w = 1000;
    if (h > 500) h = 500;
    g_mode = MODE_VIRTUAL;
    g_pane = PANE_NONE;
    g_x0 = g_y0 = 0;
    g_bw = g_w = w;
    g_bh = g_h = h;
    g_t0 = rdt_now_ms();
    if (!alloc_buffers())
        return 0;
    g_full_redraw = 1;
    return 1;
}

int tui_row_text(int y, char *out, size_t n)
{
    size_t k = 0;
    int x;
    char pad[8];

    if (!n)
        return 0;
    out[0] = '\0';
    if (!g_cur || y < 0 || y >= g_h)
        return 0;
    for (x = 0; x < g_w; x++) {
        const tcell *c = &g_cur[y * g_bw + x];
        const char *g;
        size_t l;

        if (c->ch[0] == '\0')
            continue;
        g = cell_out(c, x + 1 < g_w && c[1].ch[0] == '\0', pad);
        l = strlen(g);
        if (k + l + 1 > n)
            break;
        memcpy(out + k, g, l);
        k += l;
    }
    out[k] = '\0';
    return (int)k;
}

int tui_row_ansi(int y, char *out, size_t n)
{
    size_t k = 0;
    int x;
    tstyle cur = TS(-2, -2, 255);
    char b[80], pad[8];

    if (!n)
        return 0;
    out[0] = '\0';
    if (!g_cur || y < 0 || y >= g_h)
        return 0;
    for (x = 0; x < g_w; x++) {
        const tcell *c = &g_cur[y * g_bw + x];
        const char *g;
        size_t l, sl = 0;

        if (c->ch[0] == '\0')
            continue;
        if (!style_eq(c->st, cur)) {
            sl = sgr(c->st, g_caps.color, b, sizeof(b));
            cur = c->st;
        }
        g = cell_out(c, x + 1 < g_w && c[1].ch[0] == '\0', pad);
        l = strlen(g);
        if (k + sl + l + 5 > n)
            break;
        memcpy(out + k, b, sl);
        k += sl;
        memcpy(out + k, g, l);
        k += l;
    }
    if (k + 5 <= n) {
        memcpy(out + k, "\033[0m", 4);
        k += 4;
    }
    out[k] = '\0';
    return (int)k;
}

const char *tui_cell(int x, int y, tstyle *st)
{
    static char pad[8];
    const tcell *c;

    if (!g_cur || x < 0 || y < 0 || x >= g_w || y >= g_h)
        return NULL;
    c = &g_cur[y * g_bw + x];
    if (st)
        *st = c->st;
    if (c->ch[0] == '\0')
        return "";
    return cell_out(c, x + 1 < g_w && c[1].ch[0] == '\0', pad);
}

const char *tui_virtual_output(size_t *len)
{
    if (len)
        *len = g_out_len;
    return g_out ? g_out : "";
}


static void box_note(int x, int y, int w, int h)
{
    if (g_nbox < MAX_BOXES) {
        g_box[g_nbox].x = x;
        g_box[g_nbox].y = y;
        g_box[g_nbox].w = w;
        g_box[g_nbox].h = h;
        g_nbox++;
    }
}

static int is_side_glyph(const char *g)
{
    static const char *const ok[] = { "│", "┃", "║", "|", "#", ":", "├", "┤", "█", "▐", "▌", "╎", "╏" };
    size_t i;

    for (i = 0; i < sizeof(ok) / sizeof(ok[0]); i++)
        if (strcmp(g, ok[i]) == 0)
            return 1;
    return 0;
}

int tui_check_frame(char *report, size_t n)
{
    int i, j, row, side, bad = 0;
    size_t k = 0;

    if (n)
        report[0] = '\0';
    if (!g_cur)
        return 0;
    for (i = 0; i < g_nbox; i++) {
        const boxrec *b = &g_box[i];

        for (row = b->y + 1; row < b->y + b->h - 1; row++)
            for (side = 0; side < 2; side++) {
                int x = side ? b->x + b->w - 1 : b->x, covered = 0;
                const char *g;

                if (x < 0 || x >= g_w || row < 0 || row >= g_h)
                    continue;
                for (j = i + 1; j < g_nbox && !covered; j++)
                    covered = x >= g_box[j].x && x < g_box[j].x + g_box[j].w && row >= g_box[j].y &&
                              row < g_box[j].y + g_box[j].h;
                if (covered)
                    continue;
                g = g_cur[row * g_bw + x].ch;
                if (is_side_glyph(g))
                    continue;
                if (bad < 4 && k < n)
                    k += (size_t)snprintf(report + k, n - k, "%sbox %dx%d at %d,%d: '%s' over its %s border at %d,%d",
                                          bad ? "; " : "", b->w, b->h, b->x, b->y, g[0] ? g : "(wide)",
                                          side ? "right" : "left", x, row);
                if (k >= n && n)
                    k = n - 1;
                bad++;
            }
    }
    return bad;
}

/* ------------------------------------------------------------------ */
/* Text with markup                                                   */
/* ------------------------------------------------------------------ */

static tstyle markup_style(char code, tstyle cur, tstyle base)
{
    switch (code) {
    case '0': return base;
    case 'b': cur.attr |= TA_BOLD;  break;
    case 'u': cur.attr |= TA_UNDER; break;
    case 'm': cur.fg = C_DIM;   break;
    case 'z': cur.fg = C_FAINT; break;
    case 'w': cur.fg = C_TEXT;  break;
    case 'd': cur.fg = C_DATA;  break;
    case 'a': cur.fg = C_ACK;   break;
    case 'f': cur.fg = C_FIN;   break;
    case 'g': cur.fg = C_OK;    break;
    case 'r': cur.fg = C_ERR;   break;
    case 'y': cur.fg = C_WARN;  break;
    case 't': cur.fg = C_TIME;  break;
    case 'c': cur.fg = C_CHAN;  break;
    case 'i': cur.fg = C_INFO;  break;
    case 'D': cur = TS(231, C_DATA_BG, TA_BOLD); break;
    case 'A': cur = TS(231, C_ACK_BG, TA_BOLD);  break;
    case 'F': cur = TS(231, C_FIN_BG, TA_BOLD);  break;
    case 'R': cur = TS(231, C_ERR_BG, TA_BOLD);  break;
    case 'Y': cur = TS(16, C_WARN_BG, TA_BOLD);  break;
    case 'G': cur = TS(16, C_OK, TA_BOLD);       break;
    case 'I': cur = TS(16, C_INFO, TA_BOLD);     break;
    case 'O': cur = TS(C_DIM, 237, 0);           break;
    case 'K': cur = TS(16, 250, TA_BOLD);        break;
    default: break;
    }
    return cur;
}

int tui_text_width(const char *s)
{
    int w = 0;

    while (*s) {
        int n;
        if (*s == '\001') {
            if (!s[1])
                break;
            s += 2;
            continue;
        }
        n = cp_len(s);
        w += glyph_w(s, n);
        s += n;
    }
    return w;
}

/* Draws text with markup on one line; if it exceeds maxw it is cut with "…".
 * A negative maxw means there is no room: nothing is drawn. */
static int draw_markup(int x, int y, int maxw, tstyle base, const char *s)
{
    int total, cut, limit, col = 0;
    tstyle cur = base;

    if (maxw <= 0)
        return 0;
    total = tui_text_width(s);
    cut = total > maxw;
    limit = cut ? maxw - 1 : total;
    while (*s) {
        int n, w;
        if (*s == '\001') {
            if (!s[1])
                break;
            cur = markup_style(s[1], cur, base);
            s += 2;
            continue;
        }
        n = cp_len(s);
        w = glyph_w(s, n);
        if (col + w > limit)
            break;
        if (w > 0)
            set_cell(x + col, y, s, n, cur);
        s += n;
        col += w;
    }
    if (cut) {
        set_cell(x + col, y, "…", 3, cur);
        col++;
    }
    return col;
}

/* Width of the word that starts at s (up to the next space or newline) */
static int word_width(const char *s)
{
    int w = 0;

    while (*s && *s != ' ' && *s != '\n') {
        int n;
        if (*s == '\001') {
            if (!s[1])
                break;
            s += 2;
            continue;
        }
        n = cp_len(s);
        w += glyph_w(s, n);
        s += n;
    }
    return w;
}

/* Text with markup that wraps on words; returns the rows used */
static int draw_wrapped(int x, int y, int w, tstyle base, const char *s, int draw, int maxh)
{
    tstyle cur = base;
    int line = 0, col = 0;

    if (w <= 0)
        return 1;
    while (*s) {
        int n, cw;
        if (*s == '\001') {
            if (!s[1])
                break;
            cur = markup_style(s[1], cur, base);
            s += 2;
            continue;
        }
        if (*s == '\n') {
            line++;
            col = 0;
            s++;
            continue;
        }
        if (*s == ' ' && col > 0) {
            int ww = word_width(s + 1);
            if (col + 1 + ww > w && ww <= w) {
                line++;
                col = 0;
                s++;
                continue;
            }
        }
        n = cp_len(s);
        cw = glyph_w(s, n);
        if (col + cw > w && col > 0) {
            line++;
            col = 0;
            if (*s == ' ') {
                s++;
                continue;
            }
        }
        if (draw && line < maxh && cw > 0)
            set_cell(x + col, y + line, s, n, cur);
        s += n;
        col += cw;
    }
    return line + 1;
}

int tui_print_wrapped(int x, int y, int w, int maxh, tstyle base, const char *text)
{
    return draw_wrapped(x, y, w, base, text, maxh > 0, maxh > 0 ? maxh : 0);
}

void tui_put(int x, int y, tstyle st, const char *s)
{
    while (*s) {
        int n = cp_len(s), w = glyph_w(s, n);
        if (w > 0)
            set_cell(x, y, s, n, st);
        x += w;
        s += n;
    }
}

int tui_print(int x, int y, int maxw, tstyle base, const char *fmt, ...)
{
    char buf[2048];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return draw_markup(x, y, maxw, base, buf);
}

int tui_print_center(int x, int y, int w, tstyle base, const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    int tw;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    tw = tui_text_width(buf);
    if (tw < w)
        x += (w - tw) / 2;
    return draw_markup(x, y, w, base, buf);
}

int tui_print_right(int x, int y, int w, tstyle base, const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    int tw;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    tw = tui_text_width(buf);
    if (tw < w)
        x += w - tw;
    return draw_markup(x, y, w, base, buf);
}

/* ------------------------------------------------------------------ */
/* Plain output with markup                                           */
/* ------------------------------------------------------------------ */

size_t tui_markup_ansi(const char *s, char *out, size_t n, int color)
{
    tstyle base = TS(C_DEFAULT, C_DEFAULT, 0), cur = base, sent = base;
    size_t k = 0;
    int styled = 0;

    if (!n)
        return 0;
    tui_get_caps();
    while (*s) {
        const char *g;
        char cb[8];
        int len;

        if (*s == '\001') {
            if (!s[1])
                break;
            cur = markup_style(s[1], cur, base);
            s += 2;
            continue;
        }
        len = cp_len(s);
        if ((unsigned char)*s < 0x20 && *s != '\n' && *s != '\t') {
            s++;                                 /* control characters are dropped */
            continue;
        }
        if (len == 1 && (unsigned char)*s >= 0x80) {
            s++;                                 /* not UTF-8 */
            continue;
        }
        if (*s == 0x7F || (len == 2 && (unsigned char)s[0] == 0xC2 && (unsigned char)s[1] < 0xA0)) {
            s += len;                            /* DEL and C1 controls */
            continue;
        }
        if (color != TUI_COLOR_NONE && !style_eq(cur, sent) && *s != '\n') {
            char b[80];
            size_t l = style_eq(cur, base) ? (size_t)snprintf(b, sizeof(b), "\033[0m") : sgr(cur, color, b, sizeof(b));
            if (k + l + 1 >= n)
                break;
            memcpy(out + k, b, l);
            k += l;
            sent = cur;
            styled = !style_eq(cur, base);
        }
        memcpy(cb, s, (size_t)len);
        cb[len] = '\0';
        g = tui_glyph_out(cb);
        if (k + strlen(g) + 5 >= n)
            break;
        memcpy(out + k, g, strlen(g));
        k += strlen(g);
        s += len;
    }
    if (styled && k + 5 <= n) {
        memcpy(out + k, "\033[0m", 4);
        k += 4;
    }
    out[k] = '\0';
    return k;
}

int tui_fprintf(FILE *f, const char *fmt, ...)
{
    char small[2048], *buf = small, *out;
    va_list ap;
    int len;
    size_t on;

    va_start(ap, fmt);
    len = vsnprintf(small, sizeof(small), fmt, ap);
    va_end(ap);
    if (len < 0)
        return -1;
    if ((size_t)len >= sizeof(small)) {
        buf = malloc((size_t)len + 1);
        if (!buf)
            return -1;
        va_start(ap, fmt);
        vsnprintf(buf, (size_t)len + 1, fmt, ap);
        va_end(ap);
    }
    {
        const char *q;
        size_t codes = 0;
        for (q = buf; *q; q++)
            codes += *q == '\001';
        on = (size_t)len + codes * 48 + 256;
    }
    out = malloc(on);
    if (out) {
        tui_markup_ansi(buf, out, on, tui_stream_color(f));
        fputs(out, f);
        free(out);
    }
    if (buf != small)
        free(buf);
    return len;
}

/* ------------------------------------------------------------------ */
/* Drawing primitives                                                 */
/* ------------------------------------------------------------------ */

void tui_fill(int x, int y, int w, int h, tstyle st)
{
    int i, j;

    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++)
            set_cell(x + i, y + j, " ", 1, st);
}

void tui_hline(int x, int y, int w, tstyle st, const char *glyph)
{
    int n = cp_len(glyph), i;

    for (i = 0; i < w; i++)
        set_cell(x + i, y, glyph, n, st);
}

void tui_vline(int x, int y, int h, tstyle st, const char *glyph)
{
    int n = cp_len(glyph), i;

    for (i = 0; i < h; i++)
        set_cell(x, y + i, glyph, n, st);
}

void tui_box(int x, int y, int w, int h, tstyle border, const char *title)
{
    if (w < 2 || h < 2)
        return;
    box_note(x, y, w, h);
    tui_put(x, y, border, "╭");
    tui_hline(x + 1, y, w - 2, border, "─");
    tui_put(x + w - 1, y, border, "╮");
    tui_vline(x, y + 1, h - 2, border, "│");
    tui_vline(x + w - 1, y + 1, h - 2, border, "│");
    tui_put(x, y + h - 1, border, "╰");
    tui_hline(x + 1, y + h - 1, w - 2, border, "─");
    tui_put(x + w - 1, y + h - 1, border, "╯");
    if (title && *title)
        tui_print(x + 2, y, w - 4, TS(C_TEXT, C_DEFAULT, TA_BOLD), " %s ", title);
}

void tui_bar(int x, int y, int w, double frac, short color)
{
    static const char *eighths[] = { "", "▏", "▎", "▍", "▌", "▋", "▊", "▉" };
    double cells;
    int i, full, part, plain = g_caps.color != TUI_COLOR_256;

    if (w <= 0)
        return;
    if (!(frac >= 0.0))
        frac = 0.0;                     /* also NaN */
    if (frac > 1.0) frac = 1.0;
    cells = frac * w;
    full  = (int)cells;
    part  = (int)((cells - full) * 8.0);
    for (i = 0; i < w; i++) {
        if (i < full)
            set_cell(x + i, y, "█", 3, TS(color, C_PANEL, 0));
        else if (i == full && part > 0 && g_caps.glyphs != TUI_GLYPH_ASCII)
            set_cell(x + i, y, eighths[part], 3, TS(color, C_PANEL, 0));
        else if (i == full && part >= 4)
            set_cell(x + i, y, "=", 1, TS(color, C_PANEL, 0));
        else if (plain || g_caps.glyphs == TUI_GLYPH_ASCII)
            set_cell(x + i, y, "░", 3, TS(C_FAINT, C_PANEL, 0));   /* there is no grey background */
        else
            set_cell(x + i, y, " ", 1, TS(C_DEFAULT, C_PANEL, 0));
    }
}

void tui_pill(int x, int y, int w, const char *text, int active, short active_bg)
{
    short  bg    = active ? active_bg : C_PANEL;
    tstyle inner = active ? TS(16, bg, TA_BOLD) : TS(C_DIM, bg, 0);

    if (w < 3)
        return;
    tui_put(x, y, TS(bg, C_DEFAULT, 0), "▐");
    tui_fill(x + 1, y, w - 2, 1, inner);
    tui_print_center(x + 1, y, w - 2, inner, "%s", text);
    tui_put(x + w - 1, y, TS(bg, C_DEFAULT, 0), "▌");
}

void tui_clip_push(int x, int y, int w, int h)
{
    cliprec r;

    r.x0 = x;
    r.y0 = y;
    r.x1 = x + (w > 0 ? w : 0);
    r.y1 = y + (h > 0 ? h : 0);
    if (g_nclip) {
        const cliprec *o = &g_clip[g_nclip];
        if (r.x0 < o->x0) r.x0 = o->x0;
        if (r.y0 < o->y0) r.y0 = o->y0;
        if (r.x1 > o->x1) r.x1 = o->x1;
        if (r.y1 > o->y1) r.y1 = o->y1;
    }
    if (g_nclip < MAX_CLIP)
        g_nclip++;
    g_clip[g_nclip] = r;
}

void tui_clip_pop(void)
{
    if (g_nclip > 0)
        g_nclip--;
}

void tui_shadow(int x, int y, int w, int h)
{
    int i;

    if (g_caps.color != TUI_COLOR_256 || !g_cur)
        return;
    for (i = 0; i < h; i++)                 /* right edge, two columns: cells are tall */
        if (y + 1 + i >= 0 && y + 1 + i < g_h) {
            int k;
            for (k = 0; k < 2; k++)
                if (x + w + k >= 0 && x + w + k < g_w) {
                    tcell *c = &g_cur[(y + 1 + i) * g_bw + x + w + k];
                    c->st = TS(C_FAINT, C_SHADOW, 0);
                }
        }
    for (i = 2; i < w + 2; i++)
        if (y + h >= 0 && y + h < g_h && x + i >= 0 && x + i < g_w) {
            tcell *c = &g_cur[(y + h) * g_bw + x + i];
            c->st = TS(C_FAINT, C_SHADOW, 0);
        }
}

void tui_dim(int x, int y, int w, int h)
{
    int i, k;

    if (!g_cur)
        return;
    for (i = y < 0 ? 0 : y; i < y + h && i < g_h; i++)
        for (k = x < 0 ? 0 : x; k < x + w && k < g_w; k++) {
            tcell *c = &g_cur[i * g_bw + k];
            /* everything recedes: text faint, panels darker, no bold */
            c->st.fg = C_FAINT;
            if (c->st.bg != C_DEFAULT)
                c->st.bg = C_SHADOW;
            c->st.attr &= (unsigned char)~(TA_BOLD | TA_REVERSE);
        }
}

void tui_scrollbar(int x, int y, int h, int total, int first, int visible)
{
    int size, pos, maxfirst, i;
    int ascii = g_caps.glyphs == TUI_GLYPH_ASCII;

    if (h <= 0 || visible <= 0 || total <= visible)
        return;
    size = (int)((long)h * visible / total);
    if (size < 1)
        size = 1;
    if (size > h)
        size = h;
    maxfirst = total - visible;
    if (first < 0)
        first = 0;
    if (first > maxfirst)
        first = maxfirst;
    pos = (int)(((long)(h - size) * first * 2 + maxfirst) / (2L * maxfirst));
    for (i = 0; i < h; i++) {
        int on = i >= pos && i < pos + size;
        tui_put(x, y + i, on ? TS(C_DIM, C_DEFAULT, TA_BOLD) : TS(C_FAINT, C_DEFAULT, 0),
                on ? (ascii ? "#" : "┃") : (ascii ? ":" : "│"));
    }
}

void tui_accent(int x, int y, short color, short bg)
{
    tui_put(x, y, TS(color, bg, TA_BOLD), g_caps.glyphs == TUI_GLYPH_ASCII ? ">" : "▌");
}

int tui_keyhints(int x, int y, int w, tstyle base, const tui_keyhint *k, int n)
{
    int col = 0, i;

    for (i = 0; i < n; i++) {
        int kw = tui_text_width(k[i].key) + 2, lw = tui_text_width(k[i].label);
        int need = kw + (lw ? 1 + lw : 0);

        if (col + need > w)
            break;
        tui_print(x + col, y, kw, TS(16, 250, TA_BOLD), " %s ", k[i].key);
        if (lw)
            tui_print(x + col + kw + 1, y, lw, base, "%s", k[i].label);
        if (k[i].code)
            tui_region(x + col, y, need, 1, TUI_REGION_KEY + k[i].code);
        col += need + 2;
    }
    return col > 2 ? col - 2 : 0;
}

void tui_too_small(int minw, int minh)
{
    int bw = g_w < 52 ? g_w : 52, bh = g_pane != PANE_NONE ? 7 : 6, bx = (g_w - bw) / 2, by = (g_h - bh) / 2;

    if (by < 0)
        by = 0;
    if (bw >= 20 && g_h >= bh)
        tui_box(bx, by, bw, bh, TS(C_WARN, C_DEFAULT, 0), NULL);
    else
        bx = 0, bw = g_w, by = g_h / 2 - 2;
    tui_print_center(bx + 1, by + 1, bw - 2, TS(C_WARN, C_DEFAULT, TA_BOLD), "%s", _("Window too small"));
    tui_print_center(bx + 1, by + 3, bw - 2, TS(C_TEXT, C_DEFAULT, 0),
                     _("at least %dx%d characters are needed (now %dx%d)"), minw, minh, g_w, g_h);
    if (g_pane != PANE_NONE)
        tui_print_center(bx + 1, by + 4, bw - 2, TS(C_DIM, C_DEFAULT, 0),
                         _("enlarge the window: %d columns in all (or %d rows)"),
                         2 * minw + 1, 2 * minh + 1);
    else
        tui_print_center(bx + 1, by + 4, bw - 2, TS(C_DIM, C_DEFAULT, 0), "%s",
                         _("enlarge the window or make the font smaller"));
}

/* ------------------------------------------------------------------ */
/* Event log                                                          */
/* ------------------------------------------------------------------ */

#define LOG_MAX 300
#define LOG_LEN 400

typedef struct {
    long long t;
    int       rule;                 /* 1 = separator line */
    char      text[LOG_LEN];
} log_entry;

static log_entry g_log[LOG_MAX];
static int       g_log_count, g_log_next;

static void fmt_time(long long ms, char *b, size_t n)
{
    snprintf(b, n, "%02lld:%02lld.%lld", ms / 60000, ms / 1000 % 60, ms / 100 % 10);
}

static void print_plain(const log_entry *e)
{
    char t[32];
    const char *s;

    fmt_time(e->t, t, sizeof(t));
    printf(e->rule ? "[%s] ---- " : "[%s] ", t);
    for (s = e->text; *s; s++) {
        if (*s == '\001') {
            if (!s[1])
                break;
            s++;
            continue;
        }
        putchar(*s);
    }
    printf(e->rule ? " ----\n" : "\n");
    fflush(stdout);
}

static void log_store(int rule, const char *fmt, va_list ap)
{
    log_entry *e = &g_log[g_log_next];

    e->t = tui_elapsed_ms();
    e->rule = rule;
    vsnprintf(e->text, sizeof(e->text), fmt, ap);
    g_log_next = (g_log_next + 1) % LOG_MAX;
    if (g_log_count < LOG_MAX)
        g_log_count++;
    if (g_mode != MODE_SCREEN && g_mode != MODE_VIRTUAL)
        print_plain(e);
}

void tui_log(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    log_store(0, fmt, ap);
    va_end(ap);
}

void tui_log_rule(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    log_store(1, fmt, ap);
    va_end(ap);
}

void tui_draw_log(int x, int y, int w, int h, const char *title)
{
    const int tw = 9;               /* "mm:ss.d  " */
    int ix = x + 2, iw = w - 4;
    int top = y + 1, row = y + h - 2;
    int k;

    tui_box(x, y, w, h, TS(C_BORDER, C_DEFAULT, 0), title);
    if (iw <= tw + 4)
        return;

    /* from the newest (at the bottom) upwards */
    for (k = 0; k < g_log_count && row >= top; k++) {
        const log_entry *e = &g_log[(g_log_next - 1 - k + LOG_MAX) % LOG_MAX];
        tstyle base = TS(C_TEXT, C_DEFAULT, 0);
        char t[32];
        int lines, start;

        if (e->rule) {
            tui_hline(ix, row, iw, TS(C_FAINT, C_DEFAULT, 0), "─");
            tui_print_center(ix, row, iw, TS(C_DIM, C_DEFAULT, 0), " %s ", e->text);
            row--;
            continue;
        }
        lines = draw_wrapped(ix + tw, 0, iw - tw, base, e->text, 0, 0);
        start = row - lines + 1;
        if (start < top)
            break;
        fmt_time(e->t, t, sizeof(t));
        tui_put(ix, start, TS(C_FAINT, C_DEFAULT, 0), t);
        draw_wrapped(ix + tw, start, iw - tw, base, e->text, 1, 1 << 20);
        row = start - 1;
    }
}

/* ------------------------------------------------------------------ */
/* RDT widgets                                                        */
/* ------------------------------------------------------------------ */

/* Non-ASCII characters allowed: one-column alphabets only (accents etc.) */
static int narrow_cp(unsigned cp)
{
    return (cp >= 0xA0 && cp <= 0x24F && cp != 0xAD) ||
           (cp >= 0x370 && cp <= 0x52F) ||
           (cp >= 0x2010 && cp <= 0x2027) ||
           cp == 0x20AC;
}

int tui_payload(const uint8_t *d, size_t len, char *out, size_t outsz, int maxcols)
{
    size_t i = 0, o = 0, last = 0;
    int cols = 0;

    if (outsz < 8) {
        if (outsz)
            out[0] = '\0';
        return 0;
    }
    while (i < len && cols < maxcols) {
        unsigned c = d[i];
        char tmp[5];
        size_t n = 0, adv = 1;
        const char *rep = NULL;

        if (c >= 0x20 && c < 0x7F) {
            tmp[0] = (char)c;
            n = 1;
        } else if (c == '\n') {
            rep = "↵";
        } else if (c == '\t') {
            tmp[0] = ' ';
            n = 1;
        } else if (c >= 0xC0) {
            size_t need = (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
            unsigned cp = need == 2 ? (c & 0x1F) : need == 3 ? (c & 0x0F) : (c & 0x07);
            int ok = need > 0 && i + need <= len;
            size_t k;
            for (k = 1; ok && k < need; k++) {
                if ((d[i + k] & 0xC0) != 0x80)
                    ok = 0;
                else
                    cp = cp << 6 | (d[i + k] & 0x3F);
            }
            if (ok && narrow_cp(cp)) {
                memcpy(tmp, d + i, need);
                n = adv = need;
            } else {
                rep = "·";
            }
        } else {
            rep = "·";                  /* control byte or invalid UTF-8 */
        }
        if (rep) {
            n = strlen(rep);
            memcpy(tmp, rep, n);
        }
        if (o + n + 4 > outsz)
            break;
        last = o;
        memcpy(out + o, tmp, n);
        o += n;
        i += adv;
        cols++;
    }
    if (i < len && cols > 0) {          /* truncated: the last character becomes "…" */
        o = last;
        memcpy(out + o, "…", 3);
        o += 3;
    }
    out[o] = '\0';
    return cols;
}

const char *tui_pkt_name(const rdt_packet *p, char *buf, size_t n)
{
    char pay[96];

    switch (p->type) {
    case PKT_DATA:
        tui_payload(p->data, p->len, pay, sizeof(pay), 16);
        snprintf(buf, n, T_DATA T_BOLD "DATA %u" T_RESET " " T_DIM "«" T_RESET "%s" T_DIM "»" T_RESET,
                 (unsigned)p->seq, pay);
        break;
    case PKT_ACK:
        snprintf(buf, n, T_ACK T_BOLD "ACK %u" T_RESET, (unsigned)p->seq);
        break;
    case PKT_FIN:
        snprintf(buf, n, T_FIN T_BOLD "FIN %u" T_RESET, (unsigned)p->seq);
        break;
    default:
        snprintf(buf, n, T_WARN T_BOLD "??? %u" T_RESET, (unsigned)p->seq);
        break;
    }
    return buf;
}

void tui_log_fate(const ch_flight *f)
{
    char d[256], bit[96];

    tui_pkt_name(&f->pkt, d, sizeof(d));
    if (f->fate == FATE_LOST) {
        tui_log(T_CHAN "✗ %s" T_RESET ": %s %s", _("channel"), d, _("lost along the way"));
    } else if (f->fate == FATE_CORRUPT) {
        snprintf(bit, sizeof(bit), _("(bit %d of %d flipped)"), f->flipped_bit,
                 (RDT_HEADER_SIZE + f->pkt.len) * 8);
        tui_log(T_CHAN "↯ %s" T_RESET ": %s %s " T_DIM "%s", _("channel"), d, _("corrupted"), bit);
    }
}

void tui_text_append(tui_textbuf *t, const uint8_t *data, size_t len, int seg)
{
    size_t outsz = len * 4 + 8;
    char *buf = malloc(outsz);
    const char *s;

    if (!buf)
        return;
    tui_payload(data, len, buf, outsz, (int)len + 1);
    for (s = buf; *s; ) {
        int n = cp_len(s);
        if (t->n == t->cap) {
            int cap = t->cap ? t->cap * 2 : 256;
            tui_glyph *g = realloc(t->g, (size_t)cap * sizeof(*g));
            if (!g)
                break;
            t->g = g;
            t->cap = cap;
        }
        memcpy(t->g[t->n].ch, s, (size_t)n);
        t->g[t->n].ch[n] = '\0';
        t->g[t->n].seg = seg;
        t->n++;
        s += n;
    }
    free(buf);
}

void tui_text_clear(tui_textbuf *t)
{
    t->n = 0;
}

static int is_space(const tui_glyph *g)
{
    return g->ch[0] == ' ' && g->ch[1] == '\0';
}

/* Lays out the characters from start onwards wrapping on words.
 * Returns 1 if the focus character falls within the h rows. */
static int text_layout(int x, int y, int w, int h, const tui_textbuf *t, int start, int focus,
                       tui_seg_style style, const void *ctx, int draw)
{
    int i, col = 0, row = 0, seen = 0;

    for (i = start; i < t->n && row < h; i++) {
        const tui_glyph *g = &t->g[i];

        if (is_space(g) && i > start) {
            int j, ww = 0;
            if (col == 0)
                continue;                   /* no spaces at the start of a line */
            for (j = i + 1; j < t->n && !is_space(&t->g[j]); j++)
                ww++;
            if (col + 1 + ww > w && ww <= w) {
                col = 0;
                row++;
                continue;
            }
        }
        if (col >= w) {
            col = 0;
            if (++row >= h)
                break;
        }
        if (draw) {
            if (i == start && start > 0)
                tui_put(x + col, y + row, TS(C_DIM, C_DEFAULT, 0), "…");
            else
                tui_put(x + col, y + row, style(g->seg, ctx), g->ch);
        }
        if (i == focus)
            seen = 1;
        col++;
    }
    return seen;
}

void tui_draw_text(int x, int y, int w, int h, const tui_textbuf *t, int focus,
                   tui_seg_style style, const void *ctx)
{
    int cap = w * h, start = 0, step = w / 2 > 0 ? w / 2 : 1;

    if (w <= 0 || h <= 0)
        return;
    if (t->n > cap) {
        start = focus - cap / 3;
        if (start > t->n - cap)
            start = t->n - cap;
        if (start < 0)
            start = 0;
    }
    /* wrapping on words fits fewer characters: scroll until the character
     * to keep in view enters the box */
    while (start < focus && !text_layout(x, y, w, h, t, start, focus, style, ctx, 0))
        start += step;
    if (start > focus)
        start = focus;
    text_layout(x, y, w, h, t, start, focus, style, ctx, 1);
}

void tui_draw_header(int y, int w, const char *protocol, rdt_role role,
                     const char *line1, const char *line2)
{
    int sender = role == ROLE_SENDER;
    short acc = sender ? C_DATA : C_ACK;
    const char *name = sender ? "SENDER" : "RECEIVER";
    int cw = (int)strlen(name) + 4;

    /* window title: in half-screen mode demo.sh chooses it, the console has none */
    if (!g_title_set) {
        char t[128];
        snprintf(t, sizeof(t), "RDT %s - %s", protocol, name);
        tui_set_title(t);
    }
    tui_box(0, y, w, 4, TS(acc, C_DEFAULT, 0), NULL);
    tui_print(2, y, w - cw - 6, TS(C_BRIGHT, C_DEFAULT, TA_BOLD), " ◆ RDT · %s ", protocol);
    tui_print(w - 3 - cw, y, cw, TS(16, acc, TA_BOLD), "  %s  ", name);
    tui_print(2, y + 1, w - 4, TS(C_TEXT, C_DEFAULT, 0), "%s", line1);
    tui_print(2, y + 2, w - 4, TS(C_DIM, C_DEFAULT, 0), "%s", line2);
}

void tui_draw_footer(int y, int w, const char *markup)
{
    tui_fill(0, y, w, 1, TS(C_DIM, C_PANEL, 0));
    tui_print(1, y, w - 2, TS(C_DIM, C_PANEL, 0), "%s", markup);
}

/* ---- channel ---- */

typedef struct {
    char      text[48];
    int       kind;
    long long until;
} flash_t;

static flash_t g_flash[2];

void tui_channel_flash(ch_dir lane, int kind, const char *text)
{
    flash_t *f = &g_flash[lane == TO_SENDER];

    snprintf(f->text, sizeof(f->text), "%s", text);
    f->kind  = kind;
    f->until = rdt_now_ms() + 1100;
}

static tstyle host_border(int self, short acc)
{
    return self ? TS(acc, C_DEFAULT, TA_BOLD) : TS(C_FAINT, C_DEFAULT, 0);
}

static void host_box(int x, int y, int w, const char *name, int self, short acc, const char *note)
{
    tui_box(x, y, w, 5, host_border(self, acc), NULL);
    tui_print_center(x + 1, y + 1, w - 2,
                     self ? TS(acc, C_DEFAULT, TA_BOLD) : TS(C_DIM, C_DEFAULT, TA_BOLD), "%s", name);
    tui_print_center(x + 1, y + 2, w - 2,
                     self ? TS(C_TEXT, C_DEFAULT, 0) : TS(C_FAINT, C_DEFAULT, 0),
                     "%s%s", self ? "◉ " : "", self ? _("this one") : _("remote"));
    if (self && note)
        tui_print_center(x + 1, y + 3, w - 2, TS(C_DIM, C_DEFAULT, 0), "%s", note);
}

static tstyle chip_style(int type)
{
    switch (type) {
    case PKT_DATA: return TS(231, C_DATA_BG, TA_BOLD);
    case PKT_ACK:  return TS(231, C_ACK_BG, TA_BOLD);
    case PKT_FIN:  return TS(231, C_FIN_BG, TA_BOLD);
    default:       return TS(16, C_WARN_BG, TA_BOLD);
    }
}

static void chip_label(const rdt_packet *p, int maxpay, int damaged, char *buf, size_t n)
{
    const char *mark = damaged ? "↯ " : "";
    char pay[96];

    if (p->type == PKT_DATA && maxpay > 0 && p->len > 0) {
        tui_payload(p->data, p->len, pay, sizeof(pay), maxpay);
        snprintf(buf, n, " %sDATA %u │ %s ", mark, (unsigned)p->seq, pay);
    } else {
        snprintf(buf, n, " %s%s %u ", mark, rdt_type_name(p->type), (unsigned)p->seq);
    }
}

/* Label formats of a packet in flight, from the richest to the shortest: with
 * several packets in the same lane the first one that does not overlap is used. */
enum { LBL_FULL, LBL_SHORT, LBL_TINY };

static int flight_lost(const ch_flight *f)
{
    return f->outbound && f->fate == FATE_LOST && f->fate_reported;
}

static void flight_label(const ch_flight *f, int variant, int maxpay, long long now,
                         char *buf, size_t n, tstyle *st)
{
    int damaged = f->outbound && f->fate == FATE_CORRUPT && f->fate_reported;
    const rdt_packet *p = damaged ? &f->damaged : &f->pkt;
    unsigned seq = (unsigned)p->seq;

    if (flight_lost(f)) {
        *st = now - f->fate_time < 700 ? TS(231, C_ERR_BG, TA_BOLD) : TS(C_ERR, C_DEFAULT, TA_BOLD);
        if (variant == LBL_FULL)
            snprintf(buf, n, " ✗ %s %u %s ", rdt_type_name(p->type), seq, _("lost"));
        else if (variant == LBL_SHORT)
            snprintf(buf, n, " ✗ %s %u ", rdt_type_name(p->type), seq);
        else
            snprintf(buf, n, "✗%u ", seq);
        return;
    }
    *st = damaged ? TS(231, C_ERR_BG, TA_BOLD) : chip_style(p->type);
    if (variant == LBL_FULL)
        chip_label(p, maxpay, damaged, buf, n);
    else if (variant == LBL_SHORT)
        snprintf(buf, n, " %s%s %u ", damaged ? "↯ " : "", rdt_type_name(p->type), seq);
    else
        snprintf(buf, n, damaged ? "↯%u " : " %u ", seq);
}

/* Starting column of the label along the lane */
static int flight_pos(const ch_flight *f, int cw, int lx0, int lx1, int L, long long now)
{
    double p = flight_lost(f) ? f->fate_pos : ch_progress(f, now);
    int span = L - cw;

    return f->dir == TO_RECEIVER ? lx0 + (int)(p * span + 0.5)
                                 : lx1 - cw + 1 - (int)(p * span + 0.5);
}

/* First format with which the packets moving on the lane do not touch */
static int lane_variant(const ch_flight *const *order, int n, ch_dir lane, int maxpay,
                        int lx0, int lx1, int L, long long now)
{
    int v;

    for (v = LBL_FULL; v < LBL_TINY; v++) {
        int pos[CH_MAX_FLIGHTS], wid[CH_MAX_FLIGHTS], m = 0, i, j, ok = 1;

        for (i = 0; i < n; i++) {
            char label[160];
            tstyle st;
            int cw;
            if (order[i]->dir != lane || flight_lost(order[i]))
                continue;
            flight_label(order[i], v, maxpay, now, label, sizeof(label), &st);
            cw = tui_text_width(label);
            if (cw > L)
                cw = L;
            pos[m] = flight_pos(order[i], cw, lx0, lx1, L, now);
            wid[m] = cw;
            /* insertion sorted by column */
            for (j = m; j > 0 && pos[j - 1] > pos[j]; j--) {
                int tp = pos[j], tw = wid[j];
                pos[j] = pos[j - 1]; wid[j] = wid[j - 1];
                pos[j - 1] = tp;     wid[j - 1] = tw;
            }
            m++;
        }
        for (i = 0; i + 1 < m && ok; i++)
            if (pos[i] + wid[i] + 1 > pos[i + 1])     /* at least one free column between two */
                ok = 0;
        if (ok)
            return v;
    }
    return LBL_TINY;
}

static int cmp_flight(const void *a, const void *b)
{
    const ch_flight *fa = *(const ch_flight *const *)a;
    const ch_flight *fb = *(const ch_flight *const *)b;

    return (fa->t_start > fb->t_start) - (fa->t_start < fb->t_start);
}

void tui_draw_channel(int x, int y, int w, const channel *ch, rdt_role self,
                      long long now, const char *self_note)
{
    const ch_flight *order[CH_MAX_FLIGHTS];
    int ix = x + 1, iw = w - 2;
    int hb = iw >= 72 ? 12 : 10;                 /* width of the host boxes */
    int lbx = ix + 1, rbx = ix + iw - 1 - hb;
    int lx0 = lbx + hb, lx1 = rbx - 1;           /* columns of the lane */
    int L = lx1 - lx0 + 1;
    int r_top = y + 1, r_data = y + 2, r_mid = y + 3, r_ack = y + 4, r_bot = y + 5;
    int is_s = self == ROLE_SENDER;
    int maxpay = L >= 56 ? 10 : L >= 40 ? 6 : 0;
    int variant[2];
    int i, n = 0, lane;

    tui_box(x, y, w, 7, TS(C_BORDER, C_DEFAULT, 0), _("Unreliable UDP channel (simulated)"));
    host_box(lbx, r_top, hb, "SENDER", is_s, C_DATA, self_note);
    host_box(rbx, r_top, hb, "RECEIVER", !is_s, C_ACK, self_note);
    if (L < 12)
        return;

    /* lanes and arrows */
    tui_hline(lx0, r_data, L, TS(C_FAINT, C_DEFAULT, 0), "┄");
    tui_hline(lx0, r_ack, L, TS(C_FAINT, C_DEFAULT, 0), "┄");
    tui_put(lx1, r_data, TS(C_DATA, C_DEFAULT, 0), "▶");
    tui_put(lx0, r_ack, TS(C_ACK, C_DEFAULT, 0), "◀");
    tui_put(lbx + hb - 1, r_data, host_border(is_s, C_DATA), "├");
    tui_put(lbx + hb - 1, r_ack, host_border(is_s, C_DATA), "├");
    tui_put(rbx, r_data, host_border(!is_s, C_ACK), "┤");
    tui_put(rbx, r_ack, host_border(!is_s, C_ACK), "┤");

    tui_print_center(lx0, r_top, L, TS(C_FAINT, C_DEFAULT, 0), "%s  " T_DATA "DATA ──▶", _("data"));
    tui_print_center(lx0, r_bot, L, TS(C_FAINT, C_DEFAULT, 0), T_ACK "◀── ACK" T_RESET "  %s", _("acknowledgements"));
    tui_print_center(lx0, r_mid, L, TS(C_FAINT, C_DEFAULT, 0), "UDP · %s %.1f s", _("delay"), ch->delay_ms / 1000.0);

    /* packets in flight, from the oldest to the newest */
    for (i = 0; i < CH_MAX_FLIGHTS; i++)
        if (ch->fl[i].active)
            order[n++] = &ch->fl[i];
    qsort(order, (size_t)n, sizeof(order[0]), cmp_flight);
    variant[TO_RECEIVER] = lane_variant(order, n, TO_RECEIVER, maxpay, lx0, lx1, L, now);
    variant[TO_SENDER]   = lane_variant(order, n, TO_SENDER, maxpay, lx0, lx1, L, now);

    /* labels and positions; the loss marks stay where the packet was lost
     * and disappear while another one passes over them */
    {
        static char label[CH_MAX_FLIGHTS][160];
        tstyle st[CH_MAX_FLIGHTS];
        int pos[CH_MAX_FLIGHTS], cw[CH_MAX_FLIGHTS], j;

        for (i = 0; i < n; i++) {
            flight_label(order[i], variant[order[i]->dir], maxpay, now, label[i], sizeof(label[i]), &st[i]);
            cw[i] = tui_text_width(label[i]);
            if (cw[i] > L)
                cw[i] = L;
            pos[i] = flight_pos(order[i], cw[i], lx0, lx1, L, now);
        }
        for (i = 0; i < n; i++) {
            int hidden = 0;
            if (!flight_lost(order[i]))
                continue;
            for (j = 0; j < n && !hidden; j++)
                if (!flight_lost(order[j]) && order[j]->dir == order[i]->dir &&
                    pos[j] < pos[i] + cw[i] + 1 && pos[i] < pos[j] + cw[j] + 1)
                    hidden = 1;
            if (!hidden)
                tui_print(pos[i], order[i]->dir == TO_RECEIVER ? r_data : r_ack, cw[i], st[i], "%s", label[i]);
        }
        for (i = 0; i < n; i++)
            if (!flight_lost(order[i]))
                tui_print(pos[i], order[i]->dir == TO_RECEIVER ? r_data : r_ack, cw[i], st[i], "%s", label[i]);
    }

    /* outcome of the arrivals at the end of the lane */
    for (lane = 0; lane < 2; lane++) {
        const flash_t *fl = &g_flash[lane];
        int row = lane == 0 ? r_data : r_ack;
        char t[160];
        int tw;
        tstyle st;

        if (now >= fl->until)
            continue;
        st = fl->kind == FLASH_OK   ? TS(16, C_OK, TA_BOLD)
           : fl->kind == FLASH_WARN ? TS(16, C_WARN_BG, TA_BOLD)
                                    : TS(231, C_ERR_BG, TA_BOLD);
        snprintf(t, sizeof(t), " %s ", fl->text);
        tw = tui_text_width(t);
        tui_print(lane == 0 ? lx1 - tw + 1 : lx0, row, L, st, "%s", t);
    }
}

/* ---- protocol rules ---- */

void tui_draw_rules(int x, int y, int w, const char *title, const tui_rule *rules, int n, int active)
{
    int ix = x + 2, iw = w - 4, wcol = 0, i;

    tui_box(x, y, w, n + 2, TS(C_BORDER, C_DEFAULT, 0), title);
    for (i = 0; i < n; i++) {
        int tw = tui_text_width(rules[i].when);
        if (tw > wcol)
            wcol = tw;
    }
    wcol += 2;
    if (wcol > iw / 2)
        wcol = iw / 2;

    for (i = 0; i < n; i++) {
        int row = y + 1 + i, on = i == active;
        tstyle when = on ? TS(C_BRIGHT, C_SELECT, TA_BOLD) : TS(C_TEXT, C_DEFAULT, 0);
        tstyle then = on ? TS(C_BRIGHT, C_SELECT, 0) : TS(C_DIM, C_DEFAULT, 0);

        if (on)
            tui_fill(ix - 1, row, iw + 2, 1, TS(C_DEFAULT, C_SELECT, 0));
        tui_print(ix, row, 2, then, "%s", rules[i].icon);
        tui_print(ix + 2, row, wcol, when, "%s", rules[i].when);
        tui_print(ix + 2 + wcol, row, 2, then, "→");
        tui_print(ix + 4 + wcol, row, iw - 4 - wcol, then, "%s", rules[i].then);
    }
}

/* ---- sequence number strip ---- */

/* Pointer above a cell: "name ▼" to the left of the arrow or "▼ name" to the
 * right; if there is no room on the preferred side the other one is used. */
static void seq_pointer(int col, int row, int lo, int hi, const char *name, int left, tstyle st)
{
    int tw = tui_text_width(name) + 2;

    if (left && col - tw + 1 < lo)
        left = 0;
    else if (!left && col + tw - 1 > hi)
        left = 1;
    if (left)
        tui_print(col - tw + 1, row, tw, st, "%s ▼", name);
    else
        tui_print(col, row, tw, st, "▼ %s", name);
}

/* Bracket below the cells [lo, lo+n): vertical sides on the row of the cells
 * and of what lies below, base with the label. */
static void seq_bracket(int cx0, int pitch, int cw, long first, long lo, int n, int ytop,
                        int xmax, int heavy, tstyle st, const char *label)
{
    int lc, rc, clipped, inner, tw;

    if (n <= 0)
        return;
    if (lo < first) {
        n -= (int)(first - lo);
        lo = first;
        if (n <= 0)
            return;
    }
    lc = cx0 + (int)(lo - first) * pitch - 1;
    rc = cx0 + (int)(lo + n - 1 - first) * pitch + cw;
    if (lc > xmax)
        return;
    clipped = rc > xmax;
    if (clipped)
        rc = xmax + 1;

    tui_vline(lc, ytop, 2, st, heavy ? "┃" : "│");
    tui_put(lc, ytop + 2, st, heavy ? "┗" : "╰");
    tui_hline(lc + 1, ytop + 2, rc - lc - 1, st, heavy ? "━" : "─");
    if (!clipped) {
        tui_vline(rc, ytop, 2, st, heavy ? "┃" : "│");
        tui_put(rc, ytop + 2, st, heavy ? "┛" : "╯");
    }
    if (!label)
        return;
    inner = rc - lc - 1;
    tw = tui_text_width(label) + 2;
    if (tw <= inner)
        tui_print_center(lc + 1, ytop + 2, inner, st, " %s ", label);
    else if (!clipped && rc + 2 + tw - 2 <= xmax + 1)
        tui_print(rc + 2, ytop + 2, xmax - rc - 1, st, "%s", label);
}

void tui_draw_seqstrip(int x, int y, int w, const char *title, const tui_seqstrip *s)
{
    int ix = x + 2, iw = w - 4, xmax = ix + iw - 1;
    int digits = 1, cw, pitch, cx0, ncells, k, m;
    long first, last, margin;
    tstyle acc = TS(s->accent, C_DEFAULT, TA_BOLD);
    tstyle dim = TS(C_DIM, C_DEFAULT, 0);

    tui_box(x, y, w, 7, TS(C_BORDER, C_DEFAULT, 0), title);
    for (m = s->modulo - 1; m >= 10; m /= 10)
        digits++;
    cw = digits + 2;
    pitch = cw + 1;
    cx0 = ix + 2;
    ncells = (iw - 4) / pitch;
    if (ncells < 1)
        return;

    /* a bit of history to the left of the window, the rest to the right */
    margin = (ncells - s->win_n) / 3;
    if (s->shadow_n > 0 && margin < s->shadow_n)
        margin = s->shadow_n;
    if (margin > ncells - s->win_n)
        margin = ncells - s->win_n;
    if (margin < 1)
        margin = 1;
    first = s->win_lo - margin;
    if (s->count >= 0 && first > s->count - ncells)
        first = s->count - ncells;
    if (first < 0)
        first = 0;
    last = first + ncells;
    if (s->count >= 0 && last > s->count)
        last = s->count;

    if (first > 0)
        tui_put(ix, y + 2, dim, "…");
    if (s->count < 0 || last < s->count)
        tui_put(cx0 + (int)(last - first) * pitch, y + 2, dim, "…");

    /* cells */
    for (k = 0; first + k < last; k++) {
        long idx = first + k;
        int cx = cx0 + k * pitch;
        tui_seqcell c;

        c.st = SC_UNUSABLE;
        c.below = NULL;
        c.timer = -1.0;
        s->cell(idx, &c, s->ctx);
        tui_fill(cx, y + 2, cw, 1, c.st);
        tui_print_center(cx, y + 2, cw, c.st, "%ld", idx % s->modulo);
        if (c.timer >= 0.0) {
            double t = c.timer > 1.0 ? 1.0 : c.timer;
            tui_bar(cx, y + 3, cw, t, t < 0.5 ? C_OK : t < 0.8 ? C_WARN : C_ERR);
        } else if (c.below) {
            tui_print_center(cx, y + 3, cw, dim, "%s", c.below);
        }
    }

    /* brackets: the faint one first, then the window that covers their shared edge */
    seq_bracket(cx0, pitch, cw, first, s->shadow_lo, s->shadow_n, y + 2, xmax, 0,
                TS(C_DIM, C_DEFAULT, 0), s->shadow_label);
    seq_bracket(cx0, pitch, cw, first, s->win_lo, s->win_n, y + 2, xmax, 1, acc, s->win_label);

    /* pointers */
    if (s->ptr_left >= first && s->ptr_left <= last)
        seq_pointer(cx0 + (int)(s->ptr_left - first) * pitch + cw / 2, y + 1, ix, xmax,
                    s->ptr_left_name, 1, acc);
    if (s->ptr_right >= first && s->ptr_right <= last)
        seq_pointer(cx0 + (int)(s->ptr_right - first) * pitch + cw / 2, y + 1, ix, xmax,
                    s->ptr_right_name, 0, acc);

    /* legend: the entries that do not fit are dropped from the end */
    {
        int lx = ix;
        for (k = 0; k < s->nlegend; k++) {
            const tui_legend *l = &s->legend[k];
            int need = 3 + tui_text_width(l->label);
            if (lx + need - 1 > xmax)
                break;
            if (l->st.bg < 0)
                tui_put(lx, y + 5, l->st, "··");
            else
                tui_fill(lx, y + 5, 2, 1, l->st);
            tui_print(lx + 3, y + 5, need - 3, dim, "%s", l->label);
            lx += need + 3;
        }
    }
}
