/*
 * ui.c - The interactive interface of a running lab: topology map with
 *        packets in flight, node inspector, event log, packet list with
 *        dissection and hex dump, sequence diagram, graphs, guide, and a
 *        command line. One code path serves `run`, `node` and `monitor`,
 *        and `snapshot` draws the same screen off-screen.
 */
#include "nl_int.h"
#include "rdt.h"

#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { F_MAP, F_NODE, F_BOTTOM, F_COUNT };
enum { B_LOG, B_PACKETS, B_SEQ, B_GRAPHS, B_GUIDE, B_COUNT };

/* clickable regions of this screen (tui_region ids) */
enum { R_MAP = 1, R_NODEP, R_BOTTOM, R_HELP, R_BTAB = 100, R_NTAB = 200, R_NODE_AT = 300, R_PKT_ROW = 1000 };

#define MAX_PKT_ROWS 200

int nl_offscreen;

static struct {
    int      focus, zoom;
    int      upper;                     /* compact layout: the panel shown above the bottom one */
    int      sel;                       /* selected node */
    int      node_tab, node_scroll;
    int      btab;
    int      log_off;                   /* lines scrolled back from the tail */
    int      log_only_node;
    uint64_t pkt_sel;                   /* selected capture (0 = follow the newest) */
    uint64_t pkt_row[MAX_PKT_ROWS];     /* capture shown on each row of the list */
    int      pkt_detail, field_sel;
    int      guide_scroll;
    int      autoskip;
    int      help;
    int      cmd_active, cmd_cursor;
    char     cmd[256], status[200];
    long long status_until;
    int      status_err;
    char     hist[16][256];
    int      nhist, hist_pos;
    int      note_idx;                  /* next note to announce */
    int      cur_note;
    int      quit;
} U;

#define ST(fg)        TS(fg, C_DEFAULT, 0)
#define STB(fg)       TS(fg, C_DEFAULT, TA_BOLD)

/* ------------------------------------------------------------------ */
/* Keyboard                                                           */
/* ------------------------------------------------------------------ */

int nl_key(void)
{
    return tui_key();
}

static int is_cont(char c)
{
    return ((unsigned char)c & 0xC0) == 0x80;
}

int nl_line_edit(char *buf, size_t size, int *cursor, int key)
{
    size_t len = strlen(buf);
    int cur = *cursor < 0 ? 0 : *cursor > (int)len ? (int)len : *cursor;
    char enc[5];
    int el;

    while (cur > 0 && cur < (int)len && is_cont(buf[cur]))
        cur--;                              /* always on the first byte of a character */
    if (key == NK_LEFT) {
        if (cur > 0)
            while (--cur > 0 && is_cont(buf[cur]))
                ;
    } else if (key == NK_RIGHT) {
        if (cur < (int)len)
            while (++cur < (int)len && is_cont(buf[cur]))
                ;
    } else if (key == NK_HOME || key == TK_CTRL('a')) {
        cur = 0;
    } else if (key == NK_END || key == TK_CTRL('e')) {
        cur = (int)len;
    } else if (key == NK_BACKSPACE) {
        int start = cur;
        if (start > 0)
            while (--start > 0 && is_cont(buf[start]))
                ;
        memmove(buf + start, buf + cur, len - (size_t)cur + 1);
        cur = start;
    } else if (key == NK_DEL) {
        int end = cur;
        if (end < (int)len)
            while (++end < (int)len && is_cont(buf[end]))
                ;
        memmove(buf + cur, buf + end, len - (size_t)end + 1);
    } else if (key == TK_CTRL('u')) {
        buf[0] = '\0';
        cur = 0;
    } else if (key == TK_CTRL('k')) {
        buf[cur] = '\0';
    } else if (key == TK_CTRL('w')) {
        int start = cur;
        while (start > 0 && buf[start - 1] == ' ')
            start--;
        while (start > 0 && buf[start - 1] != ' ')
            start--;
        memmove(buf + start, buf + cur, len - (size_t)cur + 1);
        cur = start;
    } else if ((el = tui_key_utf8(key, enc)) > 0) {
        if (len + (size_t)el < size) {      /* a character goes in whole or not at all */
            memmove(buf + cur + el, buf + cur, len - (size_t)cur + 1);
            memcpy(buf + cur, enc, (size_t)el);
            cur += el;
        }
    } else {
        return 0;
    }
    *cursor = cur;
    return 1;
}

/* Columns taken by the first n bytes of s */
static int cols_before(const char *s, int n)
{
    char tmp[512];

    if (n <= 0)
        return 0;
    if (n >= (int)sizeof(tmp))
        n = (int)sizeof(tmp) - 1;
    memcpy(tmp, s, (size_t)n);
    tmp[n] = '\0';
    return tui_text_width(tmp);
}

void nl_ui_input(int x, int y, int w, const char *buf, int cursor, tstyle st, int focused, const char *placeholder)
{
    int cc = cols_before(buf, cursor), first = 0, col = 0, len = (int)strlen(buf);
    const char *s = buf;
    char ch[5] = " ";

    if (w <= 0)
        return;
    tui_fill(x, y, w, 1, st);
    if (!buf[0] && placeholder && !focused) {
        tui_print(x, y, w, TS(C_FAINT, st.bg, TA_ITALIC), "%s", placeholder);
        return;
    }
    /* scroll sideways to keep the cursor in view */
    if (cc > w - 1)
        first = cc - (w - 1);
    while (*s) {
        int n = 1, cw;
        char g[5];
        while (n < 4 && is_cont(s[n]))
            n++;
        memcpy(g, s, (size_t)n);
        g[n] = '\0';
        cw = tui_text_width(g);
        if (col >= first && col - first + cw <= w)
            tui_put(x + col - first, y, st, g);
        col += cw;
        s += n;
    }
    if (first > 0)
        tui_put(x, y, TS(C_DIM, st.bg, 0), "…");
    if (!focused)
        return;
    if (cursor < len) {
        int n = 1;
        while (n < 4 && cursor + n < len && is_cont(buf[cursor + n]))
            n++;
        memcpy(ch, buf + cursor, (size_t)n);
        ch[n] = '\0';
    }
    tui_put(x + cc - first, y, TS(16, C_BRIGHT, 0), ch);
}

/* Key names for `snapshot --keys`: one character, or Up Down Left Right
 * PgUp PgDn Home End Enter Esc Tab BTab Space Del Backspace F1, C-x */
int nl_key_name(const char *tok)
{
    static const struct { const char *name; int key; } names[] = {
        { "Up", NK_UP }, { "Down", NK_DOWN }, { "Left", NK_LEFT }, { "Right", NK_RIGHT },
        { "PgUp", NK_PGUP }, { "PgDn", NK_PGDN }, { "PageUp", NK_PGUP }, { "PageDown", NK_PGDN },
        { "Home", NK_HOME }, { "End", NK_END }, { "Enter", NK_ENTER }, { "Esc", NK_ESC }, { "Escape", NK_ESC },
        { "Tab", NK_TAB }, { "BTab", NK_BTAB }, { "Space", ' ' }, { "Del", NK_DEL }, { "Backspace", NK_BACKSPACE },
        { "BSpace", NK_BACKSPACE }, { "F1", NK_F1 },
    };
    size_t i;
    tui_mouse_ev m;
    int used;

    if (!tok || !*tok)
        return TK_NONE;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (strcmp(tok, names[i].name) == 0)
            return names[i].key;
    if (tok[0] == 'C' && tok[1] == '-' && tok[2] && !tok[3])
        return TK_CTRL(tok[2]);
    i = strlen(tok);
    {
        int k = tui_key_parse((const unsigned char *)tok, (int)i, &used, &m);
        return used == (int)i && k != TK_MORE ? k : TK_NONE;
    }
}

/* ------------------------------------------------------------------ */
/* Helpers for module panels                                          */
/* ------------------------------------------------------------------ */

int nl_ui_kv(int x, int y, int w, const char *label, const char *fmt, ...)
{
    char val[300];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(val, sizeof(val), fmt, ap);
    va_end(ap);
    tui_print(x, y, w, ST(C_TEXT), T_DIM "%s" T_RESET "  %s", label, val);
    return 1;
}

int nl_ui_wrap(int x, int y, int w, int maxh, tstyle base, const char *text)
{
    return tui_print_wrapped(x, y, w, maxh, base, text);
}

void nl_ui_graph(int x, int y, int w, int h, const nl_series *s, short color, const char *title)
{
    static const char *const lv[] = { " ", "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█" };
    double vmin = 0, vmax = 1, last = 0;
    nl_time t0, t1;
    int gw = w - 8, gh = h - 1, i, c;
    float col[512];

    if (h < 3 || gw < 8)
        return;
    if (gw > 512)
        gw = 512;
    if (!s || s->n == 0) {
        tui_print(x, y, w, ST(C_DIM), "%s  " T_DIM "%s", title ? title : "", _("(no data yet)"));
        return;
    }
    t0 = s->t[s->head];
    t1 = s->t[(s->head + s->n - 1) % NL_SERIES_LEN];
    if (t1 <= t0)
        t1 = t0 + 1;
    for (c = 0; c < gw; c++)
        col[c] = -1;
    for (i = 0; i < s->n; i++) {
        int k = (s->head + i) % NL_SERIES_LEN;
        double v = s->v[k];

        c = (int)((double)(s->t[k] - t0) / (double)(t1 - t0) * (gw - 1));
        if (c < 0) c = 0;
        if (c >= gw) c = gw - 1;
        if (v > col[c])
            col[c] = (float)v;
        if (v > vmax)
            vmax = v;
        last = v;
    }
    for (c = 1; c < gw; c++)
        if (col[c] < 0)
            col[c] = col[c - 1];
    tui_print(x, y, w, ST(C_TEXT), "%s%s" T_RESET "  " T_BOLD "%.4g" T_RESET T_DIM "   %s … %s",
              color == C_ACK ? T_ACK : color == C_OK ? T_OK : color == C_WARN ? T_WARN : T_DATA,
              title ? title : s->name, last, nl_time_str(t0), nl_time_str(t1));
    tui_print(x, y + 1, 7, ST(C_FAINT), "%6.4g", vmax);
    tui_print(x, y + gh, 7, ST(C_FAINT), "%6.4g", vmin);
    tui_vline(x + 7, y + 1, gh, ST(C_FAINT), "│");
    for (c = 0; c < gw; c++) {
        double f = col[c] < 0 ? 0 : (col[c] - vmin) / (vmax - vmin) * gh;
        int r;

        for (r = 0; r < gh; r++) {
            double cell = f - r;
            int e = cell >= 1 ? 8 : cell <= 0 ? 0 : (int)(cell * 8);
            tui_put(x + 8 + c, y + gh - r, TS(color, C_DEFAULT, 0), r == 0 && e == 0 ? "▁" : lv[e]);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Time                                                               */
/* ------------------------------------------------------------------ */

static nl_time min_flight(void)
{
    return (nl_time)(350000.0 * W.speed);       /* at least ~0.35 s on screen */
}

static int cap_active(const nl_cap *c)
{
    nl_time end = c->t1 > c->t0 + min_flight() ? c->t1 : c->t0 + min_flight();
    return c->fate != NL_FATE_QDROP && c->fate != NL_FATE_DOWN && W.now >= c->t0 && W.now <= end;
}

static int flights_active(void)
{
    uint64_t s;

    for (s = W.cap_seq > 96 ? W.cap_seq - 96 : 1; s < W.cap_seq; s++) {
        const nl_cap *c = nl_cap_get(s);
        if (c && cap_active(c))
            return 1;
    }
    return 0;
}

/* Slow enough for a frame to take about a second to cross a link */
static double auto_speed(void)
{
    double sum = 0;
    int i;

    if (W.nlinks == 0)
        return 1.0;
    for (i = 0; i < W.nlinks; i++) {
        const nl_linkcfg *c = &W.links[i].cfg;
        sum += (double)c->delay + (c->bw > 0 ? 8000.0 * 1e6 / c->bw : 0);
    }
    sum = sum / W.nlinks / 900000.0;
    return sum > 1.0 ? 1.0 : sum < 1e-4 ? 1e-4 : sum;
}

static void announce_notes(void)
{
    while (U.note_idx < W.nnotes && W.notes[U.note_idx].t <= W.now) {
        nl_log(NULL, NL_L_SIM, 1, 0, T_TIME "▸ " T_RESET T_BOLD "%s", W.notes[U.note_idx].text);
        U.cur_note = U.note_idx++;
    }
}

static void advance(double real_ms)
{
    nl_time target;

    announce_notes();
    if (W.paused || W.waiting)
        return;
    target = W.now + (nl_time)(real_ms * 1000.0 * W.speed);
    if (U.autoskip && W.mode == NL_MODE_RUN && !flights_active()) {
        nl_time next = nl_next_event();
        nl_time note = U.note_idx < W.nnotes ? W.notes[U.note_idx].t : -1;

        if (note >= 0 && (next < 0 || note < next))
            next = note;
        if (next > target)
            target = next;              /* nothing is moving: jump to the next event */
    }
    nl_step(target);
}

/* "12.345 ms" below ten seconds, "123.4567 s" after: fixed width, no jitter */
static const char *clock_str(nl_time t)
{
    static char b[32];

    if (t < NL_SEC(10))
        snprintf(b, sizeof(b), "%9.3f ms", t / 1000.0);
    else
        snprintf(b, sizeof(b), "%10.4f s", t / 1e6);
    return b;
}

/* ------------------------------------------------------------------ */
/* Map                                                                */
/* ------------------------------------------------------------------ */

static short node_color(const nl_node *n)
{
    return !n->up ? C_ERR : n->kind == NL_ROUTER ? C_ACK : n->kind == NL_SWITCH ? C_WARN : C_DATA;
}

static const char *node_glyph(const nl_node *n)
{
    return !n->up ? "✗" : n->kind == NL_ROUTER ? "◆" : n->kind == NL_SWITCH ? "▣" : "●";
}

static const char *kind_name(const nl_node *n)
{
    return n->kind == NL_ROUTER ? _("router") : n->kind == NL_SWITCH ? _("switch") : _("host");
}

static void node_xy(const nl_node *n, int x, int y, int w, int h, int *cx, int *cy)
{
    *cx = x + 4 + (int)(n->x / 100.0 * (w - 9) + 0.5);
    *cy = y + 1 + (int)(n->y / 100.0 * (h - 3) + 0.5);
}

static void draw_line(int x0, int y0, int x1, int y1, tstyle st)
{
    int dx = abs(x1 - x0), dy = abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx - dy, px = x0, py = y0;

    for (;;) {
        int e2 = 2 * err, nx = px, ny = py;
        const char *g;

        if (px == x1 && py == y1)
            break;
        if (e2 > -dy) { err -= dy; nx += sx; }
        if (e2 < dx)  { err += dx; ny += sy; }
        g = ny == py ? "─" : nx == px ? "│" : (sx == sy ? "╲" : "╱");
        if (px != x0 || py != y0)
            tui_put(px, py, st, g);
        px = nx;
        py = ny;
    }
}

/* Arrow that tells which way a frame moves */
static const char *dir_arrow(int ax, int ay, int bx, int by)
{
    if (abs(bx - ax) >= 2 * abs(by - ay))
        return bx >= ax ? "▸" : "◂";
    return by >= ay ? "▾" : "▴";
}

/* which cells of the map are taken: node chips, their addresses and the
   queue badges first, then the packets, newest first, so that a label never
   covers a node or another label */
static unsigned char *g_occ;
static int g_occ_x, g_occ_y, g_occ_w, g_occ_h;

static void occ_reset(int x, int y, int w, int h)
{
    static int cap;

    if (w * h > cap) {
        unsigned char *n = realloc(g_occ, (size_t)w * h);
        if (!n)
            return;
        g_occ = n;
        cap = w * h;
    }
    g_occ_x = x, g_occ_y = y, g_occ_w = w, g_occ_h = h;
    if (g_occ)
        memset(g_occ, 0, (size_t)w * h);
}

static int occ_cell(int x, int y)
{
    x -= g_occ_x, y -= g_occ_y;
    return g_occ && x >= 0 && y >= 0 && x < g_occ_w && y < g_occ_h ? y * g_occ_w + x : -1;
}

static int occ_free(int x, int y, int w)
{
    int i, c;

    for (i = 0; i < w; i++)
        if ((c = occ_cell(x + i, y)) >= 0 && g_occ[c])
            return 0;
    return 1;
}

static void occ_mark(int x, int y, int w)
{
    int i, c;

    for (i = 0; i < w; i++)
        if ((c = occ_cell(x + i, y)) >= 0)
            g_occ[c] = 1;
}

/* the chip of a node on the map: " ● name " centred on its position */
static void node_chip(const nl_node *n, int ix, int iy, int iw, int ih, int *x0, int *cy, int *w)
{
    int cx, len = tui_text_width(n->name);

    node_xy(n, ix, iy, iw, ih, &cx, cy);
    *x0 = cx - len / 2 - 2;
    *w = len + 4;
}

static void draw_map(int x, int y, int w, int h)
{
    int ix = x + 1, iy = y + 1, iw = w - 2, ih = h - 2, i, focused = U.focus == F_MAP;
    uint64_t s;

    tui_box(x, y, w, h, focused ? STB(C_INFO) : ST(C_BORDER), _("Network"));
    tui_region(x, y, w, h, R_MAP);
    if (iw < 12 || ih < 4)
        return;
    tui_clip_push(ix, iy, iw, ih);
    if (W.waiting) {
        char who[200];
        if (W.mon_listen >= 0) {
            nl_net_missing(who, sizeof(who));
            tui_print(ix + 1, iy + ih - 1, iw - 2, STB(C_WARN), "◷ %s %s — %s", _("waiting for:"), who,
                      _("Enter starts anyway"));
        } else {
            tui_print(ix + 1, iy + ih - 1, iw - 2, STB(C_WARN), "◷ %s — %s",
                      _("waiting for the monitor to start the lab"), _("Enter starts now"));
        }
        ih -= 1;
    } else if (U.cur_note >= 0 && U.cur_note < W.nnotes && ih > 8) {
        int rows = tui_print_wrapped(0, 0, iw - 4, 0, ST(C_TEXT), W.notes[U.cur_note].text);
        if (rows > 3)
            rows = 3;
        tui_hline(ix, iy + ih - rows - 1, iw, ST(C_FAINT), "┄");
        tui_put(ix + 1, iy + ih - rows, STB(C_TIME), "▸");
        tui_print_wrapped(ix + 3, iy + ih - rows, iw - 4, rows, ST(C_BRIGHT), W.notes[U.cur_note].text);
        ih -= rows + 1;
    }
    /* legend, top right, under anything drawn later */
    if (iw >= 44 && ih >= 6)
        tui_print_right(ix, iy, iw - 1, ST(C_FAINT), T_DATA "●" T_RESET " %s  " T_ACK "◆" T_RESET " %s  " T_WARN
                        "▣" T_RESET " %s", _("host"), _("router"), _("switch"));

    occ_reset(ix, iy, iw, ih);
    for (i = 0; i < W.nnodes; i++) {
        int x0, cy, cw;
        node_chip(&W.nodes[i], ix, iy, iw, ih, &x0, &cy, &cw);
        occ_mark(x0, cy, cw + (W.nodes[i].role[0] ? (int)strlen(W.nodes[i].role) + 2 : 0));
        if (W.detail >= 2)
            occ_mark(x0 + cw / 2 - 8, cy + 1, 16);
    }
    for (i = 0; i < W.nlinks; i++) {
        const nl_link *l = &W.links[i];
        int ax, ay, bx, by, sel = l->n[0]->idx == U.sel || l->n[1]->idx == U.sel, d;

        node_xy(l->n[0], ix, iy, iw, ih, &ax, &ay);
        node_xy(l->n[1], ix, iy, iw, ih, &bx, &by);
        draw_line(ax, ay, bx, by, ST(!l->up ? C_ERR : sel ? C_DIM : C_FAINT));
        if (!l->up)
            tui_put((ax + bx) / 2, (ay + by) / 2, STB(C_ERR), "✗");
        for (d = 0; d < 2 && W.detail >= 2; d++)
            if (nl_link_backlog(l, d) > 0) {
                int qx = d ? bx + (ax - bx) / 5 : ax + (bx - ax) / 5;
                int qy = d ? by + (ay - by) / 5 : ay + (by - ay) / 5;
                occ_mark(qx - 1, qy, tui_print(qx, qy, 6, TS(16, C_WARN_BG, TA_BOLD), "%d", nl_link_backlog(l, d)) + 2);
            }
        if (W.detail >= 3 && W.nlinks <= 12)
            tui_print((ax + bx) / 2 - 5, (ay + by) / 2 + (ay == by ? 1 : 0), 22, ST(C_FAINT), "%s %s",
                      nl_rate_str(l->cfg.bw), nl_time_str(l->cfg.delay));
    }

    for (s = W.cap_seq - 1; s >= 1 && s + 96 >= W.cap_seq; s--) {
        const nl_cap *c = nl_cap_get(s);
        const nl_link *l;
        int ax, ay, bx, by, px, py, lost, horiz, lw;
        double p;
        char lab[32];
        tstyle st;

        if (!c || !cap_active(c) || c->link >= W.nlinks)
            continue;
        l = &W.links[c->link];
        node_xy(l->n[c->dir], ix, iy, iw, ih, &ax, &ay);
        node_xy(l->n[!c->dir], ix, iy, iw, ih, &bx, &by);
        p = c->t1 > c->t0 ? (double)(W.now - c->t0) / (double)(c->t1 - c->t0) : 1.0;
        if (p > 1.0)
            p = 1.0;
        lost = c->fate == NL_FATE_LOST || c->fate == NL_FATE_FCS;
        if (lost && p > c->fate_pos)
            p = c->fate_pos;
        horiz = abs(bx - ax) >= 2 * abs(by - ay);
        st = TS(16, c->color > 0 ? c->color : C_DIM, TA_BOLD);
        if (lost && (double)(W.now - c->t0) / (double)(c->t1 - c->t0 + 1) >= c->fate_pos) {
            snprintf(lab, sizeof(lab), "✗%s", c->proto);
            st = TS(231, C_ERR_BG, TA_BOLD);
        } else {
            snprintf(lab, sizeof(lab), "%s%s%s", c->fate == NL_FATE_CORRUPT ? "↯" : c->fate == NL_FATE_FIXED ? "✓" : "",
                     c->proto, dir_arrow(ax, ay, bx, by));
            if (c->fate == NL_FATE_CORRUPT)
                st = TS(231, C_ERR_BG, TA_BOLD);
        }
        lw = tui_text_width(lab);
        px = ax + (int)((bx - ax) * p + 0.5) - lw / 2;
        py = ay + (int)((by - ay) * p + 0.5) - (horiz && c->dir ? 1 : 0);     /* the way back runs above the line */
        if (!horiz && c->dir)
            px += 3;
        if (horiz) {                    /* between the two chips, not over them */
            int x0a, x0b, cwa, cwb, cy, lo, hi;
            node_chip(l->n[0], ix, iy, iw, ih, &x0a, &cy, &cwa);
            node_chip(l->n[1], ix, iy, iw, ih, &x0b, &cy, &cwb);
            if (x0a > x0b) {
                int t = x0a; x0a = x0b; x0b = t;
                t = cwa; cwa = cwb; cwb = t;
            }
            lo = x0a + cwa;
            hi = x0b - lw;
            if (lo <= hi)
                px = px < lo ? lo : px > hi ? hi : px;
        }
        if (!occ_free(px, py, lw))
            continue;                   /* a newer packet is there already */
        occ_mark(px - 1, py, lw + 2);  /* and a column of air on each side */
        tui_print(px, py, lw, st, "%s", lab);
    }

    for (i = 0; i < W.nnodes; i++) {
        const nl_node *n = &W.nodes[i];
        int cx, cy, len = tui_text_width(n->name), sel = i == U.sel;
        short col = node_color(n);
        tstyle st = sel ? TS(16, col, TA_BOLD) : TS(col, C_PANEL, n->local || W.mode == NL_MODE_MONITOR ? TA_BOLD : 0);

        node_xy(n, ix, iy, iw, ih, &cx, &cy);
        tui_print(cx - len / 2 - 2, cy, len + 4, st, " %s %s ", node_glyph(n), n->name);
        tui_region(cx - len / 2 - 2, cy, len + 4, 1, R_NODE_AT + i);
        if (n->role[0])
            tui_print(cx + len - len / 2 + 2, cy, 12, TS(231, 60, TA_BOLD), " %s ", n->role);
        if (W.detail >= 2 && n->kind != NL_SWITCH && nl_node_ip(n)) {
            tui_print(cx - 6, cy + 1, 16, ST(sel ? C_TEXT : C_DIM), "%s", nl_ip_str(nl_node_ip(n)));
        } else if (W.detail >= 2 && n->kind != NL_SWITCH && nl_ip6_enabled()) {
            nl_ip6 a6;
            if (nl_resolve6(n->name, &a6))
                tui_print(cx - 8, cy + 1, 24, ST(sel ? C_TEXT : C_DIM), "%s", nl_ip6_str(&a6));
        }
        if (!n->local && W.mode == NL_MODE_NODE)
            tui_print(cx - 4, cy - 1, 12, ST(C_FAINT), "%s", _("(remote)"));
    }
    tui_clip_pop();
}

/* ------------------------------------------------------------------ */
/* Node inspector                                                     */
/* ------------------------------------------------------------------ */

static int node_tabs(const nl_node *n, const char **names, int max)
{
    int k = 0, i;

    names[k++] = _("Node");
    names[k++] = n->kind == NL_SWITCH ? _("MAC table") : _("Routes");
    if (n->kind != NL_SWITCH)
        names[k++] = "ARP";
    names[k++] = _("Links");
    for (i = 0; i < n->nmod && k < max; i++)
        if (n->mod[i].m->panel)
            names[k++] = n->mod[i].m->name;
    return k;
}

static int tab_node(const nl_node *n, int x, int y, int w, int h)
{
    int row = 0, i, k;

    tui_print(x, y + row++, w, ST(C_TEXT), "%s%s " T_BOLD "%s" T_RESET "  " T_DIM "%s%s%s",
              n->kind == NL_ROUTER ? T_ACK : n->kind == NL_SWITCH ? T_WARN : T_DATA, node_glyph(n), n->name,
              kind_name(n), n->up ? "" : _(" — DOWN"), !n->local && W.mode != NL_MODE_RUN ? _(" — runs elsewhere") : "");
    row++;
    for (i = 0; i < n->nif && row < h; i++) {
        const nl_iface *f = &n->ifc[i];
        nl_node *peer = nl_if_peer(n, i, NULL);
        int ok = nl_if_usable(n, i);

        if (n->kind == NL_SWITCH)
            tui_print(x, y + row++, w, ST(C_TEXT), "%s%s" T_RESET " %-5s " T_DIM "↔" T_RESET " %-8s%s%s",
                      ok ? T_OK : T_ERR, ok ? "●" : "○", f->name, peer ? peer->name : "—",
                      f->blocked ? T_WARN " blocked" : "",
                      f->vlan == -1 ? T_INFO " trunk" : "");
        else
            tui_print(x, y + row++, w, ST(C_TEXT), "%s%s" T_RESET " %-5s " T_BOLD "%s/%d" T_RESET " " T_DIM "↔" T_RESET " %s",
                      ok ? T_OK : T_ERR, ok ? "●" : "○", f->name, f->ip ? nl_ip_str(f->ip) : "—", f->plen,
                      peer ? peer->name : "—");
        if (n->kind == NL_SWITCH && f->vlan > 0 && row <= h)
            tui_print(x + 28, y + row - 1, w - 28, ST(C_INFO), "vlan %d", f->vlan);
        if (W.detail >= 2 && row < h)
            tui_print(x, y + row++, w, ST(C_DIM), "        %s   rx %llu  tx %llu", nl_mac_str(f->mac),
                      (unsigned long long)f->rx, (unsigned long long)f->tx);
        for (k = 0; k < f->nip6 && row < h; k++) {
            if (W.detail < 2 && (nl_ip6_linklocal(&f->ip6[k].a) || nl_node_ip(n)))
                continue;               /* at detail 1 only what is needed to recognise the node */
            tui_print(x, y + row++, w, ST(C_TEXT), "        %s%s/%d" T_RESET " %s%s%s",
                      nl_ip6_linklocal(&f->ip6[k].a) ? T_DIM : T_BOLD, nl_ip6_str(&f->ip6[k].a), f->ip6[k].plen,
                      f->ip6[k].state == NL_A6_TENTATIVE ? T_WARN : f->ip6[k].state == NL_A6_DUPLICATE ? T_ERR : T_DIM,
                      f->ip6[k].state == NL_A6_TENTATIVE ? _("tentative (DAD)")
                      : f->ip6[k].state == NL_A6_DUPLICATE ? _("DUPLICATE") : "",
                      f->ip6[k].autoconf ? " SLAAC" : "");
        }
    }
    if (W.detail >= 2 && n->ncnt && row + 1 < h) {
        row++;
        tui_print(x, y + row++, w, STB(C_DIM), "%s", _("Counters"));
        for (i = 0; i < n->ncnt && row < h; i++)
            tui_print(x, y + row++, w, ST(C_TEXT), T_DIM "%-22s" T_RESET " %.10g", n->cnt[i].name, n->cnt[i].v);
    }
    return row;
}

static int tab_routes(const nl_node *n, int x, int y, int w, int h)
{
    int row = 0, i;

    if (n->kind == NL_SWITCH) {
        tui_print(x, y + row++, w, STB(C_DIM), "%-18s %-6s %-5s %s", "MAC", _("port"), "vlan", _("age"));
        for (i = 0; i < (int)(sizeof(n->fdb) / sizeof(n->fdb[0])) && row < h; i++) {
            const nl_fdb *e = &n->fdb[i];
            nl_node *peer;
            if (!e->used || e->port < 0)
                continue;
            peer = nl_if_peer(n, e->port, NULL);
            tui_print(x, y + row++, w, ST(C_TEXT), "%-18s %-6s %-5d %s  " T_DIM "%s", nl_mac_str(e->mac),
                      n->ifc[e->port].name, e->vlan, nl_time_str(W.now - e->seen), peer ? peer->name : "");
        }
        if (row == 1)
            tui_print(x, y + row++, w, ST(C_DIM), "%s", _("(empty: nothing learned yet)"));
        return row;
    }
    {
        /* columns as wide as their content; dev, metric and source are
         * dropped, in that order from the right, when the panel is narrow */
        int dw = tui_text_width(_("destination")), gw = tui_text_width(_("next hop")), devw = tui_text_width(_("dev")),
            show_dev, show_m, show_src;
        char dst[48], via[48];

        for (i = 0; i < n->nrt; i++) {
            const nl_route *r = &n->rt[i];
            int l;
            if (r->plen == 0)
                snprintf(dst, sizeof(dst), "default");
            else
                snprintf(dst, sizeof(dst), "%s/%d", nl_ip_str(r->dst), r->plen);
            l = (int)strlen(dst);
            dw = l > dw ? l : dw;
            l = tui_text_width(r->via6 ? nl_ip6_str(&r->gw6) : r->gw ? nl_ip_str(r->gw) : _("direct"));
            gw = l > gw ? l : gw;
            l = (int)strlen(n->ifc[r->ifx].name);
            devw = l > devw ? l : devw;
        }
        if (gw > 26)
            gw = 26;                    /* an IPv6 next hop (RFC 8950) is cut rather than push the rest out */
        show_src = dw + 1 + gw + 1 + devw + 1 + 3 + 1 + 9 <= w;
        show_m = dw + 1 + gw + 1 + devw + 1 + 3 <= w;
        show_dev = dw + 1 + gw + 1 + devw <= w;
        tui_print(x, y + row, w, STB(C_DIM), "%-*s %-*s", dw, _("destination"), gw, _("next hop"));
        if (show_dev)
            tui_print(x + dw + gw + 2, y + row, devw, STB(C_DIM), "%s", _("dev"));
        if (show_m)
            tui_print(x + dw + gw + devw + 3, y + row, 3, STB(C_DIM), "%3s", _("m"));
        if (show_src)
            tui_print(x + dw + gw + devw + 7, y + row, w - (dw + gw + devw + 7), STB(C_DIM), "%s", _("source"));
        row++;
        for (i = 0; i < n->nrt && row < h; i++) {
            const nl_route *r = &n->rt[i];
            int usable = nl_if_usable(n, r->ifx), fresh = W.now - r->since < NL_SEC(3) && r->proto > NL_RT_STATIC;
            tstyle st = ST(usable ? C_TEXT : C_FAINT);

            if (r->plen == 0)
                snprintf(dst, sizeof(dst), "default");
            else
                snprintf(dst, sizeof(dst), "%s/%d", nl_ip_str(r->dst), r->plen);
            snprintf(via, sizeof(via), "%s", r->via6 ? nl_ip6_str(&r->gw6) : r->gw ? nl_ip_str(r->gw) : _("direct"));
            tui_print(x, y + row, dw, fresh && usable ? STB(C_OK) : st, "%s", dst);
            tui_print(x + dw + 1, y + row, gw, r->gw || r->via6 ? st : ST(usable ? C_DIM : C_FAINT), "%s", via);
            if (show_dev)
                tui_print(x + dw + gw + 2, y + row, devw, st, "%s", n->ifc[r->ifx].name);
            if (show_m)
                tui_print(x + dw + gw + devw + 3, y + row, 3, st, "%3d", r->metric);
            if (show_src)
                tui_print(x + dw + gw + devw + 7, y + row, w - (dw + gw + devw + 7),
                          ST(!usable ? C_FAINT : r->proto == NL_RT_CONNECTED ? C_DIM : r->proto == NL_RT_STATIC ? C_INFO : C_ACK),
                          "%s", nl_route_proto_name(r->proto));
            row++;
        }
    }
    if (n->nrt6 && row + 1 < h) {
        row++;
        tui_print(x, y + row++, w, STB(C_DIM), "IPv6");
    }
    for (i = 0; i < n->nrt6 && row < h; i++) {
        const nl_route6 *r = &n->rt6[i];
        char dst[56];
        int usable = nl_if_usable(n, r->ifx) && !(r->expire && r->expire <= W.now);

        if (r->plen == 0)
            snprintf(dst, sizeof(dst), "default");
        else
            snprintf(dst, sizeof(dst), "%s/%d", nl_ip6_str(&r->dst), r->plen);
        tui_print(x, y + row++, w, ST(usable ? C_TEXT : C_FAINT), "%-20s %-5s %3d %s%s", dst,
                  n->ifc[r->ifx].name, r->metric,
                  r->proto == NL_RT_CONNECTED ? T_DIM : r->proto == NL_RT_STATIC ? T_INFO : T_ACK,
                  nl_route_proto_name(r->proto));
        /* a next hop is too long to share the line in a narrow panel */
        if (!nl_ip6_zero(&r->gw) && row < h) {
            if (w >= 78)
                tui_print(x + 44, y + row - 1, w - 44, ST(usable ? C_TEXT : C_FAINT), "%s %s", _("via"),
                          nl_ip6_str(&r->gw));
            else
                tui_print(x + 4, y + row++, w - 4, ST(C_DIM), "%s %s", _("via"), nl_ip6_str(&r->gw));
        }
    }
    return row;
}

static int tab_arp(const nl_node *n, int x, int y, int w, int h)
{
    int row = 0, i;

    tui_print(x, y + row++, w, STB(C_DIM), "%-16s %-18s %s", "IP", "MAC", _("state"));
    for (i = 0; i < (int)(sizeof(n->arp) / sizeof(n->arp[0])) && row < h; i++) {
        const nl_arp *e = &n->arp[i];
        if (!e->state)
            continue;
        if (e->state == 1)
            tui_print(x, y + row++, w, ST(C_TEXT), "%-16s " T_WARN "%-18s %s (%d)", nl_ip_str(e->ip), "?",
                      _("resolving"), e->nwait);
        else
            tui_print(x, y + row++, w, ST(e->expire > W.now ? C_TEXT : C_FAINT), "%-16s %-18s " T_DIM "%s %s",
                      nl_ip_str(e->ip), nl_mac_str(e->mac), _("expires in"),
                      nl_time_str(e->expire > W.now ? e->expire - W.now : 0));
    }
    if (row == 1)
        tui_print(x, y + row++, w, ST(C_DIM), "%s", _("(empty: no neighbor resolved yet)"));
    if (nl_ip6_enabled() && row + 2 < h) {
        static const char *const st[] = { "", N_("incomplete"), N_("reachable"), N_("stale"), N_("probe") };
        int shown = 0;

        row++;
        tui_print(x, y + row++, w, STB(C_DIM), "%s", _("IPv6 neighbors (NDP)"));
        for (i = 0; i < (int)(sizeof(n->nbr) / sizeof(n->nbr[0])) && row < h; i++) {
            const nl_nbr *e = &n->nbr[i];
            int state = e->state;

            if (!state)
                continue;
            if (state == NL_NBR_REACHABLE && W.now - e->confirmed > NL_SEC(30))
                state = NL_NBR_STALE;
            if (state < 0 || state > NL_NBR_PROBE)
                state = NL_NBR_STALE;
            shown++;
            tui_print(x, y + row++, w, ST(C_TEXT), "%-26s %-18s %s%s%s", nl_ip6_str(&e->ip),
                      state == NL_NBR_INCOMPLETE ? "?" : nl_mac_str(e->mac),
                      state == NL_NBR_REACHABLE ? T_OK : state == NL_NBR_INCOMPLETE ? T_WARN : T_DIM, _(st[state]),
                      e->router ? " R" : "");
        }
        if (!shown && row < h)
            tui_print(x, y + row++, w, ST(C_DIM), "%s", _("(empty: no neighbor resolved yet)"));
    }
    return row;
}

static int tab_links(const nl_node *n, int x, int y, int w, int h)
{
    int row = 0, i;

    for (i = 0; i < n->nif && row + 3 < h; i++) {
        const nl_iface *f = &n->ifc[i];
        const nl_link *l = f->link;
        const nl_linkdir *q;
        const nl_linkcfg *c;
        const nl_qdisc *qd;

        if (!l)
            continue;
        q = &l->d[f->end];
        c = &l->cfg;
        if (row)
            row++;
        tui_print(x, y + row++, w, ST(C_TEXT), T_BOLD "%s" T_RESET " → %s  %s%s%s", f->name, l->n[!f->end]->name,
                  l->up ? "" : T_CHIP_ERR " ", l->up ? "" : _("DOWN"), l->up ? "" : " ");
        tui_print(x, y + row++, w, ST(C_DIM), "  %s · %s %s · %s %.3g%% · MTU %d", nl_rate_str(c->bw), _("delay"),
                  nl_time_str(c->delay), _("loss"), c->loss * 100, c->mtu);
        if (c->ber > 0 || c->corrupt > 0 || strcmp(c->codec, "fcs"))
            tui_print(x, y + row++, w, ST(C_DIM), "  BER %.2g · %s %.3g%% · %s %s", c->ber, _("corrupt"),
                      c->corrupt * 100, _("code"), c->codec);
        tui_print(x, y + row, 10, ST(C_DIM), "  %s", _("queue"));
        {
            int backlog = nl_link_backlog(l, f->end), cap = q->qalloc ? q->qalloc : 1, bw = w - 24 > 6 ? w - 24 : 6;

            tui_bar(x + 9, y + row, bw, (double)backlog / cap, backlog * 10 > cap * 8 ? C_ERR : C_WARN);
            tui_print(x + 10 + bw, y + row++, w - 10 - bw, ST(C_TEXT), "%d/%d %s", backlog, q->qalloc, c->qdisc);
        }
        if (W.detail >= 2 && row < h)
            tui_print(x, y + row++, w, ST(C_DIM), "  tx %llu · %s %llu · %s %llu · %s %llu",
                      (unsigned long long)q->tx, _("lost"), (unsigned long long)q->lost, _("damaged"),
                      (unsigned long long)q->corrupted, _("queue drops"), (unsigned long long)q->qdrops);
        qd = nl_qdisc_find(c->qdisc);
        if (qd && qd->panel && q->qstate && row + 2 < h) {
            qd->panel(q->qstate, (nl_link *)l, f->end, x + 2, y + row, w - 2, 2);
            row += 2;
        }
    }
    return row;
}

static void draw_node(int x, int y, int w, int h)
{
    nl_node *n = nl_node_at(U.sel);
    const char *names[4 + NL_MAX_MODS];
    int ix = x + 2, iy = y + 1, iw = w - 4, ih = h - 2, nt, i, tx, focused = U.focus == F_NODE;
    char title[64];

    if (n)
        snprintf(title, sizeof(title), "%s %s", node_glyph(n), n->name);
    tui_box(x, y, w, h, focused ? STB(C_INFO) : ST(C_BORDER), n ? title : _("Node"));
    tui_region(x, y, w, h, R_NODEP);
    if (!n || iw < 16 || ih < 3)
        return;
    nt = node_tabs(n, names, 4 + NL_MAX_MODS);
    if (U.node_tab >= nt)
        U.node_tab = 0;
    tx = ix;
    for (i = 0; i < nt && tx < ix + iw - 3; i++) {
        int on = i == U.node_tab, tw;
        tw = tui_print(tx, iy, ix + iw - tx, on ? TS(16, focused ? C_INFO : C_DIM, TA_BOLD) : TS(C_DIM, C_PANEL, 0),
                       " %s ", names[i]);
        tui_region(tx, iy, tw, 1, R_NTAB + i);
        tx += tw + 1;
    }
    if (i < nt)
        tui_put(ix + iw - 1, iy, ST(C_DIM), "…");
    iy += 2;
    ih -= 2;
    tui_clip_push(ix, iy, iw, ih);
    if (U.node_tab <= (n->kind == NL_SWITCH ? 2 : 3)) {
        /* the built-in tabs scroll: draw them whole, shifted, inside the clip */
        int total;
        if (U.node_scroll < 0)
            U.node_scroll = 0;
        if (U.node_tab == 0)
            total = tab_node(n, ix, iy - U.node_scroll, iw, 1000);
        else if (U.node_tab == 1)
            total = tab_routes(n, ix, iy - U.node_scroll, iw, 1000);
        else if (U.node_tab == 2 && n->kind != NL_SWITCH)
            total = tab_arp(n, ix, iy - U.node_scroll, iw, 1000);
        else
            total = tab_links(n, ix, iy - U.node_scroll, iw, 1000);
        if (U.node_scroll > total - ih) {
            U.node_scroll = total - ih > 0 ? total - ih : 0;
        }
        tui_clip_pop();
        tui_scrollbar(x + w - 1, iy, ih, total, U.node_scroll, ih);
        return;
    }
    {
        int k = n->kind == NL_SWITCH ? 3 : 4;
        for (i = 0; i < n->nmod; i++)
            if (n->mod[i].m->panel && k++ == U.node_tab) {
                if (!n->local) {
                    tui_print(ix, iy, iw, ST(C_DIM), "%s", _("(this node runs in another process)"));
                } else {
                    tui_print(ix, iy, iw, ST(C_DIM), "%s", _(n->mod[i].m->title));
                    n->mod[i].m->panel(n, ix, iy + 2, iw, ih - 2, W.detail);
                }
                break;
            }
    }
    tui_clip_pop();
}

/* ------------------------------------------------------------------ */
/* Bottom panel: log, packets, sequence, graphs, guide                */
/* ------------------------------------------------------------------ */

static int log_visible(const nl_logrec *r)
{
    return r->level <= W.detail && (!U.log_only_node || r->node == U.sel || r->node < 0);
}

static int log_count(void)
{
    nl_logit it;
    const nl_logrec *r;
    int n = 0;

    nl_log_iter(&it, W.detail);
    while ((r = nl_log_prev(&it)) != NULL)
        if (log_visible(r))
            n++;
    return n;
}

static int draw_log(int x, int y, int w, int h)
{
    nl_logit it;
    const nl_logrec *r;
    int row = y + h - 1, total = log_count(), skip;

    if (U.log_off > total - h)
        U.log_off = total - h > 0 ? total - h : 0;
    skip = U.log_off;
    if (total == 0)
        tui_print(x, y, w, ST(C_DIM), "%s", _("(nothing logged yet at this detail level)"));
    nl_log_iter(&it, W.detail);
    while (row >= y && (r = nl_log_prev(&it)) != NULL) {
        const nl_node *n;

        if (!log_visible(r))
            continue;
        if (skip-- > 0)
            continue;
        n = nl_node_at(r->node);
        tui_print(x, row, 12, ST(C_FAINT), "%11.3f", r->t / 1000.0);
        tui_print(x + 12, row, 8, STB(n ? node_color(n) : C_DIM), "%-7s", n ? n->name : "");
        if (r->layer == NL_L_SIM)
            tui_print(x + 20, row, 3, ST(C_FAINT), "··");
        else
            tui_print(x + 20, row, 3, STB(nl_layer_color(r->layer)), "L%d", r->layer);
        tui_print(x + 23, row, w - 23, ST(C_TEXT), "%s", r->text);
        row--;
    }
    if (U.log_off)
        tui_print_right(x, y, w - 1, TS(16, C_WARN, TA_BOLD), " ↑ %d · %s ", U.log_off, _("End: newest"));
    return total;
}

static const char *fate_mark(int fate)
{
    switch (fate) {
    case NL_FATE_LOST:    return T_ERR "✗ lost";
    case NL_FATE_FCS:     return T_ERR "✗ FCS";
    case NL_FATE_QDROP:   return T_ERR "✗ queue";
    case NL_FATE_DOWN:    return T_ERR "✗ down";
    case NL_FATE_CORRUPT: return T_WARN "↯ damaged";
    case NL_FATE_FIXED:   return T_OK "✓ fixed";
    default:              return "";
    }
}

/* Fields of the dissection, and the bytes of the frame with the selected
 * field highlighted, side by side when there is room */
static void draw_packet_detail(const nl_cap *c, int x, int y, int w, int h)
{
    nl_dissect *d = malloc(sizeof(*d));
    int row = 0, i, start, hexw, fw, hx, ascii;
    const char *last = "";

    if (!d)
        return;
    /* hex dump: offset (4) + 2 + 16 bytes in pairs (39) + 2 + ASCII (16);
     * the fields keep at least 34 columns, the ASCII column goes first */
    ascii = w - 63 - 2 >= 34;
    hexw = ascii ? 63 : w - 45 - 2 >= 34 ? 45 : 0;
    fw = hexw ? w - hexw - 2 : w;
    hx = x + fw + 2;
    nl_dissect_frame(c->pkt.data, c->pkt.len, d);
    if (U.field_sel >= d->nf)
        U.field_sel = d->nf - 1;
    if (U.field_sel < 0)
        U.field_sel = 0;
    start = U.field_sel > h - 3 ? U.field_sel - (h - 3) : 0;
    tui_clip_push(x, y, fw, h);
    for (i = start; i < d->nf && row < h; i++) {
        const nl_field *f = &d->f[i];
        int sel = i == U.field_sel;

        if (strcmp(f->layer, last) != 0) {
            last = f->layer;
            tui_print(x, y + row++, fw, STB(C_INFO), "▾ %s", f->layer);
            if (row >= h)
                break;
        }
        if (sel)
            tui_fill(x, y + row, fw, 1, TS(C_DEFAULT, C_SELECT, 0));
        tui_print(x + 2, y + row++, fw - 2, TS(C_TEXT, sel ? C_SELECT : C_DEFAULT, 0), T_DIM "%-18s" T_RESET " %s",
                  f->name, f->value);
    }
    tui_clip_pop();
    if (hexw) {
        const nl_field *sf = d->nf ? &d->f[U.field_sel] : NULL;
        int off, first = 0, lines = (c->pkt.len + 15) / 16;

        /* keep the selected field's first line in view */
        if (sf && sf->len > 0 && sf->off / 16 >= h)
            first = sf->off / 16 - h / 2;
        if (first > lines - h)
            first = lines - h > 0 ? lines - h : 0;
        tui_vline(hx - 2, y, h, ST(C_FAINT), "┊");
        for (off = first * 16, row = 0; off < c->pkt.len && row < h; off += 16, row++) {
            int k;
            tui_print(hx, y + row, 5, ST(C_FAINT), "%04x", off);
            for (k = 0; k < 16 && off + k < c->pkt.len; k++) {
                int hit = sf && sf->len > 0 && off + k >= sf->off && off + k < sf->off + sf->len;
                uint8_t b = c->pkt.data[off + k];
                tui_print(hx + 6 + k * 2 + k / 2, y + row, 2, hit ? TS(16, C_INFO, TA_BOLD) : ST(C_TEXT), "%02x", b);
                if (ascii)
                    tui_print(hx + 6 + 41 + k, y + row, 1, hit ? TS(16, C_INFO, 0) : ST(C_DIM), "%c",
                              b >= 32 && b < 127 ? b : '.');
            }
        }
    }
    free(d);
}

static void draw_packets(int x, int y, int w, int h)
{
    uint64_t newest = W.cap_seq - 1, sel = U.pkt_sel && nl_cap_get(U.pkt_sel) ? U.pkt_sel : newest, s, top;
    int lw = U.pkt_detail && w > 70 ? w * 2 / 5 : w, row, rows = h - 1, i;

    for (i = 0; i < MAX_PKT_ROWS; i++)
        U.pkt_row[i] = 0;
    if (newest < 1) {
        tui_print(x, y, w, ST(C_DIM), "%s", _("(no frame transmitted yet)"));
        return;
    }
    if (U.pkt_detail && w <= 70) {
        const nl_cap *c = nl_cap_get(sel);
        if (c)
            draw_packet_detail(c, x, y, w, h);
        return;
    }
    /* columns sized to what they hold: the newest number, the longest
       node name; the time loses its decimals when the list is narrow */
    {
        int nw = 3, tw = lw >= 60 ? 11 : 8, dec = lw >= 60 ? 3 : 1, namew = 2, px, sx;
        uint64_t v;

        for (v = newest; v >= 1000; v /= 10)
            nw++;
        for (i = 0; i < W.nnodes; i++) {
            int l = tui_text_width(W.nodes[i].name);
            if (l > namew)
                namew = l;
        }
        if (namew > 8)
            namew = 8;
        px = 1 + nw + 1 + tw + 2 + namew + 3 + namew + 1;       /* the protocol chip */
        sx = px + 8;                                             /* the summary */
        tui_print(x + 1, y, lw - 1, STB(C_DIM), "%*s %*s", nw, "#", tw, "ms");
        tui_print(x + 1 + nw + 1 + tw + 2, y, lw - (nw + tw + 4), STB(C_DIM), "%s", _("link"));
        if (sx + 8 < lw)
            tui_print(x + sx, y, lw - sx, STB(C_DIM), "%s", _("summary"));
        top = sel + (uint64_t)(rows / 2) > newest ? newest : sel + (uint64_t)(rows / 2);
        tui_clip_push(x, y, lw, h);
        for (s = top, row = 0; s >= 1 && row < rows; s--, row++) {
            const nl_cap *c = nl_cap_get(s);
            tstyle base;

            if (!c)
                break;
            base = TS(C_TEXT, s == sel ? C_SELECT : C_DEFAULT, 0);
            if (s == sel) {
                tui_fill(x, y + 1 + row, lw, 1, TS(C_DEFAULT, C_SELECT, 0));
                tui_accent(x, y + 1 + row, C_INFO, C_SELECT);
            }
            if (row < MAX_PKT_ROWS) {
                U.pkt_row[row] = s;
                tui_region(x, y + 1 + row, lw, 1, R_PKT_ROW + row);
            }
            tui_print(x + 1, y + 1 + row, lw - 1, base, T_DIM "%*llu %*.*f" T_RESET "  %-*.*s → %-*.*s ", nw,
                      (unsigned long long)c->seq, tw, dec, c->t0 / 1000.0, namew, namew, W.nodes[c->from].name,
                      namew, namew, W.nodes[c->to].name);
            tui_print(x + px, y + 1 + row, 7, TS(16, c->color > 0 ? c->color : C_DIM, TA_BOLD), " %-5s ", c->proto);
            tui_print(x + sx, y + 1 + row, lw - sx, base, "%s %s" T_RESET "  " T_DIM "%s", c->summary,
                      fate_mark(c->fate), U.pkt_detail ? "" : c->addr);
        }
    }
    tui_clip_pop();
    if (U.pkt_detail) {
        const nl_cap *c = nl_cap_get(sel);
        tui_vline(x + lw, y, h, ST(C_FAINT), "│");
        if (c)
            draw_packet_detail(c, x + lw + 2, y, w - lw - 2, h);
    }
}

static void draw_sequence(int x, int y, int w, int h)
{
    int cols[NL_MAX_NODES], ncol = 0, i, row, rows = h - 2, colw;
    uint64_t newest = W.cap_seq - 1, s, first;
    int used[NL_MAX_NODES] = { 0 };

    if (newest < 1 || rows < 2) {
        tui_print(x, y, w, ST(C_DIM), "%s", _("(no frame transmitted yet)"));
        return;
    }
    first = newest >= (uint64_t)rows ? newest - (uint64_t)rows + 1 : 1;
    if (U.pkt_sel && U.pkt_sel < newest && nl_cap_get(U.pkt_sel)) {
        newest = U.pkt_sel + (uint64_t)rows / 2 > newest ? newest : U.pkt_sel + (uint64_t)rows / 2;
        first = newest >= (uint64_t)rows ? newest - (uint64_t)rows + 1 : 1;
    }
    for (s = first; s <= newest; s++) {
        const nl_cap *c = nl_cap_get(s);
        if (c) {
            used[c->from] = used[c->to] = 1;
        }
    }
    for (i = 0; i < W.nnodes; i++)
        if (used[i])
            cols[i] = ncol++;
    if (!ncol)
        return;
    colw = (w - 12) / ncol;
    if (colw < 6) {
        tui_print(x, y, w, ST(C_DIM), "%s", _("(too many nodes for this width: widen the window or zoom with z)"));
        return;
    }
    for (i = 0; i < W.nnodes; i++)
        if (used[i]) {
            int cx = x + 12 + cols[i] * colw + colw / 2;
            tui_print_center(cx - colw / 2, y, colw, STB(node_color(&W.nodes[i])), "%s %s", node_glyph(&W.nodes[i]),
                             W.nodes[i].name);
            tui_vline(cx, y + 1, h - 1, ST(C_FAINT), "│");
        }
    for (s = first, row = 0; s <= newest && row < rows; s++, row++) {
        const nl_cap *c = nl_cap_get(s);
        int ax, bx, lo, hi, ry = y + 2 + row, lost;
        tstyle st;

        if (!c)
            continue;
        ax = x + 12 + cols[c->from] * colw + colw / 2;
        bx = x + 12 + cols[c->to] * colw + colw / 2;
        lo = ax < bx ? ax : bx;
        hi = ax < bx ? bx : ax;
        lost = c->fate == NL_FATE_LOST || c->fate == NL_FATE_FCS || c->fate == NL_FATE_QDROP || c->fate == NL_FATE_DOWN;
        st = ST(lost ? C_ERR : c->color > 0 ? c->color : C_DIM);
        if (s == U.pkt_sel)
            tui_fill(x, ry, w, 1, TS(C_DEFAULT, C_SELECT, 0));
        tui_print(x, ry, 11, TS(s == U.pkt_sel ? C_BRIGHT : C_FAINT, s == U.pkt_sel ? C_SELECT : C_DEFAULT, 0),
                  "%10.3f", c->t0 / 1000.0);
        tui_hline(lo + 1, ry, hi - lo - 1, st, "─");
        if (hi - lo > 8)
            tui_print(lo + 2, ry, hi - lo - 4, TS(st.fg, C_DEFAULT, TA_BOLD), " %s %s ", c->proto,
                      hi - lo > 24 ? c->summary : "");
        if (lost)
            tui_print(ax < bx ? hi - 2 : lo + 1, ry, 2, STB(C_ERR), "%s", ax < bx ? "─✗" : "✗─");
        else
            tui_put(ax < bx ? hi - 1 : lo + 1, ry, st, ax < bx ? "▶" : "◀");
    }
}

static void draw_graphs(int x, int y, int w, int h)
{
    nl_node *n = nl_node_at(U.sel);
    static const short colors[] = { C_DATA, C_ACK, C_WARN, C_FIN, C_CHAN, C_INFO, C_OK, C_TIME };
    int i, per, shown = 0;

    if (!n || n->nser == 0) {
        tui_print(x, y, w, ST(C_DIM), "%s", _("(the selected node records no time series; pick another node with n)"));
        return;
    }
    per = h / n->nser < 5 ? 5 : h / n->nser;
    for (i = 0; i < n->nser && (shown + 1) * per <= h; i++, shown++)
        nl_ui_graph(x, y + shown * per, w, per - 1, n->ser[i], colors[i % 8], n->ser[i]->name);
    if (shown < n->nser)
        tui_print_right(x, y + h - 1, w, ST(C_DIM), "+%d %s", n->nser - shown, _("more: zoom with z"));
}

/* Inline Markdown to tui markup: **bold**, `code`, [text](url) */
static void md_inline(const char *in, char *out, size_t n)
{
    size_t k = 0;
    int bold = 0, code = 0;

    while (*in && k + 4 < n) {
        const char *e, *p;

        if (in[0] == '*' && in[1] == '*' && !code) {
            bold = !bold;
            out[k++] = '\001';
            out[k++] = bold ? 'b' : '0';
            in += 2;
        } else if (in[0] == '`') {
            code = !code;
            out[k++] = '\001';
            out[k++] = code ? 'a' : '0';
            if (!code && bold) {            /* back to bold after the code span */
                out[k++] = '\001';
                out[k++] = 'b';
            }
            in++;
        } else if (in[0] == '[' && !code && (e = strchr(in, ']')) != NULL && e[1] == '(' &&
                   (p = strchr(e, ')')) != NULL) {
            in++;
            while (in < e && k + 4 < n)
                out[k++] = *in++;
            in = p + 1;
        } else {
            out[k++] = *in++;
        }
    }
    out[k] = '\0';
}

/* A small Markdown subset: # headings, - bullets, paragraphs, **bold**,
 * `code`, fenced or indented code blocks. A line `<!-- detail: N -->`
 * hides what follows below detail level N (until the next such line);
 * `>N ` at the start of a line does the same for that line only. Other
 * HTML comments are skipped. Draws from row *scroll and clamps it;
 * returns the rows of the whole text. */
int nl_md_draw(int x, int y, int w, int h, const char *text, int *scroll, int detail)
{
    const char *p = text ? text : "";
    int row, total = 0, block_detail = 1, fence = 0;
    char raw[4096], line[4400];

    if (*scroll < 0)
        *scroll = 0;
    row = -*scroll;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        tstyle st = ST(C_TEXT);
        const char *s = raw;
        int indent = 0, rows, min_detail = block_detail, code = fence;

        snprintf(raw, sizeof(raw), "%.*s", (int)(len < sizeof(raw) ? len : sizeof(raw) - 1), p);
        p += len + (e ? 1 : 0);
        /* a paragraph may span several source lines: join them */
        while (!fence && raw[0] && raw[0] != '#' && raw[0] != '<' && raw[0] != '>' && raw[0] != ' ' &&
               strncmp(raw, "```", 3) != 0 && !((raw[0] == '-' || raw[0] == '*') && raw[1] == ' ') &&
               *p && *p != '\n' && *p != '#' && *p != '<' && *p != '>' && *p != ' ' && strncmp(p, "```", 3) != 0 &&
               !((*p == '-' || *p == '*') && p[1] == ' ')) {
            size_t have = strlen(raw);
            e = strchr(p, '\n');
            len = e ? (size_t)(e - p) : strlen(p);
            if (have + len + 2 >= sizeof(raw))
                break;
            raw[have] = ' ';
            memcpy(raw + have + 1, p, len);
            raw[have + 1 + len] = '\0';
            p += len + (e ? 1 : 0);
        }
        if (strncmp(s, "<!--", 4) == 0) {
            const char *d = strstr(s, "detail:");
            if (d)
                block_detail = atoi(d + 7) > 0 ? atoi(d + 7) : 1;
            continue;
        }
        if (strncmp(s, "```", 3) == 0) {
            fence = !fence;
            continue;
        }
        if (!code && s[0] == '>' && s[1] >= '1' && s[1] <= '3') {
            min_detail = s[1] - '0';
            s += 2;
            while (*s == ' ')
                s++;
        }
        if (min_detail > detail)
            continue;
        if (code) {
            st = ST(C_ACK);
            indent = 2;
        } else if (s[0] == '#') {
            int lvl = 0;
            while (s[lvl] == '#')
                lvl++;
            s += lvl;
            while (*s == ' ')
                s++;
            st = lvl == 1 ? TS(C_BRIGHT, C_DEFAULT, TA_BOLD | TA_UNDER) : STB(lvl == 2 ? C_INFO : C_WARN);
            if (total > 0) {
                row++;
                total++;
            }
            if (lvl == 2 && row >= 0 && row < h) {
                tui_put(x, y + row, STB(C_INFO), "▌");
                indent = 2;
            }
        } else if ((s[0] == '-' || s[0] == '*') && s[1] == ' ') {
            if (row >= 0 && row < h)
                tui_put(x + 1, y + row, ST(C_INFO), "•");
            s += 2;
            indent = 3;
        } else if (s[0] == ' ' && s[1] == ' ' && s[2] == ' ' && s[3] == ' ') {
            st = ST(C_ACK);
            indent = 2;
            s += 4;
            code = 1;
        }
        if (code)
            snprintf(line, sizeof(line), "%s", s);
        else
            md_inline(s, line, sizeof(line));
        rows = *line ? tui_print_wrapped(0, 0, w - indent, 0, st, line) : 1;
        if (*line && row + rows > 0 && row < h) {
            /* a paragraph cut by the top edge shows its visible part */
            tui_clip_push(x, y, w, h);
            tui_print_wrapped(x + indent, y + row, w - indent, h - row, st, line);
            tui_clip_pop();
        }
        row += rows;
        total += rows;
    }
    if (*scroll > total - h)
        *scroll = total - h > 0 ? total - h : 0;
    return total;
}

static int draw_guide(int x, int y, int w, int h)
{
    static char text[9000];
    nl_node *n = nl_node_at(U.sel);
    size_t len;
    int i, total;

    len = (size_t)snprintf(text, sizeof(text), "# %s\n%s\n", W.m.title, W.m.about);
    if (W.nnotes) {
        len += (size_t)snprintf(text + len, sizeof(text) - len, "## %s\n", _("What happens"));
        for (i = 0; i < W.nnotes && len < sizeof(text) - 500; i++)
            len += (size_t)snprintf(text + len, sizeof(text) - len, "- %s%s  %s\n",
                                    W.notes[i].t <= W.now ? "✓ " : "", nl_time_str(W.notes[i].t), W.notes[i].text);
    }
    for (i = 0; n && i < n->nmod && len < sizeof(text) - 2500; i++) {
        const nl_module *m = n->mod[i].m;
        len += (size_t)snprintf(text + len, sizeof(text) - len, "## %s — %s\n%s\n>2     %s\n", m->name, _(m->title),
                                m->theory ? _(m->theory) : "", m->usage ? _(m->usage) : "");
    }
    if (len < sizeof(text))
        snprintf(text + len, sizeof(text) - len, "## %s\n%s\n", _("Try it"),
                 _("Press : and type a command, for example:  h1 ping h2   ·   link r1 r2 down   ·   "
                   "link h1 r1 loss=0.3   ·   node r2 down   ·   help"));
    total = nl_md_draw(x, y, w, h, text, &U.guide_scroll, W.detail);
    return total;
}

static void draw_bottom(int x, int y, int w, int h)
{
    static const char *const names[B_COUNT] = { N_("Log"), N_("Packets"), N_("Sequence"), N_("Graphs"), N_("Guide") };
    static const char keys[B_COUNT] = { 'l', 'p', 's', 'g', 'u' };
    int ix = x + 2, iy = y + 1, iw = w - 4, ih = h - 2, i, tx = x + 2, focused = U.focus == F_BOTTOM, total;

    tui_box(x, y, w, h, focused ? STB(C_INFO) : ST(C_BORDER), NULL);
    tui_region(x, y, w, h, R_BOTTOM);
    for (i = 0; i < B_COUNT && tx < x + w - 4; i++) {
        int on = i == U.btab, tw;
        char label[64];

        if (U.btab != i && w >= 90)
            snprintf(label, sizeof(label), " %s " T_FAINT "%c ", _(names[i]), keys[i]);
        else
            snprintf(label, sizeof(label), " %s ", _(names[i]));
        if (i == B_PACKETS && W.cap_seq > 1 && w >= 90)
            snprintf(label + strlen(label), sizeof(label) - strlen(label), T_DIM "%llu ",
                     (unsigned long long)(W.cap_seq - 1));
        tw = tui_print(tx, y, x + w - 2 - tx, on ? TS(16, focused ? C_INFO : C_DIM, TA_BOLD) : TS(C_DIM, C_PANEL, 0),
                       "%s", label);
        tui_region(tx, y, tw, 1, R_BTAB + i);
        tx += tw + 1;
    }
    if (U.btab == B_LOG && U.log_only_node && nl_node_at(U.sel))
        tui_print(tx + 1, y, x + w - 3 - tx, TS(16, C_WARN, TA_BOLD), " %s %s ", _("only"), nl_node_at(U.sel)->name);
    if (iw < 20 || ih < 1)
        return;
    tui_clip_push(ix, iy, iw, ih);
    switch (U.btab) {
    case B_LOG:
        total = draw_log(ix, iy, iw, ih);
        tui_clip_pop();                     /* the scroll bar sits on the right border */
        tui_scrollbar(x + w - 1, iy, ih, total, total - ih - U.log_off, ih);
        return;
    case B_GUIDE:
        total = draw_guide(ix, iy, iw, ih);
        tui_clip_pop();
        tui_scrollbar(x + w - 1, iy, ih, total, U.guide_scroll, ih);
        return;
    case B_PACKETS: draw_packets(ix, iy, iw, ih); break;
    case B_SEQ:     draw_sequence(ix, iy, iw, ih); break;
    default:        draw_graphs(ix, iy, iw, ih); break;
    }
    tui_clip_pop();
}

/* ------------------------------------------------------------------ */
/* Frame                                                              */
/* ------------------------------------------------------------------ */

static void draw_help(int Wd, int H)
{
    static const struct { const char *head; const char *keys[8][2]; } groups[] = {
        { N_("Time"), {
            { "space", N_("pause / resume") },
            { ".", N_("when paused: advance to the next event") },
            { "+  -", N_("faster / slower") },
            { "a", N_("skip idle time automatically (on/off)") } } },
        { N_("What you see"), {
            { "1 2 3", N_("detail: overview, protocol messages, every frame") },
            { "l p s g u", N_("bottom panel: log, packets, sequence, graphs, guide") },
            { "z", N_("zoom the focused panel to the whole window") },
            { "f", N_("log: show only the selected node (on/off)") } } },
        { N_("Moving around"), {
            { "Tab", N_("move the focus: network, node, bottom panel") },
            { "← → ↑ ↓", N_("focused panel: select node / change tab / scroll") },
            { "n  N", N_("next / previous node") },
            { "PgUp PgDn", N_("scroll a page (End: back to the newest)") },
            { N_("mouse"), N_("click a node, a tab or a key; the wheel scrolls") } } },
        { N_("Packets"), {
            { "Enter", N_("open / close the dissection of the selected frame") },
            { "[  ]", N_("previous / next field, its bytes highlighted") } } },
        { N_("Acting on the lab"), {
            { "k", N_("crash / recover the selected node") },
            { ":", N_("command line (h1 ping h2 · link a b down · help)") },
            { "Ctrl+L", N_("redraw the screen") },
            { "?", N_("this help") },
            { "q", N_("quit") } } },
    };
    int ng = (int)(sizeof(groups) / sizeof(groups[0])), g, i, rows[8], cols, colw, total = 0, w, h, x, y, kw = 11;
    int col_h[2] = { 0, 0 }, col_of[8];

    for (g = 0; g < ng; g++) {
        for (i = 0; i < 8 && groups[g].keys[i][0]; i++)
            ;
        rows[g] = i + 2;                    /* heading, keys, blank line */
        total += rows[g];
    }
    cols = Wd >= 136 || (Wd >= 100 && H < total + 3) ? 2 : 1;
    /* two columns: groups go to the shorter one, in order */
    for (g = 0; g < ng; g++) {
        int c = cols == 2 && col_h[1] < col_h[0] ? 1 : 0;
        if (cols == 2 && g == 0)
            c = 0;
        col_of[g] = c;
        col_h[c] += rows[g];
    }
    colw = cols == 2 ? ((Wd < 140 ? Wd : 140) - 4) / 2 : (Wd - 4 < 80 ? Wd - 4 : 80);
    w = cols * colw + 4;
    if (w > Wd)
        w = Wd;
    h = (col_h[0] > col_h[1] ? col_h[0] : col_h[1]) + 3;
    if (h > H)
        h = H;
    x = (Wd - w) / 2;
    y = (H - h) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    tui_fill(x, y, w, h, TS(C_TEXT, C_PANEL, 0));
    tui_box(x, y, w, h, TS(C_INFO, C_PANEL, TA_BOLD), _("Keys"));
    tui_shadow(x, y, w, h);
    tui_region(x, y, w, h, R_HELP);
    tui_print_right(x + 2, y + h - 1, w - 4, TS(C_DIM, C_PANEL, 0), " %s ", _("any key closes this help"));
    tui_clip_push(x + 1, y + 1, w - 2, h - 2);
    col_h[0] = col_h[1] = 0;
    for (g = 0; g < ng; g++) {
        int c = col_of[g], cx = x + 3 + c * colw, cy = y + 2 + col_h[c];

        tui_print(cx, cy, colw - 4, TS(C_WARN, C_PANEL, TA_BOLD), "%s", _(groups[g].head));
        for (i = 0; i < 8 && groups[g].keys[i][0]; i++) {
            tui_print(cx, cy + 1 + i, kw, TS(C_TEXT, C_PANEL, 0), T_KEY " %s ", _(groups[g].keys[i][0]));
            tui_print(cx + kw + 1, cy + 1 + i, colw - kw - 5, TS(C_TEXT, C_PANEL, 0), "%s", _(groups[g].keys[i][1]));
        }
        col_h[c] += rows[g];
    }
    tui_clip_pop();
}

static void draw_top(int Wd)
{
    char right[400], sp[32];
    int rw, compact = Wd < 100, lx;
    const nl_node *n = nl_node_at(U.sel);
    const char *state;

    if (W.speed > 0.505)                /* 2.5×, 1×, 0.6× */
        snprintf(sp, sizeof(sp), "%.3g×", W.speed);
    else                                /* slow motion: 1/2×, 1/108× */
        snprintf(sp, sizeof(sp), "1/%.3g×", 1.0 / W.speed);
    state = W.waiting ? T_CHIP_WARN " ◷ " : W.paused ? T_CHIP_WARN " ‖ " : T_CHIP_OK " ▶ ";
    tui_fill(0, 0, Wd, 1, TS(C_TEXT, C_PANEL, 0));
    if (compact)
        snprintf(right, sizeof(right), "%s" T_RESET " %s " T_DIM "%s" T_RESET " " T_CHIP_DATA " %d ", state,
                 clock_str(W.now), sp, W.detail);
    else
        snprintf(right, sizeof(right),
                 "%s%s " T_RESET "  " T_DIM "t" T_RESET " " T_BOLD "%s" T_RESET "   " T_DIM "%s" T_RESET " %s%s   "
                 T_DIM "%s" T_RESET " %s%s%s",
                 state, W.waiting ? _("waiting") : W.paused ? _("paused") : _("running"), clock_str(W.now), _("speed"),
                 sp, U.autoskip && W.mode == NL_MODE_RUN ? " " T_FAINT "+skip" T_RESET : "", _("detail"),
                 W.detail == 1 ? T_CHIP_DATA " 1 " T_RESET : T_CHIP_OFF " 1 " T_RESET,
                 W.detail == 2 ? T_CHIP_DATA " 2 " T_RESET : T_CHIP_OFF " 2 " T_RESET,
                 W.detail == 3 ? T_CHIP_DATA " 3 " T_RESET : T_CHIP_OFF " 3 " T_RESET);
    rw = tui_text_width(right);
    if (rw > Wd - 20)
        rw = Wd - 20;
    tui_print_right(Wd - 1 - rw, 0, rw, TS(C_TEXT, C_PANEL, 0), "%s", right);
    lx = tui_print(0, 0, Wd - rw - 2, TS(16, C_INFO, TA_BOLD), " ◆ hoplab ");
    lx += tui_print(lx + 1, 0, Wd - rw - lx - 3, TS(C_BRIGHT, C_PANEL, TA_BOLD), "%s",
                    W.mode == NL_MODE_NODE && n && compact ? n->name : W.m.title) + 1;
    if (!compact && W.mode != NL_MODE_RUN)
        lx += tui_print(lx + 1, 0, Wd - rw - lx - 3, TS(16, 60, TA_BOLD), " %s ",
                        W.mode == NL_MODE_NODE ? _("node") : _("monitor")) + 1;
    /* how far the lab has gone along its scheduled duration */
    if (!compact && W.duration > 0) {
        int avail = Wd - 1 - rw - lx - 4, bw = avail - 11;
        double f = (double)W.now / (double)W.duration;

        if (bw > 30)
            bw = 30;
        if (bw >= 8) {
            int bx = Wd - 1 - rw - 3 - bw - 10, done = (int)(f * bw + 0.5), i;

            if (done > bw)
                done = bw;
            /* a thin line: what has run, bright; what is left, faint */
            for (i = 0; i < bw; i++)
                tui_put(bx + i, 0, i < done ? TS(f > 1.0 ? C_DIM : C_INFO, C_PANEL, TA_BOLD) : TS(C_FAINT, C_PANEL, 0),
                        i < done ? "━" : "─");
            tui_print(bx + bw + 1, 0, 10, TS(C_DIM, C_PANEL, 0), "%s%s", nl_time_str(W.duration), f > 1.0 ? "+" : "");
        }
    }
}

static void draw_footer(int Wd, int H)
{
    tui_keyhint k[12];
    int n = 0, rx;
    static const tui_keyhint right[] = { { "?", N_("help"), '?' }, { "q", N_("quit"), 'q' } };
    tui_keyhint rt[2];

    tui_fill(0, H - 1, Wd, 1, TS(C_DIM, C_PANEL, 0));
    if (U.cmd_active) {
        int pw = tui_print(1, H - 1, 3, TS(C_INFO, C_PANEL, TA_BOLD), ":");
        nl_ui_input(1 + pw, H - 1, Wd - 3 - pw, U.cmd, U.cmd_cursor, TS(C_BRIGHT, C_PANEL, 0), 1, NULL);
        return;
    }
    rt[0] = right[0];
    rt[1] = right[1];
    rt[0].label = _(right[0].label);
    rt[1].label = _(right[1].label);
    rx = tui_text_width(" ? ") + 1 + tui_text_width(rt[0].label) + 2 + tui_text_width(" q ") + 1 +
         tui_text_width(rt[1].label);
    if (U.status[0] && rdt_now_ms() < U.status_until) {
        tui_print(1, H - 1, Wd - rx - 4, TS(16, U.status_err ? C_ERR : C_OK, TA_BOLD), " %s ", U.status);
    } else {
        k[n].key = "space"; k[n].label = W.paused ? _("resume") : _("pause"); k[n++].code = ' ';
        if (W.paused) {
            k[n].key = "."; k[n].label = _("step"); k[n++].code = '.';
        }
        k[n].key = "+ -"; k[n].label = _("speed"); k[n++].code = 0;
        k[n].key = "1 2 3"; k[n].label = _("detail"); k[n++].code = 0;
        k[n].key = "Tab"; k[n].label = _("focus"); k[n++].code = NK_TAB;
        k[n].key = "n"; k[n].label = _("node"); k[n++].code = 'n';
        k[n].key = "l p s g u"; k[n].label = _("views"); k[n++].code = 0;
        k[n].key = ":"; k[n].label = _("command"); k[n++].code = ':';
        if (U.btab == B_PACKETS && U.focus == F_BOTTOM) {
            k[n].key = "Enter"; k[n].label = _("dissect"); k[n++].code = NK_ENTER;
        }
        tui_keyhints(1, H - 1, Wd - rx - 4, TS(C_DIM, C_PANEL, 0), k, n);
    }
    if (Wd >= rx + 20)
        tui_keyhints(Wd - rx - 1, H - 1, rx, TS(C_DIM, C_PANEL, 0), rt, 2);
}

static void render(void)
{
    int Wd, H, top = 1, mh, bh, rw;

    if (!tui_frame_begin())
        return;
    Wd = tui_width();
    H = tui_height();
    if (Wd < 44 || H < 12) {
        tui_too_small(44, 12);
        tui_frame_end();
        return;
    }
    draw_top(Wd);
    if (U.zoom) {
        if (U.focus == F_MAP)       draw_map(0, top, Wd, H - 1 - top);
        else if (U.focus == F_NODE) draw_node(0, top, Wd, H - 1 - top);
        else                        draw_bottom(0, top, Wd, H - 1 - top);
    } else if (Wd < 100 || H < 28) {
        /* one column: the map or the node (whichever has the focus, or was
         * focused last) above the bottom panel */
        if (U.focus != F_BOTTOM)
            U.upper = U.focus;
        mh = (H - 2) / 2;
        if (U.upper == F_MAP) draw_map(0, top, Wd, mh);
        else                  draw_node(0, top, Wd, mh);
        draw_bottom(0, top + mh, Wd, H - 2 - mh);
    } else {
        bh = (H - 2) * 2 / 5;
        if (bh < 8) bh = 8;
        mh = H - 2 - bh;
        rw = Wd >= 150 ? 62 : Wd >= 110 ? 48 : 38;
        draw_map(0, top, Wd - rw, mh);
        draw_node(Wd - rw, top, rw, mh);
        draw_bottom(0, top + mh, Wd, bh);
    }
    draw_footer(Wd, H);
    if (U.help)
        draw_help(Wd, H);
    tui_frame_end();
}

/* ------------------------------------------------------------------ */
/* Input                                                              */
/* ------------------------------------------------------------------ */

static void set_status(int err, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(U.status, sizeof(U.status), fmt, ap);
    va_end(ap);
    U.status_err = err;
    U.status_until = rdt_now_ms() + 4000;
}

static void select_node(int delta)
{
    if (W.nnodes == 0)
        return;
    U.sel = ((U.sel + delta) % W.nnodes + W.nnodes) % W.nnodes;
    U.node_scroll = 0;
}

/* Move the selection to the nearest node in a direction on the map */
static void select_dir(int dx, int dy)
{
    const nl_node *cur = nl_node_at(U.sel);
    double best = 1e18;
    int i, pick = -1;

    if (!cur)
        return;
    for (i = 0; i < W.nnodes; i++) {
        double ddx = W.nodes[i].x - cur->x, ddy = (W.nodes[i].y - cur->y) * 0.5, along, across, score;
        if (i == U.sel)
            continue;
        along = ddx * dx + ddy * dy;
        across = fabs(ddx * dy) + fabs(ddy * dx);
        if (along <= 0.5)
            continue;
        score = along + across * 2.5;
        if (score < best) {
            best = score;
            pick = i;
        }
    }
    if (pick >= 0) {
        U.sel = pick;
        U.node_scroll = 0;
    }
}

static void move_packet(int delta)
{
    uint64_t newest = W.cap_seq - 1, sel = U.pkt_sel && nl_cap_get(U.pkt_sel) ? U.pkt_sel : newest;

    if (newest < 1)
        return;
    if (delta > 0)
        sel = sel + (uint64_t)delta >= newest ? 0 : sel + (uint64_t)delta;      /* 0 = follow */
    else
        sel = sel > (uint64_t)(-delta) ? sel - (uint64_t)(-delta) : 1;
    if (sel && !nl_cap_get(sel)) {
        /* overwritten in the ring: the oldest one still kept */
        sel = W.cap_seq > NL_CAP_RING ? W.cap_seq - NL_CAP_RING + 1 : 1;
        if (!nl_cap_get(sel))
            sel = 0;
    }
    U.pkt_sel = sel;
    U.field_sel = 0;
}

static void run_command(void)
{
    if (!U.cmd[0])
        return;
    if (U.nhist == 0 || strcmp(U.hist[(U.nhist - 1) % 16], U.cmd) != 0)
        snprintf(U.hist[U.nhist++ % 16], sizeof(U.hist[0]), "%s", U.cmd);
    if (!strcmp(U.cmd, "q") || !strcmp(U.cmd, "quit")) {
        U.quit = 1;
    } else if (!strcmp(U.cmd, "pause")) {
        W.paused = 1;
    } else if (!strcmp(U.cmd, "resume")) {
        W.paused = 0;
    } else if (nl_exec(U.cmd) != 0) {
        set_status(1, "✗ %s", W.errmsg);
    } else {
        set_status(0, "✓ %s", U.cmd);
        if (!strncmp(U.cmd, "help", 4))
            U.btab = B_LOG;
    }
    U.cmd[0] = '\0';
    U.cmd_cursor = 0;
}

/* Scroll the panel that has the focus (or the one under the mouse) */
static void scroll_panel(int panel, int delta)
{
    if (panel == F_NODE) {
        U.node_scroll += delta;
        if (U.node_scroll < 0)
            U.node_scroll = 0;
    } else if (panel == F_BOTTOM) {
        if (U.btab == B_LOG) {
            U.log_off -= delta;
            if (U.log_off < 0)
                U.log_off = 0;
        } else if (U.btab == B_PACKETS || U.btab == B_SEQ) {
            move_packet(U.btab == B_SEQ ? delta : -delta);
        } else if (U.btab == B_GUIDE) {
            U.guide_scroll += delta;
            if (U.guide_scroll < 0)
                U.guide_scroll = 0;
        }
    }
}

static void on_key(int k);

static void on_mouse(const tui_mouse_ev *m)
{
    int id = tui_region_at(m->x, m->y), key = tui_click_key(m);
    int panel = id == R_MAP || (id >= R_NODE_AT && id < R_NODE_AT + NL_MAX_NODES) ? F_MAP
              : id == R_NODEP || (id >= R_NTAB && id < R_NTAB + 100) ? F_NODE
              : id == R_BOTTOM || (id >= R_BTAB && id < R_BTAB + B_COUNT) ||
                (id >= R_PKT_ROW && id < R_PKT_ROW + MAX_PKT_ROWS) ? F_BOTTOM : -1;

    if (U.help) {
        U.help = 0;
        return;
    }
    if (m->button == TUI_MB_WHEEL_UP || m->button == TUI_MB_WHEEL_DOWN) {
        if (panel >= 0)
            scroll_panel(panel, m->button == TUI_MB_WHEEL_UP ? -3 : 3);
        return;
    }
    if (m->button != TUI_MB_LEFT)
        return;
    if (key != TK_NONE) {
        on_key(key);
        return;
    }
    if (panel >= 0 && !U.cmd_active)
        U.focus = panel;
    if (id >= R_NODE_AT && id < R_NODE_AT + NL_MAX_NODES) {
        if (U.sel != id - R_NODE_AT)
            U.node_scroll = 0;
        U.sel = id - R_NODE_AT;
    } else if (id >= R_NTAB && id < R_NTAB + 100) {
        U.node_tab = id - R_NTAB;
        U.node_scroll = 0;
    } else if (id >= R_BTAB && id < R_BTAB + B_COUNT) {
        U.btab = id - R_BTAB;
    } else if (id >= R_PKT_ROW && id < R_PKT_ROW + MAX_PKT_ROWS) {
        uint64_t s = U.pkt_row[id - R_PKT_ROW];
        if (s && s == (U.pkt_sel ? U.pkt_sel : W.cap_seq - 1))
            U.pkt_detail = !U.pkt_detail;
        else if (s)
            U.pkt_sel = s;
        U.field_sel = 0;
    }
}

static void on_key(int k)
{
    nl_node *n = nl_node_at(U.sel);
    const char *names[4 + NL_MAX_MODS];
    int nt = n ? node_tabs(n, names, 4 + NL_MAX_MODS) : 1;

    if (k == NK_MOUSE) {
        on_mouse(tui_last_mouse());
        return;
    }
    if (k == TK_CTRL('l')) {
        tui_redraw();
        return;
    }
    if (U.cmd_active) {
        if (k == NK_ENTER) {
            U.cmd_active = 0;
            run_command();
        } else if (k == NK_ESC) {
            U.cmd_active = 0;
            U.cmd[0] = '\0';
        } else if (k == NK_UP && U.nhist) {
            if (U.hist_pos > 0 && U.hist_pos > U.nhist - 16)
                U.hist_pos--;
            snprintf(U.cmd, sizeof(U.cmd), "%s", U.hist[U.hist_pos % 16]);
            U.cmd_cursor = (int)strlen(U.cmd);
        } else if (k == NK_DOWN) {
            if (U.hist_pos < U.nhist - 1)
                snprintf(U.cmd, sizeof(U.cmd), "%s", U.hist[++U.hist_pos % 16]);
            else {
                U.hist_pos = U.nhist;
                U.cmd[0] = '\0';
            }
            U.cmd_cursor = (int)strlen(U.cmd);
        } else if (k == NK_TAB) {
            /* complete a node name: the first that starts with the word */
            char *sp = strrchr(U.cmd, ' ');
            const char *word = sp ? sp + 1 : U.cmd;
            int i;
            for (i = 0; *word && i < W.nnodes; i++)
                if (strncmp(W.nodes[i].name, word, strlen(word)) == 0) {
                    snprintf(U.cmd + (word - U.cmd), sizeof(U.cmd) - (size_t)(word - U.cmd), "%s ", W.nodes[i].name);
                    U.cmd_cursor = (int)strlen(U.cmd);
                    break;
                }
        } else {
            nl_line_edit(U.cmd, sizeof(U.cmd), &U.cmd_cursor, k);
        }
        return;
    }
    if (U.help) {
        U.help = 0;
        return;
    }
    if (W.waiting && k == NK_ENTER) {
        nl_net_start();
        return;
    }
    switch (k) {
    case 'q': case 'Q': U.quit = 1; return;
    case ' ': W.paused = !W.paused; return;
    case '.':
        if (W.paused) {
            nl_time t = nl_next_event();
            if (t >= 0)
                nl_step(t);
            announce_notes();
        } else {
            set_status(0, "%s", _("pause first (space), then . advances one event at a time"));
        }
        return;
    case '+': case '=': W.speed *= 2; if (W.speed > 1000) W.speed = 1000; return;
    case '-': case '_': W.speed /= 2; if (W.speed < 1e-5) W.speed = 1e-5; return;
    case 'a': U.autoskip = !U.autoskip; set_status(0, U.autoskip ? _("idle time is skipped") : _("real pace: idle time is not skipped")); return;
    case '1': case '2': case '3': W.detail = k - '0'; return;
    case NK_TAB: U.focus = (U.focus + 1) % F_COUNT; return;
    case NK_BTAB: U.focus = (U.focus + F_COUNT - 1) % F_COUNT; return;
    case 'z': U.zoom = !U.zoom; return;
    case 'n': select_node(1); return;
    case 'N': select_node(-1); return;
    case 'l': U.btab = B_LOG; U.focus = F_BOTTOM; return;
    case 'p': U.btab = B_PACKETS; U.focus = F_BOTTOM; return;
    case 's': U.btab = B_SEQ; U.focus = F_BOTTOM; return;
    case 'g': U.btab = B_GRAPHS; U.focus = F_BOTTOM; return;
    case 'u': U.btab = B_GUIDE; U.focus = F_BOTTOM; return;
    case 'f': U.log_only_node = !U.log_only_node; U.log_off = 0; return;
    case '?': case 'h': case NK_F1: U.help = 1; return;
    case ':': case '/': U.cmd_active = 1; U.cmd[0] = '\0'; U.cmd_cursor = 0; U.hist_pos = U.nhist; return;
    case '[': if (U.field_sel > 0) U.field_sel--; return;
    case ']': U.field_sel++; return;
    case 'k':
        if (n && n->local) {
            char cmd[64];
            snprintf(cmd, sizeof(cmd), "node %s %s", n->name, n->up ? "down" : "up");
            nl_exec(cmd);
            set_status(0, n->up ? _("%s recovered") : _("%s crashed"), n->name);
        } else if (n) {
            set_status(1, "%s", _("this node runs in another process"));
        }
        return;
    default: break;
    }
    if (U.focus == F_MAP) {
        if (k == NK_LEFT)       select_dir(-1, 0);
        else if (k == NK_RIGHT) select_dir(1, 0);
        else if (k == NK_UP)    select_dir(0, -1);
        else if (k == NK_DOWN)  select_dir(0, 1);
        else if (k == NK_ENTER) U.focus = F_NODE;
    } else if (U.focus == F_NODE) {
        int page = tui_height() / 3;
        if (k == NK_LEFT)       { U.node_tab = (U.node_tab + nt - 1) % nt; U.node_scroll = 0; }
        else if (k == NK_RIGHT) { U.node_tab = (U.node_tab + 1) % nt; U.node_scroll = 0; }
        else if (k == NK_UP)    select_node(-1);
        else if (k == NK_DOWN)  select_node(1);
        else if (k == NK_PGUP)  scroll_panel(F_NODE, -page);
        else if (k == NK_PGDN)  scroll_panel(F_NODE, page);
        else if (k == NK_HOME)  U.node_scroll = 0;
    } else {
        int page = tui_height() / 3;
        if (k == NK_LEFT)       U.btab = (U.btab + B_COUNT - 1) % B_COUNT;
        else if (k == NK_RIGHT) U.btab = (U.btab + 1) % B_COUNT;
        else if (U.btab == B_LOG) {
            if (k == NK_UP)        scroll_panel(F_BOTTOM, -1);
            else if (k == NK_DOWN) scroll_panel(F_BOTTOM, 1);
            else if (k == NK_PGUP) scroll_panel(F_BOTTOM, -page);
            else if (k == NK_PGDN) scroll_panel(F_BOTTOM, page);
            else if (k == NK_END)  U.log_off = 0;
            else if (k == NK_HOME) U.log_off = 1 << 30;      /* clamped when drawn */
        } else if (U.btab == B_PACKETS || U.btab == B_SEQ) {
            if (k == NK_UP)        move_packet(U.btab == B_SEQ ? -1 : 1);
            else if (k == NK_DOWN) move_packet(U.btab == B_SEQ ? 1 : -1);
            else if (k == NK_PGUP) move_packet(U.btab == B_SEQ ? -page : page);
            else if (k == NK_PGDN) move_packet(U.btab == B_SEQ ? page : -page);
            else if (k == NK_END)  U.pkt_sel = 0;
            else if (k == NK_HOME) move_packet(-(int)(W.cap_seq > 0x7fffffff ? 0x7fffffff : W.cap_seq));
            else if (k == NK_ENTER && W.cap_seq > 1) {
                if (!U.pkt_sel)
                    U.pkt_sel = W.cap_seq - 1;
                U.btab = B_PACKETS;
                U.pkt_detail = !U.pkt_detail;
            }
        } else if (U.btab == B_GUIDE) {
            if (k == NK_UP)        scroll_panel(F_BOTTOM, -1);
            else if (k == NK_DOWN) scroll_panel(F_BOTTOM, 1);
            else if (k == NK_PGUP) scroll_panel(F_BOTTOM, -page);
            else if (k == NK_PGDN) scroll_panel(F_BOTTOM, page);
            else if (k == NK_HOME) U.guide_scroll = 0;
        }
    }
}

static void ui_state_init(void)
{
    int i;

    memset(&U, 0, sizeof(U));
    U.autoskip = 1;
    U.cur_note = -1;
    U.upper = F_NODE;
    /* start on the first node that is ours, preferring one that is not a switch */
    for (i = W.nnodes - 1; i >= 0; i--)
        if (W.nodes[i].local || W.mode == NL_MODE_MONITOR)
            U.sel = i;
    for (i = W.nnodes - 1; i >= 0; i--)
        if ((W.nodes[i].local || W.mode == NL_MODE_MONITOR) && W.nodes[i].kind != NL_SWITCH)
            U.sel = i;
    if (!W.speed_set && W.mode == NL_MODE_RUN)    /* not chosen by the user or the scenario */
        W.speed = auto_speed();
}

int nl_ui_run(void)
{
    struct pollfd pf[NL_MAX_NODES + 2];
    int fds[NL_MAX_NODES + 1], nf, i, k;
    long long last;
    char title[200];

    ui_state_init();
    tui_enable_mouse(1);
    if (!tui_init())
        return 1;
    snprintf(title, sizeof(title), "hoplab — %s", W.m.title);
    tui_set_title(title);
    nf = nl_net_fds(fds, NL_MAX_NODES + 1);
    pf[0].fd = STDIN_FILENO;
    pf[0].events = POLLIN;
    for (i = 0; i < nf; i++) {
        pf[i + 1].fd = fds[i];
        pf[i + 1].events = POLLIN;
    }
    nl_log(NULL, NL_L_SIM, 1, 0, T_INFO "%s" T_RESET " — %s", W.m.title, _("press ? for the keys, u for the guide"));
    last = rdt_now_ms();
    while (!U.quit && !tui_should_quit()) {
        long long now = rdt_now_ms();
        double dt = (double)(now - last);

        last = now;
        if (dt > 200)
            dt = 200;                   /* after a stop (Ctrl+Z) do not jump ahead */
        while ((k = nl_key()) >= 0)
            on_key(k);
        nl_net_sync();
        advance(dt);
        if (W.mode != NL_MODE_RUN)
            nl_net_poll();              /* after advancing: arrivals are stamped with the current time */
        render();
        poll(pf, (nfds_t)(nf + 1), 33);
    }
    tui_shutdown();
    if (W.nexpects) {
        tui_fprintf(stdout, T_BOLD "%s" T_RESET " — %s\n", W.m.title, _("expectations"));
        nl_expect_check(1);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Off-screen frame: `hoplab snapshot LAB`                            */
/* ------------------------------------------------------------------ */

/* Mouse tokens for --keys: click:X,Y  wheel-up:X,Y  wheel-down:X,Y */
int nl_mouse_token(const char *tok, tui_mouse_ev *m)
{
    int x, y;

    memset(m, 0, sizeof(*m));
    m->press = 1;
    if (sscanf(tok, "click:%d,%d", &x, &y) == 2)
        m->button = TUI_MB_LEFT;
    else if (sscanf(tok, "wheel-up:%d,%d", &x, &y) == 2)
        m->button = TUI_MB_WHEEL_UP;
    else if (sscanf(tok, "wheel-down:%d,%d", &x, &y) == 2)
        m->button = TUI_MB_WHEEL_DOWN;
    else
        return 0;
    m->x = x;
    m->y = y;
    return 1;
}

/* Feeds `keys` (space-separated tokens) to a screen, drawing after each:
 * key names (nl_key_name), mouse tokens, or words typed character by
 * character. Stops when on_key returns nonzero (the screen was closed). */
int nl_snapshot_feed(const char *keys, int (*on_key)(int k), void (*draw)(void))
{
    char buf[1024], *tok, *save = NULL;

    snprintf(buf, sizeof(buf), "%s", keys ? keys : "");
    for (tok = strtok_r(buf, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) {
        tui_mouse_ev m;
        int k, closed = 0;

        if (nl_mouse_token(tok, &m)) {
            tui_set_last_mouse(&m);
            closed = on_key(TK_MOUSE);
        } else if ((k = nl_key_name(tok)) != TK_NONE) {
            closed = on_key(k);
        } else {
            const unsigned char *p = (const unsigned char *)tok;
            int left = (int)strlen(tok), used;

            while (left > 0 && !closed) {
                k = tui_key_parse(p, left, &used, &m);
                if (used <= 0)
                    break;
                if (k >= 0)
                    closed = on_key(k);
                p += used;
                left -= used;
            }
        }
        if (closed)
            return 1;
        draw();
    }
    return 0;
}

static int snap_key(int k)
{
    on_key(k);
    return U.quit;
}

int nl_ui_snapshot(int w, int h, nl_time at, const char *keys)
{
    nl_offscreen = 1;
    ui_state_init();
    if (!tui_init_virtual(w, h))
        return -1;
    nl_log(NULL, NL_L_SIM, 1, 0, T_INFO "%s" T_RESET " — %s", W.m.title, _("press ? for the keys, u for the guide"));
    /* the lab runs to `at` as it would on screen, notes included */
    while (W.now < at) {
        nl_time next = nl_next_event(), note = U.note_idx < W.nnotes ? W.notes[U.note_idx].t : -1;
        nl_time t = next < 0 || next > at ? at : next;

        if (note >= 0 && note < t)
            t = note;
        nl_step(t);
        announce_notes();
    }
    announce_notes();
    render();
    nl_snapshot_feed(keys, snap_key, render);
    return 0;
}
