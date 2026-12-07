/*
 * menu.c - The interactive front door: scenario catalog, launch forms with
 *          simple and advanced settings, topology wizard, distributed
 *          set-up, module reference and the classic reliable-transfer demos.
 *
 * The screens form a stack: the top one gets the keys, and a dialog (a
 * form, a message) is drawn over the screen below it. Each screen is a
 * pair of functions, draw and key, so `hoplab snapshot` can draw any of
 * them off-screen after a sequence of keys.
 */
#include "nl_int.h"
#include "rdt.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define ST(fg)  TS(fg, C_DEFAULT, 0)
#define STB(fg) TS(fg, C_DEFAULT, TA_BOLD)
#define PANEL(fg) TS(fg, C_PANEL, 0)

/* ------------------------------------------------------------------ */
/* Running a child hoplab (or the demo script) and coming back        */
/* ------------------------------------------------------------------ */

int nl_spawn_wait(const char *prog, char **argv, int pause)
{
    pid_t pid;
    int status = 0, c;

    if (nl_offscreen)                   /* `hoplab snapshot`: nothing is started */
        return 0;
    tui_shutdown();
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        execv(prog, argv);
        perror(prog);
        _exit(127);
    }
    if (pid > 0)
        waitpid(pid, &status, 0);
    if (pause) {
        tui_fprintf(stdout, "\n" T_DIM "%s" T_RESET " ", _("Press Enter to go back to the menu..."));
        fflush(stdout);
        while ((c = getchar()) != '\n' && c != EOF)
            ;
    }
    tui_init();
    return status;
}

static const char *user_dir(void)
{
    static char dir[600];
    const char *home = getenv("HOME");
    char cmd[700];

    if (!dir[0]) {
        snprintf(dir, sizeof(dir), "%s/.local/share/hoplab/scenarios", home ? home : "/tmp");
        snprintf(cmd, sizeof(cmd), "mkdir -p '%s' 2>/dev/null", dir);
        if (system(cmd) != 0)
            snprintf(dir, sizeof(dir), "/tmp");
    }
    return dir;
}

/* ASCII case-insensitive strstr */
static const char *ci_find(const char *hay, const char *needle)
{
    size_t n = strlen(needle);

    if (!n)
        return hay;
    for (; hay && *hay; hay++) {
        size_t k = 0;
        while (k < n && hay[k] && tolower((unsigned char)hay[k]) == tolower((unsigned char)needle[k]))
            k++;
        if (k == n)
            return hay;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* The screen stack                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    void (*draw)(void *ctx);
    int  (*key)(void *ctx, int k);      /* 1: close this screen */
    void (*free)(void *ctx);
    void *ctx;
    int   dialog;                       /* drawn over the screen below */
    int   anim;                         /* moves by itself: redraw often */
} scr;

static scr g_st[16];
static int g_nst;

static void push(scr s)
{
    if (g_nst < (int)(sizeof(g_st) / sizeof(g_st[0])))
        g_st[g_nst++] = s;
    else if (s.free)
        s.free(s.ctx);
}

static void remove_at(int i)
{
    if (i < 0 || i >= g_nst)
        return;
    if (g_st[i].free)
        g_st[i].free(g_st[i].ctx);
    memmove(&g_st[i], &g_st[i + 1], (size_t)(g_nst - i - 1) * sizeof(g_st[0]));
    g_nst--;
}

static int stack_base(void)
{
    int b = g_nst - 1;

    while (b > 0 && g_st[b].dialog)
        b--;
    return b;
}

static void stack_draw(void)
{
    int i;

    if (!tui_frame_begin())
        return;
    if (tui_width() < 40 || tui_height() < 12)
        tui_too_small(40, 12);
    else
        for (i = stack_base(); i >= 0 && i < g_nst; i++) {
            if (i > 0 && g_st[i].dialog)
                tui_dim(0, 0, tui_width(), tui_height());
            g_st[i].draw(g_st[i].ctx);
        }
    tui_frame_end();
}

/* The key goes to the top screen; 1 when the stack is empty */
static int stack_key(int k)
{
    int top = g_nst - 1;

    if (top < 0)
        return 1;
    if (k == TK_CTRL('l')) {
        tui_redraw();
        return 0;
    }
    /* a handler may push screens: they go above, `top` stays the same */
    if (g_st[top].key(g_st[top].ctx, k))
        remove_at(top);
    return g_nst == 0;
}

static void stack_run(void)
{
    while (g_nst > 0 && !tui_should_quit()) {
        int k, i, anim = 0;

        stack_draw();
        for (i = stack_base(); i >= 0 && i < g_nst; i++)
            anim |= g_st[i].anim;
        tui_wait(-1, anim ? 90 : 500);
        while (g_nst > 0 && (k = nl_key()) >= 0)
            stack_key(k);
    }
    while (g_nst > 0)
        remove_at(g_nst - 1);
}

/* A row of key hints along the bottom line of the screen */
static void footer(const tui_keyhint *k, int n, const char *right)
{
    int Wd = tui_width(), H = tui_height(), rw = right ? tui_text_width(right) + 2 : 0;
    tui_keyhint t[16];
    int i;

    for (i = 0; i < n && i < 16; i++) {
        t[i] = k[i];
        t[i].label = _(k[i].label);
    }
    tui_fill(0, H - 1, Wd, 1, PANEL(C_DIM));
    tui_keyhints(1, H - 1, Wd - 2 - rw, PANEL(C_DIM), t, i);
    if (right && Wd > 70)
        tui_print_right(0, H - 1, Wd - 1, PANEL(C_FAINT), "%s", right);
}

/* ------------------------------------------------------------------ */
/* Forms                                                              */
/* ------------------------------------------------------------------ */

enum { FT_TEXT, FT_CHOICE, FT_BUTTON, FT_HEAD, FT_NOTE };
/* what a text field accepts */
enum { FV_ANY, FV_INT, FV_PROB, FV_TIME, FV_RATE, FV_NAME, FV_SEED, FV_SPEED, FV_REQUIRED };

typedef struct {
    int          type;
    const char  *label;
    char        *buf;                   /* FT_TEXT: the value being edited */
    size_t       size;
    int          valid, lo, hi;         /* FV_*; FV_INT range */
    const char  *placeholder;
    const char *const *choices;         /* FT_CHOICE */
    int          nchoices, *sel;
    int          rebuild;               /* changing it changes the form */
    int          cursor;
    int          primary;               /* FT_BUTTON: the main action */
} field;

#define MAXF 72

typedef struct form form;
struct form {
    char  title[200];
    field f[MAXF];
    int   n, pos, top;
    void (*build)(form *fm);            /* (re)creates the fields */
    int  (*done)(form *fm, int button); /* a button (field index) or -1 for Esc; 1 closes */
    void *ctx;
    char  err[1100];
    int   err_field;
    int   width;                        /* preferred width, 0 = default */
};

static field *add(form *fm, int type, const char *label)
{
    field *f;

    if (fm->n >= MAXF)
        fm->n = MAXF - 1;
    f = &fm->f[fm->n++];
    memset(f, 0, sizeof(*f));
    f->type = type;
    f->label = label;
    return f;
}

static field *f_text(form *fm, const char *label, char *buf, size_t size, int valid)
{
    field *f = add(fm, FT_TEXT, label);

    f->buf = buf;
    f->size = size;
    f->valid = valid;
    f->cursor = (int)strlen(buf);
    return f;
}

static field *f_int(form *fm, const char *label, char *buf, size_t size, int lo, int hi)
{
    field *f = f_text(fm, label, buf, size, FV_INT);

    f->lo = lo;
    f->hi = hi;
    return f;
}

static field *f_choice(form *fm, const char *label, const char *const *choices, int n, int *sel, int rebuild)
{
    field *f = add(fm, FT_CHOICE, label);

    f->choices = choices;
    f->nchoices = n;
    f->sel = sel;
    f->rebuild = rebuild;
    if (*sel < 0 || *sel >= n)
        *sel = 0;
    return f;
}

static int selectable(const field *f)
{
    return f->type != FT_HEAD && f->type != FT_NOTE;
}

/* Why the value of a text field is not acceptable, or NULL */
static const char *field_error(const field *f)
{
    static char msg[160];
    const char *v = f->buf;
    char *end;
    double d;
    nl_time t;
    long n;

    if (f->type != FT_TEXT)
        return NULL;
    switch (f->valid) {
    case FV_INT:
        n = strtol(v, &end, 10);
        if (!*v || *end || n < f->lo || n > f->hi) {
            snprintf(msg, sizeof(msg), _("a whole number from %d to %d"), f->lo, f->hi);
            return msg;
        }
        return NULL;
    case FV_PROB:
        d = strtod(v, &end);
        return !*v || *end || d < 0 || d > 1 ? _("a probability from 0 to 1, such as 0.05") : NULL;
    case FV_TIME:
        return !nl_parse_time(v, &t) || t < 0 ? _("a time, such as 10ms or 2s") : NULL;
    case FV_RATE:
        return !nl_parse_rate(v, &d) || d <= 0 ? _("a rate in bit/s, such as 10M or 512k") : NULL;
    case FV_NAME:
        if (!*v)
            return _("a name is needed");
        for (; *v; v++)
            if (!isalnum((unsigned char)*v) && *v != '-' && *v != '_' && *v != '.')
                return _("letters, digits, - _ and . only");
        return NULL;
    case FV_SEED:
        if (!*v)
            return NULL;
        strtoull(v, &end, 0);
        return *end || *v == '-' ? _("empty, or a whole number") : NULL;
    case FV_SPEED:
        if (!*v)
            return NULL;
        d = strtod(v, &end);
        return *end || d <= 0 ? _("empty, or a number above 0, such as 0.1 or 2") : NULL;
    case FV_REQUIRED:
        return !*v ? _("this cannot be empty") : NULL;
    default:
        return NULL;
    }
}

enum { FR_FIELD = 5000, FR_CHIP = 6000 };

static void form_move(form *fm, int dir)
{
    int i;

    for (i = 0; i < fm->n; i++) {
        fm->pos = (fm->pos + dir + fm->n) % fm->n;
        if (selectable(&fm->f[fm->pos]))
            return;
    }
}

static void form_draw(void *ctx)
{
    form *fm = ctx;
    int Wd = tui_width(), H = tui_height(), lw = 0, w, h, x, y, i, row, nrows = 0, first_btn = fm->n, area;
    int rowof[MAXF];
    tstyle bg = PANEL(C_TEXT);

    while (fm->pos < fm->n - 1 && !selectable(&fm->f[fm->pos]))
        fm->pos++;
    /* buttons at the end share one row */
    while (first_btn > 0 && fm->f[first_btn - 1].type == FT_BUTTON)
        first_btn--;
    for (i = 0; i < first_btn; i++) {
        if (fm->f[i].type == FT_HEAD && i > 0)
            nrows++;                    /* a blank line above each heading */
        rowof[i] = nrows++;
        if ((fm->f[i].type == FT_TEXT || fm->f[i].type == FT_CHOICE) && tui_text_width(fm->f[i].label) > lw)
            lw = tui_text_width(fm->f[i].label);
    }
    w = fm->width ? fm->width : 96;
    if (w > Wd - 4)
        w = Wd - 4;
    if (w < 40)
        w = Wd;
    /* labels as wide as the longest one, leaving the values at least 22 columns */
    if (lw > w - 32)
        lw = w - 32;
    if (lw > w * 3 / 5)
        lw = w * 3 / 5;
    if (lw < 8)
        lw = 8;
    h = nrows + 7;
    if (h > H - 2)
        h = H - 2;
    area = h - 7;                       /* rows for the fields */
    x = (Wd - w) / 2;
    y = (H - h) / 2;
    if (fm->pos < first_btn) {
        if (rowof[fm->pos] < fm->top)
            fm->top = rowof[fm->pos] - (fm->pos > 0 && fm->f[fm->pos - 1].type == FT_HEAD ? 1 : 0);
        if (rowof[fm->pos] >= fm->top + area)
            fm->top = rowof[fm->pos] - area + 1;
    }
    if (fm->top > nrows - area)
        fm->top = nrows - area > 0 ? nrows - area : 0;
    if (fm->top < 0)
        fm->top = 0;

    tui_fill(x, y, w, h, bg);
    tui_box(x, y, w, h, TS(C_INFO, C_PANEL, TA_BOLD), fm->title);
    tui_shadow(x, y, w, h);
    tui_clip_push(x + 1, y + 2, w - 2, area);
    for (i = 0; i < first_btn; i++) {
        field *f = &fm->f[i];
        int cur = i == fm->pos, vx = x + 6 + lw, vw = w - lw - 10;

        row = y + 2 + rowof[i] - fm->top;
        if (row < y + 2 || row >= y + 2 + area)
            continue;
        tui_region(x + 1, row, w - 2, 1, FR_FIELD + i);
        if (f->type == FT_HEAD) {
            tui_print(x + 3, row, w - 6, TS(C_WARN, C_PANEL, TA_BOLD), "%s", f->label);
            continue;
        }
        if (f->type == FT_NOTE) {
            tui_print(x + 3, row, w - 6, PANEL(C_DIM), "%s", f->label);
            continue;
        }
        if (cur)
            tui_accent(x + 1, row, C_INFO, C_PANEL);
        tui_print(x + 4, row, lw, cur ? TS(C_BRIGHT, C_PANEL, TA_BOLD) : bg, "%s", f->label);
        if (f->type == FT_TEXT) {
            int bad = fm->err[0] && fm->err_field == i;
            nl_ui_input(vx, row, vw - 2, f->buf, f->cursor,
                        TS(C_BRIGHT, bad ? C_ERR_BG : cur ? C_SELECT : 238, 0), cur, f->placeholder);
            if (field_error(f))
                tui_put(vx + vw - 1, row, TS(C_ERR, C_PANEL, TA_BOLD), "✗");
        } else {
            int c, need = 0, cx = vx;
            tstyle on = TS(16, cur ? C_INFO : 250, TA_BOLD);

            for (c = 0; c < f->nchoices; c++)
                need += tui_text_width(_(f->choices[c])) + 3;
            if (need <= vw) {
                for (c = 0; c < f->nchoices; c++) {
                    int cw = tui_print(cx, row, x + w - 3 - cx, c == *f->sel ? on : TS(C_DIM, 238, 0), " %s ",
                                       _(f->choices[c]));
                    tui_region(cx, row, cw, 1, FR_CHIP + i * 32 + c);
                    cx += cw + 1;
                }
            } else {            /* too many to show side by side: only the current one */
                cx += tui_print(cx, row, 2, PANEL(C_DIM), "◂ ");
                cx += tui_print(cx, row, x + w - 14 - cx, on, " %s ", _(f->choices[*f->sel]));
                tui_print(cx, row, 10, PANEL(C_DIM), " ▸ %d/%d", *f->sel + 1, f->nchoices);
            }
        }
    }
    tui_clip_pop();
    tui_scrollbar(x + w - 1, y + 2, area, nrows, fm->top, area);
    /* the buttons, right-aligned */
    {
        int bx = x + w - 3, by = y + h - 3;

        for (i = fm->n - 1; i >= first_btn; i--) {
            const field *f = &fm->f[i];
            int cur = i == fm->pos, bw = tui_text_width(f->label) + 4;
            tstyle st = cur ? TS(16, f->primary ? C_OK : C_INFO, TA_BOLD)
                      : f->primary ? TS(C_OK, C_SELECT, TA_BOLD) : TS(C_TEXT, C_SELECT, 0);

            bx -= bw;
            if (bx < x + 2)
                break;
            tui_print(bx, by, bw, st, "%s%s%s", cur ? "▸ " : "  ", f->label, "  ");
            tui_region(bx, by, bw, 1, FR_FIELD + i);
            bx -= 2;
        }
    }
    if (fm->err[0])
        tui_print(x + 3, y + h - 2, w - 6, TS(C_ERR, C_PANEL, TA_BOLD), "✗ %s", fm->err);
    else if (fm->pos < first_btn && tui_text_width(fm->f[fm->pos].label) > lw)
        tui_print(x + 3, y + h - 2, w - 6, PANEL(C_DIM), "▸ %s", fm->f[fm->pos].label);   /* cut above: whole here */
    {
        /* the screen below must not advertise its own keys */
        static const tui_keyhint kc[] = { { "↑ ↓", N_("move"), 0 }, { "← →", N_("choose"), 0 },
                                          { "Enter", N_("next"), NK_ENTER }, { "Esc", N_("cancel"), NK_ESC } };
        static const tui_keyhint kt[] = { { "↑ ↓", N_("move"), 0 }, { N_("type"), N_("edit"), 0 },
                                          { "Enter", N_("next"), NK_ENTER }, { "Esc", N_("cancel"), NK_ESC } };
        static const tui_keyhint kb[] = { { "← →", N_("buttons"), 0 }, { "↑ ↓", N_("move"), 0 },
                                          { "Enter", N_("confirm"), NK_ENTER }, { "Esc", N_("cancel"), NK_ESC } };
        int t = fm->f[fm->pos].type;
        tui_keyhint kk[4];

        memcpy(kk, t == FT_CHOICE ? kc : t == FT_BUTTON ? kb : kt, sizeof(kk));
        kk[1].key = _(kk[1].key);
        footer(kk, 4, NULL);
    }
}

/* Checks every text field; on the first bad one moves there, says why */
static int form_valid(form *fm)
{
    int i;

    for (i = 0; i < fm->n; i++) {
        const char *e = field_error(&fm->f[i]);
        if (e) {
            snprintf(fm->err, sizeof(fm->err), "%s: %s", fm->f[i].label, e);
            fm->err_field = i;
            fm->pos = i;
            return 0;
        }
    }
    fm->err[0] = '\0';
    return 1;
}

static int form_key(void *ctx, int k)
{
    form *fm = ctx;
    field *c = &fm->f[fm->pos];

    if (k == NK_MOUSE) {
        const tui_mouse_ev *m = tui_last_mouse();
        int id = tui_region_at(m->x, m->y);

        if (m->button == TUI_MB_WHEEL_UP || m->button == TUI_MB_WHEEL_DOWN) {
            form_move(fm, m->button == TUI_MB_WHEEL_UP ? -1 : 1);
            return 0;
        }
        if (m->button != TUI_MB_LEFT)
            return 0;
        if (id >= FR_CHIP && id < FR_CHIP + MAXF * 32) {
            field *f = &fm->f[(id - FR_CHIP) / 32];
            fm->pos = (id - FR_CHIP) / 32;
            *f->sel = (id - FR_CHIP) % 32;
            if (f->rebuild && fm->build)
                fm->build(fm);
        } else if (id >= FR_FIELD && id < FR_FIELD + fm->n && selectable(&fm->f[id - FR_FIELD])) {
            int was = fm->pos;
            fm->pos = id - FR_FIELD;
            if (fm->f[fm->pos].type == FT_BUTTON && was == fm->pos)
                return form_key(ctx, NK_ENTER);
            if (fm->f[fm->pos].type == FT_BUTTON)
                return form_key(ctx, NK_ENTER);
        }
        return 0;
    }
    if (k == NK_ESC) {
        if (fm->done)
            fm->done(fm, -1);
        return 1;
    }
    if (k == NK_UP || k == NK_BTAB) {
        form_move(fm, -1);
    } else if (k == NK_DOWN || k == NK_TAB) {
        form_move(fm, 1);
    } else if (k == NK_ENTER) {
        if (c->type != FT_BUTTON) {
            int i;
            form_move(fm, 1);
            /* from the last field Enter goes to the main button, not to Cancel */
            if (fm->f[fm->pos].type == FT_BUTTON && !fm->f[fm->pos].primary)
                for (i = fm->pos; i < fm->n; i++)
                    if (fm->f[i].type == FT_BUTTON && fm->f[i].primary)
                        fm->pos = i;
            return 0;
        }
        if (fm->f[fm->pos].primary && !form_valid(fm))
            return 0;
        return fm->done ? fm->done(fm, fm->pos) : 1;
    } else if (c->type == FT_BUTTON && (k == NK_LEFT || k == NK_RIGHT)) {
        int p = fm->pos + (k == NK_LEFT ? -1 : 1);
        if (p >= 0 && p < fm->n && fm->f[p].type == FT_BUTTON)
            fm->pos = p;
    } else if (c->type == FT_CHOICE && (k == NK_LEFT || k == NK_RIGHT || k == ' ')) {
        *c->sel = (*c->sel + (k == NK_LEFT ? c->nchoices - 1 : 1)) % c->nchoices;
        if (c->rebuild && fm->build)
            fm->build(fm);
    } else if (c->type == FT_TEXT) {
        if (nl_line_edit(c->buf, c->size, &c->cursor, k) && fm->err_field == fm->pos)
            fm->err[0] = '\0';
    }
    return 0;
}

static void push_form(form *fm)
{
    scr s = { form_draw, form_key, free, fm, 1, 0 };
    push(s);
}

/* A short message in a dialog; any key closes it */
typedef struct {
    char title[120], text[1200];
    int  err;
} message;

static void msg_draw(void *ctx)
{
    message *m = ctx;
    int Wd = tui_width(), H = tui_height(), w = Wd - 8 < 70 ? Wd - 8 : 70, rows, h, x, y;

    rows = tui_print_wrapped(0, 0, w - 6, 0, PANEL(C_TEXT), m->text);
    h = rows + 6;
    if (h > H - 2)
        h = H - 2;
    x = (Wd - w) / 2;
    y = (H - h) / 2;
    tui_fill(x, y, w, h, PANEL(C_TEXT));
    tui_box(x, y, w, h, TS(m->err ? C_ERR : C_INFO, C_PANEL, TA_BOLD), m->title);
    tui_shadow(x, y, w, h);
    tui_print_wrapped(x + 3, y + 2, w - 6, h - 5, PANEL(C_TEXT), m->text);
    tui_print_right(x + 2, y + h - 2, w - 5, TS(16, C_INFO, TA_BOLD), " ▸ OK ");
    tui_region(x + w - 9, y + h - 2, 6, 1, TUI_REGION_KEY + NK_ENTER);
    {
        static const tui_keyhint k[] = { { "Enter", N_("close"), NK_ENTER } };
        footer(k, 1, NULL);
    }
}

static int msg_key(void *ctx, int k)
{
    (void)ctx;
    if (k == NK_MOUSE) {
        const tui_mouse_ev *m = tui_last_mouse();
        return m->button == TUI_MB_LEFT;
    }
    return 1;
}

static void push_message(const char *title, const char *text, int err)
{
    message *m = calloc(1, sizeof(*m));
    scr s = { msg_draw, msg_key, free, NULL, 1, 0 };

    if (!m)
        return;
    snprintf(m->title, sizeof(m->title), "%s", title);
    snprintf(m->text, sizeof(m->text), "%s", text);
    m->err = err;
    s.ctx = m;
    push(s);
}

/* ------------------------------------------------------------------ */
/* Launching a scenario                                               */
/* ------------------------------------------------------------------ */

static const char *const MODES[] = { N_("this window"), N_("tiled windows"), N_("several machines") };
static const char *const SETTINGS[] = { N_("simple"), N_("advanced") };
static const char *const DETAILS[] = { N_("1 overview"), N_("2 protocols"), N_("3 every frame") };

static int g_mode = 0, g_advanced = 0, g_detail = 1;
static char g_seed[24], g_speed[24];

typedef struct {
    form    fm;
    nl_meta m;
} launch;

static void push_distributed(const nl_meta *m);

static void launch_build(form *fm)
{
    launch *l = fm->ctx;
    int i;
    field *f;

    fm->n = 0;
    snprintf(fm->title, sizeof(fm->title), "%s", l->m.title);
    f_choice(fm, _("Settings"), SETTINGS, 2, &g_advanced, 1);
    if (l->m.nparams)
        add(fm, FT_HEAD, _("Parameters"));
    for (i = 0; i < l->m.nparams && fm->n < MAXF - 12; i++)
        if (!l->m.params[i].advanced || g_advanced) {
            f = f_text(fm, l->m.params[i].label, l->m.params[i].value, sizeof(l->m.params[i].value), FV_REQUIRED);
            f->placeholder = l->m.params[i].def;
        }
    add(fm, FT_HEAD, _("Run"));
    f_choice(fm, _("Run in"), MODES, 3, &g_mode, 0);
    if (g_advanced) {
        f_choice(fm, _("Detail"), DETAILS, 3, &g_detail, 0);
        f = f_text(fm, _("Time scale (empty = automatic)"), g_speed, sizeof(g_speed), FV_SPEED);
        f->placeholder = _("automatic");
        f = f_text(fm, _("Random seed (empty = new each run)"), g_seed, sizeof(g_seed), FV_SEED);
        f->placeholder = _("new each run");
    }
    add(fm, FT_BUTTON, _("Cancel"));
    add(fm, FT_BUTTON, _("Start"))->primary = 1;
    if (fm->pos >= fm->n)
        fm->pos = fm->n - 1;
}

static int launch_done(form *fm, int b)
{
    launch *l = fm->ctx;
    char *argv[90], pbuf[32][96], self[] = "hoplab";
    int argc = 0, i;

    if (b < 0 || !fm->f[b].primary)
        return 1;
    if (g_mode == 2) {
        push_distributed(&l->m);
        return 1;
    }
    argv[argc++] = self;
    argv[argc++] = g_mode == 1 ? "windows" : "run";
    argv[argc++] = l->m.file;
    for (i = 0; i < l->m.nparams && i < 32; i++) {
        snprintf(pbuf[i], sizeof(pbuf[i]), "%s=%s", l->m.params[i].name, l->m.params[i].value);
        argv[argc++] = pbuf[i];
    }
    if (g_mode == 0) {
        argv[argc++] = "--detail";
        argv[argc++] = g_detail == 0 ? "1" : g_detail == 1 ? "2" : "3";
    }
    if (g_speed[0]) {
        argv[argc++] = "--speed";
        argv[argc++] = g_speed;
    }
    if (g_seed[0]) {
        argv[argc++] = "--seed";
        argv[argc++] = g_seed;
    }
    argv[argc++] = "--lang";
    argv[argc++] = (char *)nl_lang();
    argv[argc] = NULL;
    nl_spawn_wait("/proc/self/exe", argv, 1);
    return 1;
}

static void push_launch(const nl_meta *m)
{
    launch *l = calloc(1, sizeof(*l));

    if (!l)
        return;
    l->m = *m;
    l->fm.ctx = l;
    l->fm.build = launch_build;
    l->fm.done = launch_done;
    launch_build(&l->fm);
    l->fm.pos = l->fm.n - 1;            /* on Start: Enter runs the lab as it is */
    push_form(&l->fm);
}

/* Ask where every node runs, write a copy of the scenario with `place`
 * lines, and show the commands to type on each machine. */
static char g_hosts[NL_MAX_NODES][64], g_monitor[64] = "127.0.0.1";

typedef struct {
    form fm;
    char file[512], names[NL_MAX_NODES][16];
    int  nn;
} dist;

static int dist_done(form *fm, int b)
{
    dist *d = fm->ctx;
    char out[800], line[1024], *argv[6], self[] = "hoplab";
    const char *base;
    FILE *in, *o;
    int i;

    if (b < 0 || !fm->f[b].primary)
        return 1;
    base = strrchr(d->file, '/');
    base = base ? base + 1 : d->file;
    snprintf(out, sizeof(out), "%s/dist-%s", user_dir(), base);
    in = fopen(d->file, "r");
    o = in ? fopen(out, "w") : NULL;
    if (!o) {
        if (in)
            fclose(in);
        snprintf(fm->err, sizeof(fm->err), "%s %s", _("cannot write"), out);
        fm->err_field = -1;
        return 0;
    }
    while (fgets(line, sizeof(line), in))
        if (strncmp(line, "place ", 6) != 0 && strncmp(line, "monitor ", 8) != 0)
            fputs(line, o);
    fprintf(o, "\n# where each node runs (written by the hoplab menu)\n");
    for (i = 0; i < d->nn; i++)
        fprintf(o, "place %s %s:%d\n", d->names[i], g_hosts[i], 47000 + i);
    fprintf(o, "monitor %s:46999\n", g_monitor);
    fclose(o);
    fclose(in);
    argv[0] = self;
    argv[1] = "plan";
    argv[2] = out;
    argv[3] = "--lang";
    argv[4] = (char *)nl_lang();
    argv[5] = NULL;
    nl_spawn_wait("/proc/self/exe", argv, 1);
    return 1;
}

static void push_distributed(const nl_meta *m)
{
    dist *d = calloc(1, sizeof(*d));
    char line[1024];
    FILE *in;
    int i;

    if (!d)
        return;
    snprintf(d->file, sizeof(d->file), "%s", m->file);
    in = fopen(m->file, "r");
    while (in && fgets(line, sizeof(line), in) && d->nn < NL_MAX_NODES) {
        char name[16];
        if (sscanf(line, " node %15s", name) == 1) {
            snprintf(d->names[d->nn], sizeof(d->names[0]), "%s", name);
            if (!g_hosts[d->nn][0])
                snprintf(g_hosts[d->nn], sizeof(g_hosts[0]), "127.0.0.1");
            d->nn++;
        }
    }
    if (in)
        fclose(in);
    d->fm.ctx = d;
    d->fm.done = dist_done;
    snprintf(d->fm.title, sizeof(d->fm.title), "%s — %s", _("Distributed lab"), m->title);
    add(&d->fm, FT_NOTE, _("Address of the machine that runs each node (same address = same machine)"));
    for (i = 0; i < d->nn && d->fm.n < MAXF - 4; i++)
        f_text(&d->fm, d->names[i], g_hosts[i], sizeof(g_hosts[i]), FV_REQUIRED);
    add(&d->fm, FT_HEAD, _("Monitor"));
    f_text(&d->fm, _("Monitor (global view)"), g_monitor, sizeof(g_monitor), FV_REQUIRED);
    add(&d->fm, FT_BUTTON, _("Cancel"));
    add(&d->fm, FT_BUTTON, _("Write the scenario and show the commands"))->primary = 1;
    push_form(&d->fm);
}

/* ------------------------------------------------------------------ */
/* Catalog                                                            */
/* ------------------------------------------------------------------ */

static nl_meta *g_cat;
static int      g_ncat, g_nbuiltin;

static int cmp_meta(const void *a, const void *b)
{
    const nl_meta *x = a, *y = b;
    int lx = x->level ? x->level : 9, ly = y->level ? y->level : 9;
    const char *bx = strrchr(x->file, '/'), *by = strrchr(y->file, '/');

    if (lx != ly)
        return lx - ly;
    return strcmp(bx ? bx : x->file, by ? by : y->file);
}

static void catalog_scan_dir(const char *dir, int user)
{
    DIR *d = opendir(dir);
    struct dirent *e;

    if (!d)
        return;
    while ((e = readdir(d)) != NULL) {
        size_t el = strlen(e->d_name);
        char path[1024];
        nl_meta *nm;

        if (el < 4 || strcmp(e->d_name + el - 3, ".nl") != 0)
            continue;
        nm = realloc(g_cat, (size_t)(g_ncat + 1) * sizeof(*g_cat));
        if (!nm)
            break;
        g_cat = nm;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        nl_scenario_peek(path, &g_cat[g_ncat]);
        if (user)
            g_cat[g_ncat].level = 0;
        else
            g_nbuiltin++;
        g_ncat++;
    }
    closedir(d);
}

static void catalog_load(void)
{
    char dir[700];

    free(g_cat);
    g_cat = NULL;
    g_ncat = g_nbuiltin = 0;
    snprintf(dir, sizeof(dir), "%s/scenarios", nl_home());
    catalog_scan_dir(dir, 0);
    if (!nl_offscreen)                  /* snapshots: the same on every machine */
        catalog_scan_dir(user_dir(), 1);
    if (g_ncat)
        qsort(g_cat, (size_t)g_ncat, sizeof(*g_cat), cmp_meta);
}

static const char *level_name(int level)
{
    switch (level) {
    case 1:  return _("Foundations");
    case 2:  return _("Core");
    case 3:  return _("Advanced");
    case 4:  return _("Frontier");
    default: return _("My scenarios");
    }
}

static short level_color(int level)
{
    return level == 1 ? C_OK : level == 2 ? C_INFO : level == 3 ? C_WARN : level == 4 ? C_FIN : C_DIM;
}

static int matches(const nl_meta *m, const char *filter, int layer)
{
    char hay[900];

    if (layer && m->layer != layer)
        return 0;
    if (!filter[0])
        return 1;
    snprintf(hay, sizeof(hay), "%s %s %s", m->title, m->topic, m->file);
    return ci_find(hay, filter) != NULL;
}

static const int LAYERS[] = { 0, 1, 2, 3, 4, 7, 8 };
#define NLAYERS ((int)(sizeof(LAYERS) / sizeof(LAYERS[0])))

enum { CR_LIST = 7000, CR_DETAIL, CR_SEARCH, CR_LAYER = 7100, CR_ITEM = 8000 };

static struct {
    int  sel, top, filtering, fcur, layer_i, nvis, scroll;
    char filter[48];
    int  vis[1024];
} C;

static void cat_filter(void)
{
    int i;

    C.nvis = 0;
    for (i = 0; i < g_ncat && C.nvis < 1024; i++)
        if (matches(&g_cat[i], C.filter, LAYERS[C.layer_i]))
            C.vis[C.nvis++] = i;
    if (C.sel >= C.nvis)
        C.sel = C.nvis ? C.nvis - 1 : 0;
    if (C.sel < 0)
        C.sel = 0;
}

static void cat_list(int x, int y, int w, int h)
{
    int rows[1100], kind[1100], nr = 0, i, last = -1, selrow = 0, r, lh, tx, focused = !C.filtering;
    char count[32];

    tui_box(x, y, w, h, focused ? STB(C_INFO) : ST(C_BORDER), _("Scenarios"));
    tui_region(x, y, w, h, CR_LIST);
    snprintf(count, sizeof(count), " %d/%d ", C.nvis, g_ncat);
    tui_print_right(x + 2, y, w - 4, ST(C_DIM), "%s", count);
    /* search field */
    tx = x + 2;
    tx += tui_print(tx, y + 1, 3, ST(C_DIM), "⌕ ");
    nl_ui_input(tx, y + 1, x + w - 2 - tx, C.filter, C.fcur, TS(C_BRIGHT, C.filtering ? C_SELECT : C_PANEL, 0),
                C.filtering, _("/ to search: title, topic, file"));
    tui_region(x + 1, y + 1, w - 2, 1, CR_SEARCH);
    /* layer filter */
    tx = x + 2;
    for (i = 0; i < NLAYERS && tx < x + w - 6; i++) {
        char lab[48];
        int on = i == C.layer_i, cw;

        if (LAYERS[i])
            snprintf(lab, sizeof(lab), " L%d ", LAYERS[i]);
        else
            snprintf(lab, sizeof(lab), " %s ", _("all"));
        cw = tui_text_width(lab);
        if (tx + cw > x + w - 2)
            break;
        tui_print(tx, y + 2, cw, on ? TS(16, LAYERS[i] ? nl_layer_color(LAYERS[i]) : C_INFO, TA_BOLD) : PANEL(C_DIM),
                  "%s", lab);
        tui_region(tx, y + 2, cw, 1, CR_LAYER + i);
        tx += cw + 1;
    }
    if (C.layer_i && w > 40)
        tui_print(tx + 1, y + 2, x + w - tx - 3, ST(C_DIM), "%s", nl_layer_name(LAYERS[C.layer_i]));
    tui_hline(x + 1, y + 3, w - 2, ST(C_FAINT), "─");
    if (!C.nvis) {
        tui_print(x + 3, y + 5, w - 6, ST(C_DIM), "%s", _("(nothing matches)"));
        tui_print(x + 3, y + 6, w - 6, ST(C_FAINT), "%s", _("Esc clears the search · Tab changes layer"));
        return;
    }
    for (i = 0; i < C.nvis && nr < 1098; i++) {
        const nl_meta *e = &g_cat[C.vis[i]];
        if (e->level != last) {
            if (last != -1)
                kind[nr] = 2, rows[nr++] = 0;
            last = e->level;
            kind[nr] = 1, rows[nr++] = e->level;
        }
        if (i == C.sel)
            selrow = nr;
        kind[nr] = 0, rows[nr++] = i;
    }
    lh = h - 5;
    if (selrow < C.top)
        C.top = selrow > 0 && kind[selrow - 1] == 1 ? selrow - 1 : selrow;
    if (selrow >= C.top + lh)
        C.top = selrow - lh + 1;
    if (C.top > nr - lh)
        C.top = nr - lh > 0 ? nr - lh : 0;
    if (C.top < 0)
        C.top = 0;
    for (r = 0; r < lh && C.top + r < nr; r++) {
        int k = C.top + r, yy = y + 4 + r;

        if (kind[k] == 1) {
            tui_print(x + 2, yy, w - 4, STB(level_color(rows[k])), "%s", level_name(rows[k]));
        } else if (kind[k] == 0) {
            const nl_meta *e = &g_cat[C.vis[rows[k]]];
            int cur = rows[k] == C.sel;
            tstyle bg = TS(cur ? C_BRIGHT : C_TEXT, cur ? C_SELECT : C_DEFAULT, cur ? TA_BOLD : 0);

            if (cur) {
                tui_fill(x + 1, yy, w - 2, 1, TS(C_DEFAULT, C_SELECT, 0));
                tui_accent(x + 1, yy, focused ? C_INFO : C_DIM, C_SELECT);
            }
            tui_print(x + 3, yy, 3, TS(nl_layer_color(e->layer), cur ? C_SELECT : C_DEFAULT, TA_BOLD), "L%d", e->layer);
            tui_print(x + 6, yy, w - 8, bg, "%s", e->title);
            tui_region(x + 1, yy, w - 2, 1, CR_ITEM + rows[k]);
        }
    }
    tui_scrollbar(x + w - 1, y + 4, lh, nr, C.top, lh);
}

static void cat_detail(int x, int y, int w, int h)
{
    const nl_meta *m = C.nvis ? &g_cat[C.vis[C.sel]] : NULL;
    const char *base;
    int tx, yy = y + 1, i, about_h, total, ph;

    tui_box(x, y, w, h, ST(C_BORDER), m ? m->title : "");
    tui_region(x, y, w, h, CR_DETAIL);
    if (!m || w < 24 || h < 5)
        return;
    base = strrchr(m->file, '/');
    /* chips: level, layer, size */
    tx = x + 2;
    tx += tui_print(tx, yy, x + w - tx - 2, TS(16, level_color(m->level), TA_BOLD), " %s ", level_name(m->level)) + 1;
    tx += tui_print(tx, yy, x + w - tx - 2, TS(16, nl_layer_color(m->layer), TA_BOLD), " L%d %s ", m->layer,
                    nl_layer_name(m->layer)) + 1;
    tx += tui_print(tx, yy, x + w - tx - 2, PANEL(C_TEXT), " %d %s · %d %s ", m->nnodes,
                    m->nnodes == 1 ? _("node") : _("nodes"), m->nlinks, m->nlinks == 1 ? _("link") : _("links")) + 2;
    if (x + w - tx - 2 > 12)
        tui_print_right(tx, yy, x + w - tx - 2, ST(C_FAINT), "%s", base ? base + 1 : m->file);
    yy += 2;
    /* the description, the parameters right under it, the call to action
       at the bottom; when they do not all fit, the description scrolls */
    ph = m->nparams ? m->nparams + 2 : 0;
    if (ph > (h - 6) / 2)
        ph = (h - 6) / 2;
    about_h = h - (yy - y) - ph - 3;
    if (about_h < 2 || ph < 3) {        /* no room for the parameters: the launch form has them */
        about_h = h - (yy - y) - 3;
        ph = 0;
    } else {
        int sc = 0, need;
        tui_clip_push(0, 0, 0, 0);      /* measure only */
        need = nl_md_draw(x + 2, yy, w - 5, about_h, m->about, &sc, 3);
        tui_clip_pop();
        if (need < about_h) {
            ph += about_h - need;       /* more room for the parameters */
            about_h = need;
            if (ph > m->nparams + 2)
                ph = m->nparams + 2;
        }
    }
    tui_clip_push(x + 2, yy, w - 5, about_h);
    total = nl_md_draw(x + 2, yy, w - 5, about_h, m->about, &C.scroll, 3);
    tui_clip_pop();
    tui_scrollbar(x + w - 1, yy, about_h, total, C.scroll, about_h);
    yy += about_h;
    if (ph >= 3) {
        int py = yy + 1;
        tui_print(x + 2, py++, w - 4, STB(C_DIM), "%s", _("Parameters"));
        for (i = 0; i < m->nparams && py < yy + ph; i++, py++) {
            if (py == yy + ph - 1 && i < m->nparams - 1) {
                tui_print(x + 2, py, w - 4, ST(C_FAINT), "+%d %s", m->nparams - i, _("more in the launch form"));
                break;
            }
            tui_print(x + 2, py, w - 4, ST(C_TEXT), "%s%-12s" T_RESET " " T_BOLD "%-9s" T_RESET T_DIM " %s",
                      m->params[i].advanced ? T_DIM : T_INFO, m->params[i].name, m->params[i].value, m->params[i].label);
        }
    }
    /* call to action */
    tx = x + 2;
    tx += tui_print(tx, y + h - 2, w - 4, TS(16, C_OK, TA_BOLD), " ▶ Enter ");
    tui_print(tx + 1, y + h - 2, x + w - tx - 3, ST(C_OK), "%s", _("configure and start"));
    tui_region(x + 2, y + h - 2, tx - x + tui_text_width(_("configure and start")), 1, TUI_REGION_KEY + NK_ENTER);
}

static void cat_draw(void *ctx)
{
    static const tui_keyhint k[] = {
        { "↑ ↓", N_("choose"), 0 }, { "Enter", N_("start"), NK_ENTER }, { "/", N_("search"), '/' },
        { "Tab", N_("layer"), NK_TAB }, { "PgUp PgDn", N_("description"), 0 }, { "Esc", N_("back"), NK_ESC },
    };
    static const tui_keyhint ks[] = {
        { "Enter", N_("keep"), NK_ENTER }, { "Esc", N_("clear"), NK_ESC }, { "↑ ↓", N_("choose"), 0 },
    };
    int Wd = tui_width(), H = tui_height(), lw, lh;
    char right[64];

    (void)ctx;
    cat_filter();
    if (Wd < 96) {                      /* list above, details below */
        lh = (H - 1) * 11 / 20;
        if (lh < 10)
            lh = 10;
        cat_list(0, 0, Wd, lh);
        cat_detail(0, lh, Wd, H - 1 - lh);
    } else {
        lw = Wd * 46 / 100;
        if (lw > 72)
            lw = 72;
        cat_list(0, 0, lw, H - 1);
        cat_detail(lw, 0, Wd - lw, H - 1);
    }
    snprintf(right, sizeof(right), "%d %s ", g_ncat, _("labs"));
    if (C.filtering)
        footer(ks, 3, right);
    else
        footer(k, 6, right);
}

static int cat_key(void *ctx, int k)
{
    (void)ctx;
    cat_filter();
    if (k == NK_MOUSE) {
        const tui_mouse_ev *m = tui_last_mouse();
        int id = tui_region_at(m->x, m->y), key = tui_click_key(m);

        if (m->button == TUI_MB_WHEEL_UP || m->button == TUI_MB_WHEEL_DOWN) {
            int up = m->button == TUI_MB_WHEEL_UP;
            if (id == CR_DETAIL)
                C.scroll = up ? (C.scroll > 3 ? C.scroll - 3 : 0) : C.scroll + 3;
            else {
                C.sel += up ? -1 : 1;
                C.scroll = 0;
            }
            cat_filter();
            return 0;
        }
        if (m->button != TUI_MB_LEFT)
            return 0;
        if (key != TK_NONE)
            return cat_key(ctx, key);
        if (id >= CR_ITEM && id < CR_ITEM + 1024) {
            if (C.sel == id - CR_ITEM && !C.filtering)
                return cat_key(ctx, NK_ENTER);
            C.sel = id - CR_ITEM;
            C.scroll = 0;
            C.filtering = 0;
        } else if (id >= CR_LAYER && id < CR_LAYER + NLAYERS) {
            C.layer_i = id - CR_LAYER;
            C.sel = C.top = 0;
        } else if (id == CR_SEARCH) {
            C.filtering = 1;
            C.fcur = (int)strlen(C.filter);
        }
        return 0;
    }
    if (C.filtering) {
        if (k == NK_ENTER) {
            C.filtering = 0;
        } else if (k == NK_ESC) {
            C.filtering = 0;
            C.filter[0] = '\0';
        } else if (k == NK_DOWN || k == NK_UP) {
            C.sel += k == NK_DOWN ? 1 : -1;
            C.scroll = 0;
        } else if (nl_line_edit(C.filter, sizeof(C.filter), &C.fcur, k)) {
            C.sel = C.top = C.scroll = 0;
        }
        cat_filter();
        return 0;
    }
    if (k == NK_ESC || k == 'q') {
        if (C.filter[0] || C.layer_i) {
            C.filter[0] = '\0';         /* first Esc: clear the filters */
            C.layer_i = 0;
            return 0;
        }
        return 1;
    }
    if (k == NK_UP)                     { C.sel--; C.scroll = 0; }
    else if (k == NK_DOWN)              { C.sel++; C.scroll = 0; }
    else if (k == NK_HOME)              { C.sel = 0; C.scroll = 0; }
    else if (k == NK_END)               { C.sel = C.nvis - 1; C.scroll = 0; }
    else if (k == NK_PGUP)              C.scroll = C.scroll > 5 ? C.scroll - 5 : 0;
    else if (k == NK_PGDN || k == ' ')  C.scroll += 5;
    else if (k == '/')                  { C.filtering = 1; C.fcur = (int)strlen(C.filter); }
    else if (k == NK_TAB)               { C.layer_i = (C.layer_i + 1) % NLAYERS; C.sel = C.top = 0; }
    else if (k == NK_BTAB)              { C.layer_i = (C.layer_i + NLAYERS - 1) % NLAYERS; C.sel = C.top = 0; }
    else if (k == NK_ENTER && C.nvis)   push_launch(&g_cat[C.vis[C.sel]]);
    else if (k >= 0x20 && k < 0x7f && isalnum(k)) {
        /* typing starts a search */
        C.filtering = 1;
        C.filter[0] = '\0';
        C.fcur = 0;
        nl_line_edit(C.filter, sizeof(C.filter), &C.fcur, k);
        C.sel = C.top = 0;
    }
    cat_filter();
    return 0;
}

static void push_catalog(const char *search)
{
    scr s = { cat_draw, cat_key, NULL, NULL, 0, 0 };

    memset(&C, 0, sizeof(C));
    if (search) {
        snprintf(C.filter, sizeof(C.filter), "%s", search);
        C.fcur = (int)strlen(C.filter);
    }
    catalog_load();
    push(s);
}

/* ------------------------------------------------------------------ */
/* Topology wizard                                                    */
/* ------------------------------------------------------------------ */

static const char *const TOPO[] = { N_("LAN"), N_("line"), N_("ring"), N_("star"), N_("tree"), N_("mesh"),
                                    N_("dumbbell") };
static const char *const ROUTING[] = { N_("automatic static"), "RIP", "OSPF" };
static const char *const TRAFFIC[] = { N_("ping"), N_("ping + traceroute"), N_("UDP stream"), N_("TCP transfer"),
                                       N_("none") };

static int  w_topo = 1, w_routing = 0, w_traffic = 1;
static char w_name[40] = "my-network", w_size[8] = "4", w_hosts[8] = "1", w_bw[16] = "10M", w_delay[16] = "10ms",
            w_loss[16] = "0", w_bbw[16] = "1M", w_queue[8] = "50";

/* Writes the scenario; returns 0 and the path, or -1 */
static int wizard_write(char *path, size_t pn)
{
    int N = atoi(w_size), Hh = atoi(w_hosts), i, k, nh = 0;
    char first[16] = "", last[16] = "", hostname[64][16];
    FILE *o;

    if (N < 2) N = 2;
    if (N > 12) N = 12;
    if (Hh < 0) Hh = 0;
    if (Hh > 3) Hh = 3;
    snprintf(path, pn, "%s/%s.nl", user_dir(), w_name[0] ? w_name : "my-network");
    o = fopen(path, "w");
    if (!o)
        return -1;
    fprintf(o, "title %s (%s, %d)\nlevel 0\nlayer 3\n", w_name, TOPO[w_topo], N);
    fprintf(o, "about Built with the hoplab wizard. Edit this file freely: see docs/scenario-format.md.\n");
    fprintf(o, "param bw %s Link bandwidth\nparam delay %s Link delay\nparam loss %s Link loss\n", w_bw, w_delay, w_loss);
    fprintf(o, "param+ queue %s Queue length (packets)\n", w_queue);
    if (w_topo == 6)
        fprintf(o, "param bottleneck %s Bottleneck bandwidth\n", w_bbw);
    fprintf(o, "\n");
#define LINKP "bw=$bw delay=$delay loss=$loss queue=$queue"
    if (w_topo == 0) {                                  /* LAN: hosts on a switch */
        fprintf(o, "node s1 switch\n");
        for (i = 1; i <= N; i++) {
            fprintf(o, "node h%d host\nlink h%d s1 " LINKP "\n", i, i);
            snprintf(hostname[nh++], 16, "h%d", i);
        }
    } else if (w_topo == 6) {                           /* dumbbell */
        fprintf(o, "node r1 router\nnode r2 router\nlink r1 r2 bw=$bottleneck delay=$delay loss=$loss queue=$queue\n");
        for (i = 1; i <= N; i++) {
            fprintf(o, "node a%d host\nlink a%d r1 bw=$bw delay=1ms\n", i, i);
            snprintf(hostname[nh++], 16, "a%d", i);
        }
        for (i = 1; i <= N; i++) {
            fprintf(o, "node b%d host\nlink b%d r2 bw=$bw delay=1ms\n", i, i);
            snprintf(hostname[nh++], 16, "b%d", i);
        }
    } else {
        for (i = 1; i <= N; i++)
            fprintf(o, "node r%d router\n", i);
        for (i = 1; i <= N; i++) {
            if (w_topo == 1 && i < N)                     fprintf(o, "link r%d r%d " LINKP "\n", i, i + 1);
            if (w_topo == 2 && (N > 2 || i < N))          fprintf(o, "link r%d r%d " LINKP "\n", i, i % N + 1);
            if (w_topo == 3 && i > 1)                     fprintf(o, "link r1 r%d " LINKP "\n", i);
            if (w_topo == 4 && i > 1)                     fprintf(o, "link r%d r%d " LINKP "\n", i / 2, i);
            for (k = i + 1; w_topo == 5 && k <= N; k++)   fprintf(o, "link r%d r%d " LINKP "\n", i, k);
        }
        for (i = 1; i <= N; i++) {
            if (Hh > 1)
                fprintf(o, "node s%d switch\nlink s%d r%d bw=$bw delay=1ms\n", i, i, i);
            for (k = 1; k <= Hh && nh < 64; k++) {
                snprintf(hostname[nh], 16, "h%d%c", i, Hh > 1 ? 'a' + k - 1 : '\0');
                fprintf(o, "node %s host\nlink %s %c%d bw=$bw delay=1ms\n", hostname[nh], hostname[nh],
                        Hh > 1 ? 's' : 'r', i);
                nh++;
            }
        }
    }
    if (nh >= 2) {
        snprintf(first, sizeof(first), "%s", hostname[0]);
        snprintf(last, sizeof(last), "%s", hostname[nh - 1]);
    } else if (w_topo != 0) {
        snprintf(first, sizeof(first), "r1");
        snprintf(last, sizeof(last), "r%d", N);
    }
    fprintf(o, "\n%s\n", w_routing == 0 || w_topo == 0 ? "auto all" : "auto addr");
    if (w_routing && w_topo != 0)
        for (i = 1; i <= (w_topo == 6 ? 2 : N); i++)
            fprintf(o, "run r%d %s\n", i, w_routing == 1 ? "rip update=5s" : "ospf");
    fprintf(o, "\n");
    if (first[0]) {
        const char *t0 = w_routing ? "at 12s " : "";
        if (w_traffic == 0 || w_traffic == 1) fprintf(o, "%srun %s ping %s count=5\n", t0, first, last);
        if (w_traffic == 1) fprintf(o, "at %ds run %s traceroute %s\n", w_routing ? 20 : 6, first, last);
        if (w_traffic == 2) fprintf(o, "run %s sink\n%srun %s cbr %s rate=500k duration=20s\n", last, t0, first, last);
        if (w_traffic == 3) fprintf(o, "run %s tcp sink\n%srun %s tcp send %s bytes=500k\n", last, t0, first, last);
    }
    fprintf(o, "duration 40s\n");
    fclose(o);
    return 0;
}

static int wizard_done(form *fm, int b)
{
    char path[800];
    nl_meta *m;

    if (b < 0 || !fm->f[b].primary)
        return 1;
    if (nl_offscreen)
        return 1;
    if (wizard_write(path, sizeof(path)) != 0) {
        snprintf(fm->err, sizeof(fm->err), "%s %s", _("cannot write"), path);
        fm->err_field = -1;
        return 0;
    }
    m = malloc(sizeof(*m));
    if (!m)
        return 1;
    if (nl_scenario_peek(path, m) == 0 || m->title[0])
        push_launch(m);
    free(m);
    return 1;
}

static void push_wizard(void)
{
    form *fm = calloc(1, sizeof(*fm));

    if (!fm)
        return;
    fm->done = wizard_done;
    snprintf(fm->title, sizeof(fm->title), "%s", _("Build your own network"));
    f_text(fm, _("Name"), w_name, sizeof(w_name), FV_NAME);
    add(fm, FT_HEAD, _("Shape"));
    f_choice(fm, _("Topology"), TOPO, 7, &w_topo, 0);
    f_int(fm, _("Routers (LAN: hosts; dumbbell: pairs)"), w_size, sizeof(w_size), 2, 12);
    f_int(fm, _("Hosts per router"), w_hosts, sizeof(w_hosts), 0, 3);
    add(fm, FT_HEAD, _("Links"));
    f_text(fm, _("Link bandwidth"), w_bw, sizeof(w_bw), FV_RATE);
    f_text(fm, _("Link delay"), w_delay, sizeof(w_delay), FV_TIME);
    f_text(fm, _("Link loss (0..1)"), w_loss, sizeof(w_loss), FV_PROB);
    f_text(fm, _("Bottleneck bandwidth (dumbbell)"), w_bbw, sizeof(w_bbw), FV_RATE);
    f_int(fm, _("Queue length (packets)"), w_queue, sizeof(w_queue), 1, 100000);
    add(fm, FT_HEAD, _("Protocols"));
    f_choice(fm, _("Routing"), ROUTING, 3, &w_routing, 0);
    f_choice(fm, _("Traffic"), TRAFFIC, 5, &w_traffic, 0);
    add(fm, FT_BUTTON, _("Cancel"));
    add(fm, FT_BUTTON, _("Create and open"))->primary = 1;
    push_form(fm);
}

/* ------------------------------------------------------------------ */
/* Module reference                                                   */
/* ------------------------------------------------------------------ */

enum { MR_LIST = 9000, MR_TEXT, MR_ITEM = 9100 };

static struct {
    int  sel, scroll, top, focus, filtering, fcur, nvis;
    int  vis[256];
    char filter[40];
    int  text_rows;
} M;

static void mod_filter(void)
{
    const nl_module *m;
    int i, found = 0;

    M.nvis = 0;
    for (i = 0; (m = nl_module_at(i)) != NULL && M.nvis < 256; i++) {
        if (M.filter[0] && !ci_find(m->name, M.filter) && !ci_find(_(m->title), M.filter))
            continue;
        if (i == M.sel)
            found = 1;
        M.vis[M.nvis++] = i;
    }
    if (!found && M.nvis) {
        M.sel = M.vis[0];
        M.scroll = 0;
    }
}

static void mod_draw(void *ctx)
{
    static const tui_keyhint k[] = {
        { "↑ ↓", N_("choose"), 0 }, { "PgUp PgDn", N_("scroll"), 0 }, { "/", N_("search"), '/' },
        { "Esc", N_("back"), NK_ESC },
    };
    int Wd = tui_width(), H = tui_height(), lw = Wd >= 120 ? 34 : Wd >= 90 ? 28 : 24, rows[300], kind[300], nr = 0;
    int i, last = -1, selrow = 0, lh = H - 3, r, total, th;
    const nl_module *m;
    static char text[8000];

    (void)ctx;
    mod_filter();
    tui_box(0, 0, lw, H - 1, M.focus == 0 ? STB(C_INFO) : ST(C_BORDER), _("Modules"));
    tui_region(0, 0, lw, H - 1, MR_LIST);
    if (M.filtering || M.filter[0]) {
        tui_print(2, 1, 3, ST(C_DIM), "⌕");
        nl_ui_input(4, 1, lw - 6, M.filter, M.fcur, TS(C_BRIGHT, M.filtering ? C_SELECT : C_PANEL, 0), M.filtering,
                    NULL);
        lh -= 2;
    }
    for (i = 0; i < M.nvis && nr < 298; i++) {
        const nl_module *e = nl_module_at(M.vis[i]);
        if (e->layer != last) {
            if (last != -1)
                kind[nr] = 2, rows[nr++] = 0;
            last = e->layer;
            kind[nr] = 1, rows[nr++] = e->layer;
        }
        if (M.vis[i] == M.sel)
            selrow = nr;
        kind[nr] = 0, rows[nr++] = M.vis[i];
    }
    if (selrow < M.top)
        M.top = selrow > 0 && kind[selrow - 1] == 1 ? selrow - 1 : selrow;
    if (selrow >= M.top + lh)
        M.top = selrow - lh + 1;
    if (M.top > nr - lh)
        M.top = nr - lh > 0 ? nr - lh : 0;
    if (M.top < 0)
        M.top = 0;
    for (r = 0; r < lh && M.top + r < nr; r++) {
        int k = M.top + r, yy = H - 2 - lh + r;
        if (kind[k] == 1) {
            tui_print(2, yy, lw - 4, STB(nl_layer_color(rows[k])), "%s", nl_layer_name(rows[k]));
        } else if (kind[k] == 0) {
            const nl_module *e = nl_module_at(rows[k]);
            int cur = rows[k] == M.sel;
            if (cur) {
                tui_fill(1, yy, lw - 2, 1, TS(C_DEFAULT, C_SELECT, 0));
                tui_accent(1, yy, M.focus == 0 ? C_INFO : C_DIM, C_SELECT);
            }
            tui_print(3, yy, lw - 5, TS(cur ? C_BRIGHT : C_TEXT, cur ? C_SELECT : C_DEFAULT, cur ? TA_BOLD : 0), "%s",
                      e->name);
            tui_region(1, yy, lw - 2, 1, MR_ITEM + rows[k]);
        }
    }
    tui_scrollbar(lw - 1, H - 2 - lh, lh, nr, M.top, lh);
    m = M.nvis ? nl_module_at(M.sel) : NULL;
    tui_box(lw, 0, Wd - lw, H - 1, M.focus == 1 ? STB(C_INFO) : ST(C_BORDER), m ? m->name : "");
    tui_region(lw, 0, Wd - lw, H - 1, MR_TEXT);
    if (m) {
        snprintf(text, sizeof(text), "# %s\n%s\n## %s\n%s\n", _(m->title), m->theory ? _(m->theory) : "", _("Usage"),
                 m->usage ? _(m->usage) : "");
        th = H - 4;
        M.text_rows = th;
        tui_clip_push(lw + 3, 2, Wd - lw - 6, th);
        total = nl_md_draw(lw + 3, 2, Wd - lw - 6, th, text, &M.scroll, 3);
        tui_clip_pop();
        tui_scrollbar(Wd - 1, 2, th, total, M.scroll, th);
    } else {
        tui_print(lw + 3, 2, Wd - lw - 6, ST(C_DIM), "%s", _("(nothing matches)"));
    }
    footer(k, 4, NULL);
}

static int mod_key(void *ctx, int k)
{
    int i, cur = 0, page = M.text_rows > 4 ? M.text_rows - 2 : 4;

    (void)ctx;
    mod_filter();
    for (i = 0; i < M.nvis; i++)
        if (M.vis[i] == M.sel)
            cur = i;
    if (k == NK_MOUSE) {
        const tui_mouse_ev *m = tui_last_mouse();
        int id = tui_region_at(m->x, m->y), key = tui_click_key(m);

        if (m->button == TUI_MB_WHEEL_UP || m->button == TUI_MB_WHEEL_DOWN) {
            int up = m->button == TUI_MB_WHEEL_UP;
            if (id == MR_TEXT)
                M.scroll = up ? (M.scroll > 3 ? M.scroll - 3 : 0) : M.scroll + 3;
            else if (M.nvis) {
                cur += up ? -1 : 1;
                cur = cur < 0 ? 0 : cur >= M.nvis ? M.nvis - 1 : cur;
                M.sel = M.vis[cur];
                M.scroll = 0;
            }
            return 0;
        }
        if (m->button != TUI_MB_LEFT)
            return 0;
        if (key != TK_NONE)
            return mod_key(ctx, key);
        if (id >= MR_ITEM && id < MR_ITEM + 256) {
            M.sel = id - MR_ITEM;
            M.scroll = 0;
            M.focus = 0;
        } else if (id == MR_TEXT) {
            M.focus = 1;
        }
        return 0;
    }
    if (M.filtering) {
        if (k == NK_ENTER)
            M.filtering = 0;
        else if (k == NK_ESC) {
            M.filtering = 0;
            M.filter[0] = '\0';
        } else if (k == NK_DOWN || k == NK_UP) {
            cur += k == NK_DOWN ? 1 : -1;
            if (cur >= 0 && cur < M.nvis)
                M.sel = M.vis[cur];
        } else
            nl_line_edit(M.filter, sizeof(M.filter), &M.fcur, k);
        return 0;
    }
    if (k == NK_ESC || k == 'q') {
        if (M.filter[0]) {
            M.filter[0] = '\0';
            return 0;
        }
        return 1;
    }
    if (k == '/')                       { M.filtering = 1; M.fcur = (int)strlen(M.filter); }
    else if (k == NK_TAB || k == NK_BTAB) M.focus = !M.focus;
    else if (k == NK_RIGHT || k == NK_ENTER) M.focus = 1;
    else if (k == NK_LEFT)              M.focus = 0;
    else if (k == NK_PGUP)              M.scroll = M.scroll > page ? M.scroll - page : 0;
    else if (k == NK_PGDN || k == ' ')  M.scroll += page;
    else if (M.focus == 1 && k == NK_UP)   M.scroll = M.scroll > 0 ? M.scroll - 1 : 0;
    else if (M.focus == 1 && k == NK_DOWN) M.scroll++;
    else if (M.nvis && (k == NK_UP || k == NK_DOWN || k == NK_HOME || k == NK_END)) {
        cur = k == NK_HOME ? 0 : k == NK_END ? M.nvis - 1 : cur + (k == NK_DOWN ? 1 : -1);
        cur = cur < 0 ? 0 : cur >= M.nvis ? M.nvis - 1 : cur;
        if (M.vis[cur] != M.sel)
            M.scroll = 0;
        M.sel = M.vis[cur];
    }
    return 0;
}

static void push_modules(void)
{
    scr s = { mod_draw, mod_key, NULL, NULL, 0, 0 };

    memset(&M, 0, sizeof(M));
    if (nl_module_at(0))
        push(s);
}

/* ------------------------------------------------------------------ */
/* Classic demos (the original stop-and-wait / GBN / SR programs)     */
/* ------------------------------------------------------------------ */

static const char *const PROTOS[] = { "stop-and-wait", "Go-Back-N", "Selective Repeat" };
static const char *const HOW[] = { N_("new window"), N_("split this terminal") };
static int  d_proto = 0, d_mode = 0;
static char d_loss[12] = "0.15", d_corrupt[12] = "0.10", d_delay[12] = "1000", d_window[8] = "4", d_bits[8] = "3",
            d_text[120] = "";

static int demos_done(form *fm, int b)
{
    char script[700], sopt[300], ropt[100], *argv[16], *q;
    int argc = 0;

    if (b < 0 || !fm->f[b].primary)
        return 1;
    snprintf(script, sizeof(script), "%s/demo.sh", nl_home());
    snprintf(sopt, sizeof(sopt), "-l %s -c %s -d %s", d_loss, d_corrupt, d_delay);
    if (d_text[0]) {
        size_t len = strlen(sopt);
        for (q = d_text; *q; q++)
            if (*q == '\'')
                *q = ' ';
        snprintf(sopt + len, sizeof(sopt) - len, " -m '%s'", d_text);
    }
    snprintf(ropt, sizeof(ropt), "-l %s -c %s -d %s", d_loss, d_corrupt, d_delay);
    argv[argc++] = script;
    argv[argc++] = "-s";
    argv[argc++] = sopt;
    argv[argc++] = "-r";
    argv[argc++] = ropt;
    if (d_proto) {
        argv[argc++] = "-w";
        argv[argc++] = d_window;
        argv[argc++] = "-b";
        argv[argc++] = d_bits;
    }
    if (d_mode == 1) {
        argv[argc++] = "-m";
        argv[argc++] = "split";
    }
    argv[argc++] = d_proto == 0 ? "sw" : d_proto == 1 ? "gbn" : "sr";
    argv[argc] = NULL;
    nl_spawn_wait(script, argv, 1);
    return 1;
}

static void push_demos(void)
{
    form *fm = calloc(1, sizeof(*fm));
    field *f;

    if (!fm)
        return;
    fm->done = demos_done;
    fm->width = 88;
    snprintf(fm->title, sizeof(fm->title), "%s", _("Reliable transfer over an unreliable channel"));
    f_choice(fm, _("Protocol"), PROTOS, 3, &d_proto, 0);
    add(fm, FT_HEAD, _("Channel"));
    f_text(fm, _("Loss probability"), d_loss, sizeof(d_loss), FV_PROB);
    f_text(fm, _("Corruption probability"), d_corrupt, sizeof(d_corrupt), FV_PROB);
    f_int(fm, _("Propagation delay (ms)"), d_delay, sizeof(d_delay), 0, 60000);
    add(fm, FT_HEAD, _("Sender"));
    f_int(fm, _("Window N (GBN, SR)"), d_window, sizeof(d_window), 1, 64);
    f_int(fm, _("Sequence number bits (GBN, SR)"), d_bits, sizeof(d_bits), 1, 8);
    f = f_text(fm, _("Text to send (empty = default)"), d_text, sizeof(d_text), FV_ANY);
    f->placeholder = _("the default text");
    f_choice(fm, _("Open in"), HOW, 2, &d_mode, 0);
    add(fm, FT_BUTTON, _("Cancel"));
    add(fm, FT_BUTTON, _("Start"))->primary = 1;
    push_form(fm);
}

/* ------------------------------------------------------------------ */
/* Open a file                                                        */
/* ------------------------------------------------------------------ */

static char o_path[400];

static int open_done(form *fm, int b)
{
    char found[1024];
    nl_meta *m;

    if (b < 0 || !fm->f[b].primary)
        return 1;
    if (!nl_scenario_path(o_path, found, sizeof(found))) {
        snprintf(fm->err, sizeof(fm->err), "%s: %s", o_path, _("scenario not found (see `hoplab list`)"));
        fm->err_field = 0;
        fm->pos = 0;
        return 0;
    }
    m = malloc(sizeof(*m));
    if (!m)
        return 1;
    nl_scenario_peek(found, m);
    push_launch(m);
    free(m);
    return 1;
}

static void push_open(void)
{
    form *fm = calloc(1, sizeof(*fm));
    field *f;

    if (!fm)
        return;
    fm->done = open_done;
    fm->width = 84;
    snprintf(fm->title, sizeof(fm->title), "%s", _("Open a scenario"));
    f = f_text(fm, _("Scenario file or catalog name"), o_path, sizeof(o_path), FV_REQUIRED);
    f->placeholder = _("path/to/file.nl, or a name such as 101-ping");
    add(fm, FT_NOTE, _("A .nl file is plain text: docs/scenario-format.md describes it."));
    add(fm, FT_BUTTON, _("Cancel"));
    add(fm, FT_BUTTON, _("Open"))->primary = 1;
    fm->pos = 0;
    push_form(fm);
}

/* ------------------------------------------------------------------ */
/* Guide, as a screen of the menu                                     */
/* ------------------------------------------------------------------ */

static void guide_draw_cb(void *ctx)
{
    (void)ctx;
    nl_guide_draw();
}

static int guide_key_cb(void *ctx, int k)
{
    (void)ctx;
    return nl_guide_key(k);
}

static void push_guide(const char *topic)
{
    scr s = { guide_draw_cb, guide_key_cb, NULL, NULL, 0, 0 };

    if (nl_guide_begin(topic) == -1 && nl_guide_count() == 0) {
        char msg[700];
        snprintf(msg, sizeof(msg), "%s %s/guide", _("no guide found in"), nl_home());
        push_message(_("Study guide"), msg, 1);
        return;
    }
    push(s);
}

/* ------------------------------------------------------------------ */
/* Home                                                               */
/* ------------------------------------------------------------------ */

static const char *const ITEMS[][2] = {
    { N_("Scenario catalog"), N_("ready-made labs, from the first ping to consensus algorithms") },
    { N_("Study guide"), N_("the curriculum by level and topic, with theory and linked labs") },
    { N_("Build your own network"), N_("guided: topology, links, routing, traffic") },
    { N_("Open a scenario file"), N_("run a .nl file you wrote or downloaded") },
    { N_("Modules"), N_("every protocol and tool: what it is, how to use it") },
    { N_("Reliable transfer demos"), N_("stop-and-wait, Go-Back-N, Selective Repeat over real UDP") },
    { N_("Quit"), "" },
};
#define NITEMS ((int)(sizeof(ITEMS) / sizeof(ITEMS[0])))

enum { HR_ITEM = 100 };

static int home_sel;

/* "hoplab" in half blocks, three rows; one colour per letter column */
static const char *const WORDMARK[3] = {
    "█              █      █   ",
    "█▀▀▄ ▄▀▀▄ █▀▀▄ █ ▄▀▀█ █▀▀▄",
    "▀  ▀  ▀▀  █▀▀  ▀  ▀▀▀ ▀▀▀ ",
};

static void draw_wordmark(int x, int y)
{
    static const short grad[] = { 75, 75, 81, 81, 80, 80, 79, 79, 78, 78, 114, 114, 114 };
    int r;

    for (r = 0; r < 3; r++) {
        const char *p = WORDMARK[r];
        int c = 0;

        while (*p) {
            int n = 1;
            char g[5];
            while (n < 4 && ((unsigned char)p[n] & 0xC0) == 0x80)
                n++;
            memcpy(g, p, (size_t)n);
            g[n] = '\0';
            if (strcmp(g, " ") != 0)
                tui_put(x + c, y + r, TS(grad[c / 2 < 13 ? c / 2 : 12], C_DEFAULT, TA_BOLD), g);
            p += n;
            c++;
        }
    }
}

/* A small network with frames going back and forth */
static void draw_strip(int x, int y, long long t)
{
    static const char *const nodes[] = { "●", "◆", "▣", "◆", "●" };
    static const short ncol[] = { C_DATA, C_ACK, C_WARN, C_ACK, C_DATA };
    const int span = 32, gap = 8;
    int i, a = (int)(t / 110 % span), b = span - 1 - (int)((t / 110 + 13) % span);

    tui_hline(x, y, span + 1, ST(C_FAINT), "─");
    for (i = 0; i < 5; i++)
        tui_put(x + i * gap, y, STB(ncol[i]), nodes[i]);
    if (a % gap)
        tui_put(x + a, y, STB(C_DATA), "▸");
    if (b % gap && b != a)
        tui_put(x + b, y, STB(C_ACK), "◂");
}

static int module_count(void)
{
    int n = 0;

    while (nl_module_at(n))
        n++;
    return n;
}

static void home_draw(void *ctx)
{
    static const tui_keyhint k[] = {
        { "↑ ↓", N_("choose"), 0 }, { "Enter", N_("open"), NK_ENTER }, { "1-7", N_("jump"), 0 },
        { "q", N_("quit"), 'q' },
    };
    int Wd = tui_width(), H = tui_height(), i, y, cw, cx, gap, card_h, desc, need, big = H >= 24 && Wd >= 44;
    int lw = 0;
    char stats[200], lang[40];
    long long t = nl_offscreen ? 660 : rdt_now_ms();

    (void)ctx;
    for (i = 0; i < NITEMS; i++)
        if (tui_text_width(_(ITEMS[i][0])) > lw)
            lw = tui_text_width(_(ITEMS[i][0]));
    cw = Wd - 4 < 100 ? Wd - 4 : 100;
    desc = cw >= lw + 30;
    if (!desc && cw > lw + 12)
        cw = lw + 12;
    gap = H >= 36 ? 1 : 0;
    card_h = NITEMS * (1 + gap) - gap + 2 + 1;  /* the last item (Quit) sits after a rule */
    need = (big ? 3 + 1 + 1 + 2 + 1 : 2) + card_h + 2;
    y = (H - 1 - need) / 2;
    if (y < 0)
        y = 0;
    if (big) {
        if (tui_get_caps()->glyphs == TUI_GLYPH_ASCII)
            tui_print_center(0, y + 1, Wd, STB(C_INFO), "h o p l a b");
        else
            draw_wordmark((Wd - 26) / 2, y);
        y += 4;
        tui_print_center(0, y++, Wd, ST(C_DIM), "%s", _("a network laboratory in your terminal"));
        y++;
        draw_strip((Wd - 33) / 2, y, t);
        y += 2;
    } else {
        tui_print_center(0, y++, Wd, TS(16, C_INFO, TA_BOLD), " ◆ hoplab ");
        tui_print_center(0, y++, Wd, ST(C_DIM), "%s", _("a network laboratory in your terminal"));
    }
    cx = (Wd - cw) / 2;
    tui_box(cx, y, cw, card_h, ST(C_BORDER), NULL);
    for (i = 0; i < NITEMS; i++) {
        int cur = i == home_sel, ry = y + 1 + i * (1 + gap) + (i == NITEMS - 1 ? 1 : 0);
        tstyle bg = TS(cur ? C_BRIGHT : C_TEXT, cur ? C_SELECT : C_DEFAULT, TA_BOLD);

        if (i == NITEMS - 1)
            tui_hline(cx + 1, ry - 1, cw - 2, ST(C_FAINT), "┄");
        if (cur) {
            tui_fill(cx + 1, ry, cw - 2, 1, TS(C_DEFAULT, C_SELECT, 0));
            tui_accent(cx + 1, ry, C_INFO, C_SELECT);
        }
        tui_print(cx + 3, ry, 3, cur ? TS(16, C_INFO, TA_BOLD) : TS(C_DIM, C_PANEL, TA_BOLD), " %d ", i + 1);
        tui_print(cx + 7, ry, lw + 1, i == NITEMS - 1 && !cur ? TS(C_DIM, C_DEFAULT, 0) : bg, "%s", _(ITEMS[i][0]));
        if (desc && ITEMS[i][1][0])
            tui_print(cx + 9 + lw, ry, cw - lw - 11, TS(cur ? C_TEXT : C_DIM, cur ? C_SELECT : C_DEFAULT, 0), "%s",
                      _(ITEMS[i][1]));
        tui_region(cx + 1, ry, cw - 2, 1, HR_ITEM + i);
    }
    y += card_h + 1;
    if (y < H - 2) {
        snprintf(stats, sizeof(stats), "%d %s · %d %s · %d %s · v%s", g_nbuiltin, _("labs"), nl_guide_count(),
                 _("guide topics"), module_count(), _("modules"), HOPLAB_VERSION);
        tui_print_center(0, y, Wd, ST(C_FAINT), "%s", stats);
    }
    snprintf(lang, sizeof(lang), "%s %s ", _("language:"), nl_lang());
    footer(k, 4, lang);
}

static int home_key(void *ctx, int k)
{
    int go = -1;

    (void)ctx;
    if (k == NK_MOUSE) {
        const tui_mouse_ev *m = tui_last_mouse();
        int id = tui_region_at(m->x, m->y), key = tui_click_key(m);

        if (m->button == TUI_MB_WHEEL_UP || m->button == TUI_MB_WHEEL_DOWN)
            home_sel = (home_sel + (m->button == TUI_MB_WHEEL_UP ? NITEMS - 1 : 1)) % NITEMS;
        else if (m->button == TUI_MB_LEFT && key != TK_NONE)
            return home_key(ctx, key);
        else if (m->button == TUI_MB_LEFT && id >= HR_ITEM && id < HR_ITEM + NITEMS)
            go = home_sel = id - HR_ITEM;
        if (go < 0)
            return 0;
    } else if (k == 'q' || k == 'Q') {
        return 1;                       /* not Esc: pressing it to go back must not quit */
    } else if (k == NK_UP || k == NK_BTAB || k == 'k') {
        home_sel = (home_sel + NITEMS - 1) % NITEMS;
    } else if (k == NK_DOWN || k == NK_TAB || k == 'j') {
        home_sel = (home_sel + 1) % NITEMS;
    } else if (k == NK_HOME) {
        home_sel = 0;
    } else if (k == NK_END) {
        home_sel = NITEMS - 1;
    } else if (k == NK_ENTER || k == ' ') {
        go = home_sel;
    } else if (k >= '1' && k < '1' + NITEMS) {
        go = home_sel = k - '1';
    }
    switch (go) {
    case 0: push_catalog(NULL); break;
    case 1: push_guide(NULL); break;
    case 2: push_wizard(); break;
    case 3: push_open(); break;
    case 4: push_modules(); break;
    case 5: push_demos(); break;
    case 6: return 1;
    default: break;
    }
    return 0;
}

static void push_home(void)
{
    scr s = { home_draw, home_key, NULL, NULL, 0, 1 };

    home_sel = 0;
    push(s);
}

int nl_menu(void)
{
    catalog_load();
    tui_enable_mouse(1);
    if (!tui_init())
        return 1;
    tui_set_title("hoplab");
    push_home();
    stack_run();
    tui_shutdown();
    return 0;
}

static int snap_key(int k)
{
    return stack_key(k);
}

int nl_menu_snapshot(const char *screen, int w, int h, const char *arg, const char *keys)
{
    static const char *const names[] = { "menu", "home", "catalog", "guide", "modules", "wizard", "demos", "open" };
    size_t i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!strcmp(screen, names[i]))
            break;
    if (i == sizeof(names) / sizeof(names[0]))
        return -1;
    nl_offscreen = 1;
    if (!tui_init_virtual(w, h))
        return -2;
    catalog_load();
    push_home();
    switch (i) {
    case 2: push_catalog(arg); break;
    case 3: push_guide(arg); break;
    case 4: push_modules(); break;
    case 5: push_wizard(); break;
    case 6: push_demos(); break;
    case 7: push_open(); break;
    default: break;
    }
    stack_draw();
    nl_snapshot_feed(keys, snap_key, stack_draw);
    return 0;
}
