/*
 * guide.c - The study guide: a curriculum organised by level and topic,
 *           written as Markdown files in guide/<lang>/ (English is the
 *           reference; a missing translation falls back to it). Each topic
 *           can be read at three depths and lists the labs that show it.
 *
 * File header (HTML comments, invisible when the file is read elsewhere):
 *     <!-- level: 2 -->            0 getting started, 1..4 the tracks
 *     <!-- labs: 101-ping, 220-tcp-loss -->
 *     # Title
 * and in the body <!-- detail: 2 --> / <!-- detail: 3 --> switch the depth.
 */
#include "nl_int.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <ctype.h>

#define ST(fg)  TS(fg, C_DEFAULT, 0)
#define STB(fg) TS(fg, C_DEFAULT, TA_BOLD)

typedef struct {
    char  name[64];                     /* file name */
    char  title[120];
    int   level;
    char  labs[8][40];
    int   nlabs;
    char *text;
} topic;

static topic *g_top;
static int    g_ntop;

static int cmp_topic(const void *a, const void *b)
{
    const topic *x = a, *y = b;
    return x->level != y->level ? x->level - y->level : strcmp(x->name, y->name);
}

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "r");
    long size;
    char *buf;

    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    rewind(f);
    buf = malloc((size_t)size + 1);
    if (buf)
        buf[fread(buf, 1, (size_t)size, f)] = '\0';
    fclose(f);
    return buf;
}

static void load_topics(void)
{
    char dir[700], path[1100];
    DIR *d;
    struct dirent *e;

    snprintf(dir, sizeof(dir), "%s/guide/en", nl_home());
    d = opendir(dir);
    if (!d)
        return;
    while ((e = readdir(d)) != NULL) {
        size_t el = strlen(e->d_name);
        topic *t, *nt;
        char *s, *line, *save = NULL, *copy;

        if (el < 4 || strcmp(e->d_name + el - 3, ".md") != 0)
            continue;
        nt = realloc(g_top, (size_t)(g_ntop + 1) * sizeof(*g_top));
        if (!nt)
            break;
        g_top = nt;
        t = &g_top[g_ntop];
        memset(t, 0, sizeof(*t));
        snprintf(t->name, sizeof(t->name), "%s", e->d_name);
        snprintf(path, sizeof(path), "%s/guide/%s/%s", nl_home(), nl_lang(), e->d_name);
        t->text = read_file(path);
        if (!t->text) {
            snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
            t->text = read_file(path);
        }
        if (!t->text)
            continue;
        copy = strdup(t->text);
        for (line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            if ((s = strstr(line, "level:")) != NULL && strncmp(line, "<!--", 4) == 0)
                t->level = atoi(s + 6);
            else if ((s = strstr(line, "labs:")) != NULL && strncmp(line, "<!--", 4) == 0) {
                char *tok, *sv = NULL;
                for (tok = strtok_r(s + 5, ", ", &sv); tok && t->nlabs < 8; tok = strtok_r(NULL, ", ", &sv))
                    if (strcmp(tok, "-->") != 0)
                        snprintf(t->labs[t->nlabs++], sizeof(t->labs[0]), "%s", tok);
            } else if (line[0] == '#' && !t->title[0]) {
                while (*line == '#' || *line == ' ')
                    line++;
                snprintf(t->title, sizeof(t->title), "%s", line);
            }
        }
        free(copy);
        if (!t->title[0])
            snprintf(t->title, sizeof(t->title), "%s", t->name);
        g_ntop++;
    }
    closedir(d);
    if (g_ntop)
        qsort(g_top, (size_t)g_ntop, sizeof(*g_top), cmp_topic);
}

static const char *track_name(int level)
{
    switch (level) {
    case 0:  return _("Getting started");
    case 1:  return _("Foundations");
    case 2:  return _("Core");
    case 3:  return _("Advanced");
    default: return _("Frontier");
    }
}

static const char *ci_find(const char *hay, const char *needle);

static int find_topic(const char *name)
{
    int i;

    for (i = 0; name && i < g_ntop; i++)
        if (ci_find(g_top[i].name, name))
            return i;
    return -1;
}

static void run_lab(const char *lab)
{
    char *argv[6], self[] = "hoplab", path[1024];

    if (!nl_scenario_path(lab, path, sizeof(path)))
        return;
    argv[0] = self;
    argv[1] = "run";
    argv[2] = path;
    argv[3] = "--lang";
    argv[4] = (char *)nl_lang();
    argv[5] = NULL;
    nl_spawn_wait("/proc/self/exe", argv, 1);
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

enum { G_LIST = 0, G_TEXT = 1 };
enum { GR_TOPIC = 1, GR_LIST = 1000, GR_TEXT, GR_DEPTH = 1100, GR_LAB = 1200 };

static struct {
    int  sel, scroll, detail, focus, list_top;
    char filter[40];
    int  filtering, fcur;
    int  vis[512], nvis, cur;
    int  text_rows;                     /* rows of the text pane, for paging */
} G;

static void guide_filter(void)
{
    int i;

    G.nvis = G.cur = 0;
    for (i = 0; i < g_ntop && G.nvis < 512; i++) {
        if (G.filter[0] && !ci_find(g_top[i].title, G.filter) && !ci_find(g_top[i].text, G.filter))
            continue;
        if (i == G.sel)
            G.cur = G.nvis;
        G.vis[G.nvis++] = i;
    }
    if (G.nvis && G.vis[G.cur] != G.sel) {
        G.cur = 0;
        G.sel = G.vis[0];
        G.scroll = 0;
    }
}

static void draw_list(int x, int y, int w, int h)
{
    int rows[600], kind[600], nr = 0, i, last = -1, selrow = 0, r;

    tui_box(x, y, w, h, G.focus == G_LIST ? STB(C_INFO) : ST(C_BORDER), _("Study guide"));
    tui_region(x, y, w, h, GR_LIST);
    if (!G.nvis) {
        tui_print(x + 2, y + 2, w - 4, ST(C_DIM), "%s", _("(no topic matches the search)"));
        return;
    }
    /* the rows of the list: a heading for each track, then its topics */
    for (i = 0; i < G.nvis && nr < 598; i++) {
        const topic *e = &g_top[G.vis[i]];
        if (e->level != last) {
            if (last != -1)
                kind[nr] = 2, rows[nr++] = -1;          /* blank line */
            last = e->level;
            kind[nr] = 1, rows[nr++] = e->level;
        }
        if (G.vis[i] == G.sel)
            selrow = nr;
        kind[nr] = 0, rows[nr++] = G.vis[i];
    }
    h -= 2;
    if (selrow < G.list_top)
        G.list_top = selrow > 0 && kind[selrow - 1] == 1 ? selrow - 1 : selrow;
    if (selrow >= G.list_top + h)
        G.list_top = selrow - h + 1;
    if (G.list_top > nr - h)
        G.list_top = nr - h > 0 ? nr - h : 0;
    if (G.list_top < 0)
        G.list_top = 0;
    for (r = 0; r < h && G.list_top + r < nr; r++) {
        int k = G.list_top + r, yy = y + 1 + r;
        if (kind[k] == 1) {
            tui_print(x + 2, yy, w - 4, STB(C_WARN), "%s", track_name(rows[k]));
        } else if (kind[k] == 0) {
            int c = rows[k] == G.sel;
            if (c) {
                tui_fill(x + 1, yy, w - 2, 1, TS(C_DEFAULT, C_SELECT, 0));
                tui_accent(x + 1, yy, G.focus == G_LIST ? C_INFO : C_DIM, C_SELECT);
            }
            tui_print(x + 3, yy, w - 5, TS(c ? C_BRIGHT : C_TEXT, c ? C_SELECT : C_DEFAULT, c ? TA_BOLD : 0), "%s",
                      g_top[rows[k]].title);
            tui_region(x + 1, yy, w - 2, 1, GR_TOPIC + rows[k]);
        }
    }
    tui_scrollbar(x + w - 1, y + 1, h, nr, G.list_top, h);
}

static void draw_text(int x, int y, int w, int h)
{
    static const char *const depth[] = { N_("essentials"), N_("standard"), N_("in depth") };
    const topic *t = &g_top[G.sel];
    int tx = x + 3, i, total, th;

    tui_box(x, y, w, h, G.focus == G_TEXT ? STB(C_INFO) : ST(C_BORDER), t->title);
    tui_region(x, y, w, h, GR_TEXT);
    tx += tui_print(tx, y + 1, w - (tx - x) - 2, ST(C_DIM), "%s ", _("depth:"));
    for (i = 0; i < 3; i++) {
        int cw = tui_print(tx, y + 1, x + w - tx - 2,
                           i + 1 == G.detail ? TS(16, C_INFO, TA_BOLD) : TS(C_DIM, C_PANEL, 0), " %d %s ", i + 1,
                           _(depth[i]));
        tui_region(tx, y + 1, cw, 1, GR_DEPTH + i + 1);
        tx += cw + 1;
    }
    th = h - 4 - (t->nlabs ? 2 : 0);
    G.text_rows = th;
    tui_clip_push(x + 3, y + 3, w - 6, th);
    total = nl_md_draw(x + 3, y + 3, w - 6, th, t->text, &G.scroll, G.detail);
    tui_clip_pop();
    tui_scrollbar(x + w - 1, y + 3, th, total, G.scroll, th);
    if (t->nlabs) {
        tx = x + 3;
        tui_hline(x + 1, y + h - 3, w - 2, ST(C_FAINT), "┄");
        tx += tui_print(tx, y + h - 2, w - 6, STB(C_OK), "%s ", _("Labs:"));
        for (i = 0; i < t->nlabs && tx < x + w - 10; i++) {
            int cw = tui_print(tx, y + h - 2, x + w - tx - 2, ST(C_TEXT), T_KEY " %c " T_RESET " %s", 'a' + i,
                               t->labs[i]);
            tui_region(tx, y + h - 2, cw, 1, TUI_REGION_KEY + 'a' + i);
            tx += cw + 3;
        }
    }
}

void nl_guide_draw(void)
{
    int Wd = tui_width(), H = tui_height(), lw;

    guide_filter();
    lw = Wd > 140 ? 44 : Wd > 120 ? 40 : Wd > 90 ? 32 : 28;
    if (Wd < 80) {
        /* one pane at a time */
        if (G.focus == G_LIST || !G.nvis)
            draw_list(0, 0, Wd, H - 1);
        else
            draw_text(0, 0, Wd, H - 1);
    } else {
        draw_list(0, 0, lw, H - 1);
        if (G.nvis)
            draw_text(lw, 0, Wd - lw, H - 1);
        else
            tui_box(lw, 0, Wd - lw, H - 1, ST(C_BORDER), NULL);
    }
    tui_fill(0, H - 1, Wd, 1, TS(C_DIM, C_PANEL, 0));
    if (G.filtering || G.filter[0]) {
        int px = 1, iw;
        char count[64];

        snprintf(count, sizeof(count), "%d/%d", G.nvis, g_ntop);
        px += tui_print(px, H - 1, Wd - 2, TS(C_INFO, C_PANEL, TA_BOLD), "%s ", _("search:"));
        iw = Wd - px - tui_text_width(count) - 30;
        if (iw > 40)
            iw = 40;
        if (iw < 8)
            iw = 8;
        nl_ui_input(px, H - 1, iw, G.filter, G.fcur, TS(C_BRIGHT, C_SELECT, 0), G.filtering, NULL);
        px += iw + 2;
        px += tui_print(px, H - 1, Wd - px - 1, TS(G.nvis ? C_OK : C_ERR, C_PANEL, TA_BOLD), "%s", count) + 2;
        if (G.filtering) {
            static const tui_keyhint k[] = { { "Enter", N_("keep"), 0 }, { "Esc", N_("clear"), 0 } };
            tui_keyhint kk[2] = { k[0], k[1] };
            kk[0].label = _(k[0].label);
            kk[1].label = _(k[1].label);
            tui_keyhints(px, H - 1, Wd - px - 1, TS(C_DIM, C_PANEL, 0), kk, 2);
        } else {
            tui_print(px, H - 1, Wd - px - 1, TS(C_DIM, C_PANEL, 0), "%s", _("Esc clears the search"));
        }
    } else {
        tui_keyhint k[8];
        int n = 0;
        k[n].key = "↑ ↓"; k[n].label = _("topic"); k[n++].code = 0;
        k[n].key = "→"; k[n].label = _("read"); k[n++].code = 0;
        k[n].key = "PgUp PgDn"; k[n].label = _("scroll"); k[n++].code = 0;
        k[n].key = "1 2 3"; k[n].label = _("depth"); k[n++].code = 0;
        if (G.nvis && g_top[G.sel].nlabs) {
            k[n].key = "a b c"; k[n].label = _("run a lab"); k[n++].code = 0;
        }
        k[n].key = "/"; k[n].label = _("search"); k[n++].code = '/';
        k[n].key = "Esc"; k[n].label = _("back"); k[n++].code = NK_ESC;
        tui_keyhints(1, H - 1, Wd - 2, TS(C_DIM, C_PANEL, 0), k, n);
    }
}

static void guide_frame(void)
{
    if (!tui_frame_begin())
        return;
    if (tui_width() < 40 || tui_height() < 10)
        tui_too_small(40, 10);
    else
        nl_guide_draw();
    tui_frame_end();
}

static void select_vis(int idx)
{
    if (!G.nvis)
        return;
    if (idx < 0)
        idx = 0;
    if (idx >= G.nvis)
        idx = G.nvis - 1;
    if (G.vis[idx] != G.sel) {
        G.sel = G.vis[idx];
        G.scroll = 0;
    }
    G.cur = idx;
}

/* Returns 1 when the guide is closed */
int nl_guide_key(int k)
{
    int page = G.text_rows > 4 ? G.text_rows - 2 : 4;

    guide_filter();
    if (k == TK_CTRL('l')) {
        tui_redraw();
        return 0;
    }
    if (k == NK_MOUSE) {
        const tui_mouse_ev *m = tui_last_mouse();
        int id = tui_region_at(m->x, m->y), key = tui_click_key(m);

        if (m->button == TUI_MB_WHEEL_UP || m->button == TUI_MB_WHEEL_DOWN) {
            int d = m->button == TUI_MB_WHEEL_UP ? -3 : 3;
            if (id == GR_LIST || (id >= GR_TOPIC && id < GR_TOPIC + 999))
                select_vis(G.cur + (d > 0 ? 1 : -1));
            else
                G.scroll = G.scroll + d < 0 ? 0 : G.scroll + d;
            return 0;
        }
        if (m->button != TUI_MB_LEFT)
            return 0;
        if (key != TK_NONE)
            return nl_guide_key(key);
        if (id >= GR_DEPTH + 1 && id <= GR_DEPTH + 3) {
            G.detail = id - GR_DEPTH;
        } else if (id >= GR_TOPIC && id < GR_TOPIC + 999) {
            int i;
            for (i = 0; i < G.nvis; i++)
                if (G.vis[i] == id - GR_TOPIC)
                    select_vis(i);
            G.focus = G_LIST;
        } else if (id == GR_TEXT) {
            G.focus = G_TEXT;
        } else if (id == GR_LIST) {
            G.focus = G_LIST;
        }
        return 0;
    }
    if (G.filtering) {
        if (k == NK_ENTER) {
            G.filtering = 0;
        } else if (k == NK_ESC) {
            G.filtering = 0;
            G.filter[0] = '\0';
        } else if (k == NK_DOWN || k == NK_UP) {
            select_vis(G.cur + (k == NK_DOWN ? 1 : -1));
        } else {
            nl_line_edit(G.filter, sizeof(G.filter), &G.fcur, k);
            guide_filter();
        }
        return 0;
    }
    if (k == NK_ESC || k == 'q') {
        if (G.filter[0]) {
            G.filter[0] = '\0';
            return 0;
        }
        if (G.focus == G_TEXT && tui_width() < 80) {
            G.focus = G_LIST;               /* one pane: back to the list first */
            return 0;
        }
        return 1;
    }
    if (!G.nvis) {
        if (k == '/')
            G.filtering = 1;
        return 0;
    }
    if (k >= '1' && k <= '3')                       G.detail = k - '0';
    else if (k == '/')                              { G.filtering = 1; G.fcur = (int)strlen(G.filter); }
    else if (k == NK_TAB || k == NK_BTAB)           G.focus = !G.focus;
    else if (k == NK_RIGHT || k == NK_ENTER)        G.focus = G_TEXT;
    else if (k == NK_LEFT)                          G.focus = G_LIST;
    else if (k == NK_PGDN || k == ' ')              G.scroll += page;
    else if (k == NK_PGUP)                          G.scroll = G.scroll > page ? G.scroll - page : 0;
    else if (k >= 'a' && k < 'a' + g_top[G.sel].nlabs)
        run_lab(g_top[G.sel].labs[k - 'a']);
    else if (G.focus == G_TEXT && k == NK_DOWN)     G.scroll++;
    else if (G.focus == G_TEXT && k == NK_UP)       G.scroll = G.scroll > 0 ? G.scroll - 1 : 0;
    else if (G.focus == G_TEXT && k == NK_HOME)     G.scroll = 0;
    else if (G.focus == G_TEXT && k == NK_END)      G.scroll = 1 << 30;     /* clamped when drawn */
    else if (k == NK_DOWN)                          select_vis(G.cur + 1);
    else if (k == NK_UP)                            select_vis(G.cur - 1);
    else if (k == NK_HOME)                          select_vis(0);
    else if (k == NK_END)                           select_vis(G.nvis - 1);
    return 0;
}

int nl_guide_count(void)
{
    if (!g_ntop)
        load_topics();
    return g_ntop;
}

/* Loads the topics and resets the screen; -1 if there is no guide at all */
int nl_guide_begin(const char *name)
{
    int sel;

    if (!g_ntop)
        load_topics();
    if (g_ntop == 0) {
        fprintf(stderr, "hoplab: %s %s/guide\n", _("no guide found in"), nl_home());
        return -1;
    }
    memset(&G, 0, sizeof(G));
    G.detail = 2;
    sel = find_topic(name);
    G.sel = sel < 0 ? 0 : sel;
    G.focus = sel < 0 ? G_LIST : G_TEXT;
    return sel;
}

int nl_guide(const char *name)
{
    int sel, k, i;

    if (!g_ntop)
        load_topics();
    if (name && g_ntop && find_topic(name) < 0) {
        fprintf(stderr, "hoplab: %s '%s'\n", _("no guide topic matches"), name);
        return 1;
    }
    if ((sel = nl_guide_begin(name)) == -1 && g_ntop == 0)
        return 1;
    if (!tui_screen_ok()) {             /* piped: plain text */
        if (sel >= 0) {
            fputs(g_top[sel].text, stdout);
        } else {
            int last = -1;
            for (i = 0; i < g_ntop; i++) {
                if (g_top[i].level != last) {
                    last = g_top[i].level;
                    tui_fprintf(stdout, "\n" T_BOLD "%s" T_RESET "\n", track_name(last));
                }
                tui_fprintf(stdout, "  " T_INFO "%-28.*s" T_RESET " %s\n", (int)strlen(g_top[i].name) - 3,
                            g_top[i].name, g_top[i].title);
            }
        }
        return 0;
    }
    tui_enable_mouse(1);
    if (!tui_init())
        return 1;
    tui_set_title("hoplab — guide");
    for (;;) {
        if (tui_should_quit())
            break;
        guide_frame();
        tui_wait(-1, 250);
        while ((k = nl_key()) >= 0)
            if (nl_guide_key(k)) {
                tui_shutdown();
                return 0;
            }
    }
    tui_shutdown();
    return 0;
}
