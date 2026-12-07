/*
 * unit.c - Unit tests for the terminal layer (tui.c) and the interface
 *          helpers of hoplab (line editing, key names, Markdown, input
 *          fields). Built and run by `make unit`; no terminal needed: the
 *          drawing tests use the off-screen frame of tui_init_virtual.
 */
#include "nl_int.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_run, g_fail;
static const char *g_test = "";

#define CHECK(cond) check((cond) != 0, #cond, __FILE__, __LINE__, NULL)
#define CHECKF(cond, ...) check((cond) != 0, #cond, __FILE__, __LINE__, __VA_ARGS__)
#define CHECK_EQ(a, b) check_eq((long)(a), (long)(b), #a, #b, __FILE__, __LINE__)
#define CHECK_STR(a, b) check_str((a), (b), #a, __FILE__, __LINE__)

static void check(int ok, const char *what, const char *file, int line, const char *fmt, ...)
{
    g_run++;
    if (ok)
        return;
    g_fail++;
    printf("FAIL  %s  %s:%d  %s", g_test, file, line, what);
    if (fmt) {
        va_list ap;
        printf("  (");
        va_start(ap, fmt);
        vprintf(fmt, ap);
        va_end(ap);
        printf(")");
    }
    printf("\n");
}

static void check_eq(long a, long b, const char *ea, const char *eb, const char *file, int line)
{
    g_run++;
    if (a == b)
        return;
    g_fail++;
    printf("FAIL  %s  %s:%d  %s == %s  (%ld != %ld)\n", g_test, file, line, ea, eb, a, b);
}

static void check_str(const char *a, const char *b, const char *ea, const char *file, int line)
{
    g_run++;
    if (a && b && strcmp(a, b) == 0)
        return;
    g_fail++;
    printf("FAIL  %s  %s:%d  %s: \"%s\" != \"%s\"\n", g_test, file, line, ea, a ? a : "(null)", b ? b : "(null)");
}

/* ------------------------------------------------------------------ */
/* Keys                                                               */
/* ------------------------------------------------------------------ */

static int parse(const char *bytes, int n, int *used, tui_mouse_ev *m)
{
    return tui_key_parse((const unsigned char *)bytes, n < 0 ? (int)strlen(bytes) : n, used, m);
}

static void expect_key(const char *bytes, int key, int used_want)
{
    int used = -1, k = parse(bytes, -1, &used, NULL);

    CHECKF(k == key, "bytes \"%s\": key %d, want %d", bytes + (bytes[0] == 27), k, key);
    CHECKF(used == used_want, "bytes \"%s\": used %d, want %d", bytes + (bytes[0] == 27), used, used_want);
}

static void test_keys(void)
{
    int used, i;
    char buf[80];

    g_test = "keys";
    /* plain keys */
    expect_key("a", 'a', 1);
    expect_key("Z", 'Z', 1);
    expect_key(" ", ' ', 1);
    expect_key("~", '~', 1);
    expect_key("\r", TK_ENTER, 1);
    expect_key("\n", TK_ENTER, 1);
    expect_key("\t", TK_TAB, 1);
    expect_key("\177", TK_BACKSPACE, 1);
    expect_key("\b", TK_BACKSPACE, 1);
    expect_key("\001", TK_CTRL('a'), 1);
    expect_key("\014", TK_CTRL('l'), 1);
    expect_key("\027", TK_CTRL('w'), 1);
    /* only the first key of several is taken */
    expect_key("ab", 'a', 1);
    /* cursor keys, normal and application mode, with modifiers */
    expect_key("\033[A", TK_UP, 3);
    expect_key("\033[B", TK_DOWN, 3);
    expect_key("\033[C", TK_RIGHT, 3);
    expect_key("\033[D", TK_LEFT, 3);
    expect_key("\033OA", TK_UP, 3);
    expect_key("\033OB", TK_DOWN, 3);
    expect_key("\033OC", TK_RIGHT, 3);
    expect_key("\033OD", TK_LEFT, 3);
    expect_key("\033[1;5A", TK_UP, 6);
    expect_key("\033[1;2D", TK_LEFT, 6);
    expect_key("\033[1;3C", TK_RIGHT, 6);
    /* Home / End in all their spellings */
    expect_key("\033[H", TK_HOME, 3);
    expect_key("\033[F", TK_END, 3);
    expect_key("\033OH", TK_HOME, 3);
    expect_key("\033OF", TK_END, 3);
    expect_key("\033[1~", TK_HOME, 4);
    expect_key("\033[4~", TK_END, 4);
    expect_key("\033[7~", TK_HOME, 4);
    expect_key("\033[8~", TK_END, 4);
    /* editing and paging */
    expect_key("\033[2~", TK_INSERT, 4);
    expect_key("\033[3~", TK_DEL, 4);
    expect_key("\033[5~", TK_PGUP, 4);
    expect_key("\033[6~", TK_PGDN, 4);
    expect_key("\033[5;5~", TK_PGUP, 6);
    expect_key("\033[Z", TK_BTAB, 3);
    expect_key("\033OP", TK_F1, 3);
    expect_key("\033[11~", TK_F1, 5);
    expect_key("\033[P", TK_F1, 3);
    expect_key("\033OM", TK_ENTER, 3);
    expect_key("\033[[A", TK_F1, 4);           /* the Linux console */
    expect_key("\033[[E", TK_NONE, 4);         /* its F5: swallowed */
    /* keys nobody uses here are swallowed whole, not typed as text */
    expect_key("\033[15~", TK_NONE, 5);
    expect_key("\033[200~", TK_NONE, 6);       /* bracketed paste start */
    expect_key("\033[I", TK_NONE, 3);          /* focus in */
    expect_key("\033[?1;2c", TK_NONE, 7);      /* device attributes */
    expect_key("\033OX", TK_NONE, 3);
    /* Alt+key: Esc, then the key on its own */
    expect_key("\033x", TK_ESC, 1);
    expect_key("\033\033", TK_ESC, 1);

    /* incomplete sequences wait for more */
    CHECK_EQ(parse("\033", 1, &used, NULL), TK_MORE);
    CHECK_EQ(parse("\033[", 2, &used, NULL), TK_MORE);
    CHECK_EQ(parse("\033[1;5", 5, &used, NULL), TK_MORE);
    CHECK_EQ(parse("\033O", 2, &used, NULL), TK_MORE);
    CHECK_EQ(parse("\033[<0;10", -1, &used, NULL), TK_MORE);
    CHECK_EQ(parse("\033[M ", 4, &used, NULL), TK_MORE);
    CHECK_EQ(parse("\033[[", 3, &used, NULL), TK_MORE);
    CHECK_EQ(parse("", 0, &used, NULL), TK_NONE);
    CHECK_EQ(used, 0);

    /* a sequence interrupted by a control byte is dropped up to it */
    CHECK_EQ(parse("\033[1\nx", -1, &used, NULL), TK_NONE);
    CHECK_EQ(used, 3);
    /* an absurdly long one is discarded, not waited for forever */
    snprintf(buf, sizeof(buf), "\033[");
    for (i = 2; i < 70; i++)
        buf[i] = '1';
    buf[70] = '\0';
    CHECK_EQ(parse(buf, 70, &used, NULL), TK_NONE);
    CHECK(used > 0 && used <= 70);
}

static void test_utf8_keys(void)
{
    int used;
    char out[5];

    g_test = "utf8 keys";
    CHECK_EQ(parse("\xc3\xa8", -1, &used, NULL), TK_UTF8 | 0xE8);          /* è */
    CHECK_EQ(used, 2);
    CHECK_EQ(parse("\xe2\x82\xac", -1, &used, NULL), TK_UTF8 | 0x20AC);    /* € */
    CHECK_EQ(used, 3);
    CHECK_EQ(parse("\xf0\x9f\x98\x80", -1, &used, NULL), TK_UTF8 | 0x1F600);
    CHECK_EQ(used, 4);
    CHECK_EQ(parse("\xe6\x97\xa5", -1, &used, NULL), TK_UTF8 | 0x65E5);    /* 日 */
    /* incomplete: wait */
    CHECK_EQ(parse("\xe2\x82", 2, &used, NULL), TK_MORE);
    CHECK_EQ(parse("\xf0\x9f", 2, &used, NULL), TK_MORE);
    /* broken, overlong, surrogates, out of range, C1 controls: refused */
    CHECK_EQ(parse("\xe2" "a", 2, &used, NULL), TK_NONE);
    CHECK_EQ(used, 1);
    CHECK_EQ(parse("\x80", 1, &used, NULL), TK_NONE);
    CHECK_EQ(used, 1);
    CHECK_EQ(parse("\xff", 1, &used, NULL), TK_NONE);
    CHECK_EQ(parse("\xc0\xaf", 2, &used, NULL), TK_NONE);                   /* overlong '/' */
    CHECK_EQ(parse("\xe0\x80\xaf", 3, &used, NULL), TK_NONE);
    CHECK_EQ(parse("\xed\xa0\x80", 3, &used, NULL), TK_NONE);               /* surrogate */
    CHECK_EQ(parse("\xf4\x90\x80\x80", 4, &used, NULL), TK_NONE);           /* > U+10FFFF */
    CHECK_EQ(parse("\xc2\x85", 2, &used, NULL), TK_NONE);                   /* NEL (C1) */
    CHECK_EQ(parse("\xc2\x9b", 2, &used, NULL), TK_NONE);                   /* CSI (C1) */
    CHECK_EQ(parse("\xc2\xa0", 2, &used, NULL), TK_UTF8 | 0xA0);            /* no-break space */

    /* back to bytes */
    CHECK_EQ(tui_key_utf8('a', out), 1);
    CHECK_STR(out, "a");
    CHECK_EQ(tui_key_utf8(TK_UTF8 | 0xE8, out), 2);
    CHECK_STR(out, "è");
    CHECK_EQ(tui_key_utf8(TK_UTF8 | 0x20AC, out), 3);
    CHECK_STR(out, "€");
    CHECK_EQ(tui_key_utf8(TK_UTF8 | 0x1F600, out), 4);
    CHECK_STR(out, "\xf0\x9f\x98\x80");
    CHECK_EQ(tui_key_utf8(TK_UP, out), 0);
    CHECK_EQ(tui_key_utf8(TK_ENTER, out), 0);
    CHECK_EQ(tui_key_utf8(TK_CTRL('a'), out), 0);
    CHECK_EQ(tui_key_utf8(127, out), 0);
}

static void test_mouse(void)
{
    tui_mouse_ev m;
    int used;

    g_test = "mouse";
    /* SGR: button;x;y, 1-based; M press, m release */
    memset(&m, 0, sizeof(m));
    CHECK_EQ(parse("\033[<0;10;5M", -1, &used, &m), TK_MOUSE);
    CHECK_EQ(used, 10);
    CHECK_EQ(m.button, TUI_MB_LEFT);
    CHECK_EQ(m.x, 9);
    CHECK_EQ(m.y, 4);
    CHECK_EQ(m.press, 1);
    CHECK_EQ(parse("\033[<0;10;5m", -1, &used, &m), TK_MOUSE);
    CHECK_EQ(m.press, 0);
    CHECK_EQ(parse("\033[<2;1;1M", -1, &used, &m), TK_MOUSE);
    CHECK_EQ(m.button, TUI_MB_RIGHT);
    CHECK_EQ(m.x, 0);
    CHECK_EQ(parse("\033[<64;3;4M", -1, &used, &m), TK_MOUSE);
    CHECK_EQ(m.button, TUI_MB_WHEEL_UP);
    CHECK_EQ(parse("\033[<65;3;4M", -1, &used, &m), TK_MOUSE);
    CHECK_EQ(m.button, TUI_MB_WHEEL_DOWN);
    /* large coordinates (SGR has no 223 limit) */
    CHECK_EQ(parse("\033[<0;300;120M", -1, &used, &m), TK_MOUSE);
    CHECK_EQ(m.x, 299);
    CHECK_EQ(m.y, 119);
    /* motion and horizontal wheel mean nothing here */
    CHECK_EQ(parse("\033[<32;3;4M", -1, &used, &m), TK_NONE);
    CHECK_EQ(parse("\033[<66;3;4M", -1, &used, &m), TK_NONE);
    /* malformed: too few numbers */
    CHECK_EQ(parse("\033[<0;3M", -1, &used, &m), TK_NONE);
    /* X10: ESC [ M b x y, each + 32 (coordinates + 33) */
    CHECK_EQ(parse("\033[M !\"", -1, &used, &m), TK_MOUSE);
    CHECK_EQ(used, 6);
    CHECK_EQ(m.button, TUI_MB_LEFT);
    CHECK_EQ(m.x, 0);
    CHECK_EQ(m.y, 1);
    CHECK_EQ(m.press, 1);
    CHECK_EQ(parse("\033[M#!!", -1, &used, &m), TK_MOUSE);              /* release */
    CHECK_EQ(m.press, 0);
    CHECK_EQ(parse("\033[M`!!", -1, &used, &m), TK_MOUSE);              /* wheel up */
    CHECK_EQ(m.button, TUI_MB_WHEEL_UP);

    /* tokens used by `snapshot --keys` */
    CHECK(nl_mouse_token("click:3,4", &m));
    CHECK_EQ(m.button, TUI_MB_LEFT);
    CHECK_EQ(m.x, 3);
    CHECK_EQ(m.y, 4);
    CHECK(nl_mouse_token("wheel-down:0,0", &m));
    CHECK_EQ(m.button, TUI_MB_WHEEL_DOWN);
    CHECK(nl_mouse_token("wheel-up:10,2", &m));
    CHECK_EQ(m.button, TUI_MB_WHEEL_UP);
    CHECK(!nl_mouse_token("click:3", &m));
    CHECK(!nl_mouse_token("click", &m));
    CHECK(!nl_mouse_token("tap:1,2", &m));
}

static void test_key_names(void)
{
    g_test = "key names";
    CHECK_EQ(nl_key_name("Up"), TK_UP);
    CHECK_EQ(nl_key_name("Down"), TK_DOWN);
    CHECK_EQ(nl_key_name("PgUp"), TK_PGUP);
    CHECK_EQ(nl_key_name("PageDown"), TK_PGDN);
    CHECK_EQ(nl_key_name("Enter"), TK_ENTER);
    CHECK_EQ(nl_key_name("Esc"), TK_ESC);
    CHECK_EQ(nl_key_name("Tab"), TK_TAB);
    CHECK_EQ(nl_key_name("BTab"), TK_BTAB);
    CHECK_EQ(nl_key_name("Space"), ' ');
    CHECK_EQ(nl_key_name("Backspace"), TK_BACKSPACE);
    CHECK_EQ(nl_key_name("F1"), TK_F1);
    CHECK_EQ(nl_key_name("C-l"), TK_CTRL('l'));
    CHECK_EQ(nl_key_name("C-a"), 1);
    CHECK_EQ(nl_key_name("x"), 'x');
    CHECK_EQ(nl_key_name("è"), TK_UTF8 | 0xE8);
    CHECK_EQ(nl_key_name("xy"), TK_NONE);              /* a word, not a key */
    CHECK_EQ(nl_key_name(""), TK_NONE);
    CHECK_EQ(nl_key_name(NULL), TK_NONE);
    CHECK_EQ(nl_key_name("up"), TK_NONE);              /* names are case-sensitive */
}

/* ------------------------------------------------------------------ */
/* Line editing                                                       */
/* ------------------------------------------------------------------ */

static void type(char *buf, size_t size, int *cur, const char *keys)
{
    const unsigned char *p = (const unsigned char *)keys;
    int left = (int)strlen(keys), used;

    while (left > 0) {
        int k = tui_key_parse(p, left, &used, NULL);
        if (used <= 0)
            break;
        if (k >= 0)
            nl_line_edit(buf, size, cur, k);
        p += used;
        left -= used;
    }
}

static void test_line_edit(void)
{
    char b[16] = "";
    int cur = 0;

    g_test = "line edit";
    type(b, sizeof(b), &cur, "hello");
    CHECK_STR(b, "hello");
    CHECK_EQ(cur, 5);
    nl_line_edit(b, sizeof(b), &cur, TK_LEFT);
    nl_line_edit(b, sizeof(b), &cur, TK_LEFT);
    nl_line_edit(b, sizeof(b), &cur, 'X');
    CHECK_STR(b, "helXlo");
    CHECK_EQ(cur, 4);
    nl_line_edit(b, sizeof(b), &cur, TK_BACKSPACE);
    CHECK_STR(b, "hello");
    nl_line_edit(b, sizeof(b), &cur, TK_DEL);
    CHECK_STR(b, "helo");
    nl_line_edit(b, sizeof(b), &cur, TK_HOME);
    CHECK_EQ(cur, 0);
    nl_line_edit(b, sizeof(b), &cur, TK_BACKSPACE);     /* nothing before */
    CHECK_STR(b, "helo");
    nl_line_edit(b, sizeof(b), &cur, TK_LEFT);
    CHECK_EQ(cur, 0);
    nl_line_edit(b, sizeof(b), &cur, TK_END);
    CHECK_EQ(cur, 4);
    nl_line_edit(b, sizeof(b), &cur, TK_DEL);           /* nothing after */
    CHECK_STR(b, "helo");
    nl_line_edit(b, sizeof(b), &cur, TK_RIGHT);
    CHECK_EQ(cur, 4);
    nl_line_edit(b, sizeof(b), &cur, TK_CTRL('a'));
    CHECK_EQ(cur, 0);
    nl_line_edit(b, sizeof(b), &cur, TK_CTRL('e'));
    CHECK_EQ(cur, 4);

    /* UTF-8: the cursor moves by characters, deletion takes whole ones */
    strcpy(b, "");
    cur = 0;
    type(b, sizeof(b), &cur, "a\xc3\xa8" "b\xe2\x82\xac");    /* a è b € */
    CHECK_STR(b, "aèb€");
    CHECK_EQ(cur, 7);
    nl_line_edit(b, sizeof(b), &cur, TK_LEFT);
    CHECK_EQ(cur, 4);
    nl_line_edit(b, sizeof(b), &cur, TK_LEFT);
    CHECK_EQ(cur, 3);
    nl_line_edit(b, sizeof(b), &cur, TK_LEFT);
    CHECK_EQ(cur, 1);
    nl_line_edit(b, sizeof(b), &cur, TK_DEL);
    CHECK_STR(b, "ab€");
    nl_line_edit(b, sizeof(b), &cur, TK_END);
    nl_line_edit(b, sizeof(b), &cur, TK_BACKSPACE);
    CHECK_STR(b, "ab");
    CHECK_EQ(cur, 2);
    /* a cursor in the middle of a character is moved to its start */
    strcpy(b, "è");
    cur = 1;
    nl_line_edit(b, sizeof(b), &cur, 'x');
    CHECK_STR(b, "xè");
    /* out-of-range cursors are clamped */
    strcpy(b, "abc");
    cur = 99;
    nl_line_edit(b, sizeof(b), &cur, 'd');
    CHECK_STR(b, "abcd");
    cur = -5;
    nl_line_edit(b, sizeof(b), &cur, 'z');
    CHECK_STR(b, "zabcd");

    /* a full buffer takes no more, and never half a character */
    strcpy(b, "0123456789abcd");                          /* 14 of 15 */
    cur = 14;
    CHECK_EQ(nl_line_edit(b, sizeof(b), &cur, TK_UTF8 | 0xE8), 1);
    CHECK_STR(b, "0123456789abcd");
    nl_line_edit(b, sizeof(b), &cur, 'e');
    CHECK_STR(b, "0123456789abcde");
    nl_line_edit(b, sizeof(b), &cur, 'f');
    CHECK_STR(b, "0123456789abcde");
    CHECK_EQ((int)strlen(b), 15);

    /* Ctrl+U, Ctrl+K, Ctrl+W */
    strcpy(b, "link r1 r2 down");
    cur = 10;
    nl_line_edit(b, sizeof(b), &cur, TK_CTRL('k'));
    CHECK_STR(b, "link r1 r2");
    nl_line_edit(b, sizeof(b), &cur, TK_CTRL('w'));
    CHECK_STR(b, "link r1 ");
    nl_line_edit(b, sizeof(b), &cur, TK_CTRL('w'));
    CHECK_STR(b, "link ");
    nl_line_edit(b, sizeof(b), &cur, TK_CTRL('w'));
    CHECK_STR(b, "");
    nl_line_edit(b, sizeof(b), &cur, TK_CTRL('w'));
    CHECK_STR(b, "");
    strcpy(b, "abc");
    cur = 2;
    nl_line_edit(b, sizeof(b), &cur, TK_CTRL('u'));
    CHECK_STR(b, "");
    CHECK_EQ(cur, 0);

    /* keys that are not editing are left to the caller */
    strcpy(b, "abc");
    cur = 3;
    CHECK_EQ(nl_line_edit(b, sizeof(b), &cur, TK_UP), 0);
    CHECK_EQ(nl_line_edit(b, sizeof(b), &cur, TK_ENTER), 0);
    CHECK_EQ(nl_line_edit(b, sizeof(b), &cur, TK_ESC), 0);
    CHECK_EQ(nl_line_edit(b, sizeof(b), &cur, TK_MOUSE), 0);
    CHECK_EQ(nl_line_edit(b, sizeof(b), &cur, TK_CTRL('l')), 0);
    CHECK_STR(b, "abc");
}

/* ------------------------------------------------------------------ */
/* Width, drawing, clipping, regions                                  */
/* ------------------------------------------------------------------ */

static const char *row(int y)
{
    static char out[4096];
    size_t l;

    tui_row_text(y, out, sizeof(out));
    for (l = strlen(out); l > 0 && out[l - 1] == ' '; l--)
        out[l - 1] = '\0';
    return out;
}

static void set_mode(int color, int glyphs)
{
    tui_caps c = *tui_get_caps();

    c.color = color;
    c.glyphs = glyphs;
    c.screen = 1;
    tui_set_caps(&c);
}

static void test_width(void)
{
    g_test = "width";
    CHECK_EQ(tui_cp_width('a'), 1);
    CHECK_EQ(tui_cp_width(0xE8), 1);           /* è */
    CHECK_EQ(tui_cp_width(0x65E5), 2);         /* 日 */
    CHECK_EQ(tui_cp_width(0xAC00), 2);         /* 가 */
    CHECK_EQ(tui_cp_width(0x1F600), 2);        /* emoji */
    CHECK_EQ(tui_cp_width(0xFF21), 2);         /* fullwidth A */
    CHECK_EQ(tui_cp_width(0x0301), 0);         /* combining acute */
    CHECK_EQ(tui_cp_width(0x200B), 0);         /* zero width space */
    CHECK_EQ(tui_text_width("hello"), 5);
    CHECK_EQ(tui_text_width(""), 0);
    CHECK_EQ(tui_text_width(T_BOLD "ab" T_RESET T_DATA "c"), 3);
    CHECK_EQ(tui_text_width("日本"), 4);
    CHECK_EQ(tui_text_width("e\xcc\x81"), 1);   /* e + combining */
    CHECK_EQ(tui_text_width("─│●◆▣"), 5);
    /* invalid UTF-8 (a file in Latin-1, a truncated name): finite, never negative */
    CHECK(tui_text_width("\xff\xfe") >= 0 && tui_text_width("\xff\xfe") <= 2);
    CHECK(tui_text_width("caf\xe9") >= 3 && tui_text_width("caf\xe9") <= 4);
    CHECK(tui_text_width("\xe2\x82") <= 2);       /* a character cut in half */
    CHECK(tui_text_width("\x80\x80\x80") <= 3);   /* continuation bytes alone */
}

static void test_draw(void)
{
    tstyle st;
    const char *g;

    g_test = "draw";
    set_mode(TUI_COLOR_256, TUI_GLYPH_UTF8);
    CHECK(tui_init_virtual(20, 6));
    CHECK_EQ(tui_width(), 20);
    CHECK_EQ(tui_height(), 6);
    CHECK(tui_frame_begin());
    /* text cut to its width ends with an ellipsis */
    tui_print(0, 0, 10, TS(C_TEXT, C_DEFAULT, 0), "abcdefghijklmnop");
    tui_print(0, 1, 5, TS(C_TEXT, C_DEFAULT, 0), "abcde");
    tui_print(0, 2, 0, TS(C_TEXT, C_DEFAULT, 0), "nothing");
    tui_print(0, 3, -1, TS(C_TEXT, C_DEFAULT, 0), "nothing");
    /* a wide character that does not fit is not split in half */
    tui_print(0, 4, 3, TS(C_TEXT, C_DEFAULT, 0), "a日本");
    /* text past the right edge of the screen is cut there */
    tui_print(17, 5, 10, TS(C_TEXT, C_DEFAULT, 0), "xyzw");
    tui_frame_end();
    CHECK_STR(row(0), "abcdefghi…");
    CHECK_STR(row(1), "abcde");
    CHECK_STR(row(2), "");
    CHECK_STR(row(3), "");
    CHECK(strcmp(row(4), "a日") == 0 || strcmp(row(4), "a…") == 0);
    CHECK_STR(row(5), "                 xyz");
    g = tui_cell(0, 0, &st);
    CHECK_STR(g, "a");
    CHECK_EQ(st.fg, C_TEXT);
    CHECK(tui_cell(-1, 0, &st) == NULL || tui_cell(-1, 0, &st)[0] == '\0');
    CHECK(tui_cell(99, 99, &st) == NULL || tui_cell(99, 99, &st)[0] == '\0');

    /* control characters from a scenario file never reach the terminal */
    tui_frame_begin();
    tui_print(0, 0, 20, TS(C_TEXT, C_DEFAULT, 0), "a\033[31mb\x07" "c");
    tui_print(0, 1, 20, TS(C_TEXT, C_DEFAULT, 0), "x\xc2\x9by");
    tui_print(0, 2, 20, TS(C_TEXT, C_DEFAULT, 0), "bad\xff" "byte");
    tui_frame_end();
    CHECK(strchr(row(0), 27) == NULL);
    CHECK(strchr(row(0), 7) == NULL);
    CHECK(strstr(row(1), "\xc2\x9b") == NULL);
    CHECK(strstr(row(2), "bad") == row(2));
    {
        size_t len;
        const char *out = tui_virtual_output(&len);
        size_t i;
        int esc_ok = 1;
        /* the only escape sequences sent are our own (CSI/OSC), never a bare BEL */
        for (i = 0; out && i < len; i++)
            if (out[i] == 7)
                esc_ok = 0;
        CHECK(esc_ok);
    }

    /* overwriting half of a wide character blanks the other half */
    tui_frame_begin();
    tui_print(0, 0, 20, TS(C_TEXT, C_DEFAULT, 0), "日本語");
    tui_put(1, 0, TS(C_TEXT, C_DEFAULT, 0), "x");
    tui_frame_end();
    CHECK_STR(row(0), " x本語");
}

static void test_clip_regions(void)
{
    int i;

    g_test = "clip and regions";
    set_mode(TUI_COLOR_256, TUI_GLYPH_UTF8);
    tui_init_virtual(20, 6);
    tui_frame_begin();
    tui_clip_push(2, 1, 5, 2);
    tui_print(0, 0, 20, TS(C_TEXT, C_DEFAULT, 0), "outside");
    tui_print(0, 1, 20, TS(C_TEXT, C_DEFAULT, 0), "0123456789");
    /* a nested clip is the intersection */
    tui_clip_push(4, 0, 10, 10);
    tui_print(0, 2, 20, TS(C_TEXT, C_DEFAULT, 0), "abcdefghij");
    tui_clip_pop();
    tui_clip_pop();
    tui_clip_pop();                     /* one too many: harmless */
    tui_print(0, 3, 20, TS(C_TEXT, C_DEFAULT, 0), "free again");
    /* too many pushes: harmless too */
    for (i = 0; i < 20; i++)
        tui_clip_push(0, 0, 20, 6);
    for (i = 0; i < 20; i++)
        tui_clip_pop();
    tui_print(0, 4, 20, TS(C_TEXT, C_DEFAULT, 0), "still drawing");
    tui_frame_end();
    CHECK_STR(row(0), "");
    CHECK_STR(row(1), "  23456");
    CHECK_STR(row(2), "    efg");
    CHECK_STR(row(3), "free again");
    CHECK_STR(row(4), "still drawing");

    /* regions: the last drawn wins; outside any, -1 */
    tui_frame_begin();
    tui_region(0, 0, 10, 5, 1);
    tui_region(2, 2, 3, 1, 2);
    tui_region(5, 0, 2, 1, TUI_REGION_KEY + 'q');
    tui_frame_end();
    CHECK_EQ(tui_region_at(0, 0), 1);
    CHECK_EQ(tui_region_at(3, 2), 2);
    CHECK_EQ(tui_region_at(5, 2), 1);
    CHECK_EQ(tui_region_at(15, 0), -1);
    CHECK_EQ(tui_region_at(-1, -1), -1);
    {
        tui_mouse_ev m = { TUI_MB_LEFT, 6, 0, 1 };
        CHECK_EQ(tui_click_key(&m), 'q');
        m.x = 1;
        CHECK_EQ(tui_click_key(&m), TK_NONE);
        m.x = 6;
        m.button = TUI_MB_WHEEL_UP;
        CHECK_EQ(tui_click_key(&m), TK_NONE);           /* the wheel types nothing */
    }
    /* regions are per frame */
    tui_frame_begin();
    tui_frame_end();
    CHECK_EQ(tui_region_at(0, 0), -1);
}

static void test_check_frame(void)
{
    char report[400];

    g_test = "frame check";
    set_mode(TUI_COLOR_256, TUI_GLYPH_UTF8);
    tui_init_virtual(30, 8);
    /* a clean box */
    tui_frame_begin();
    tui_box(0, 0, 10, 5, TS(C_BORDER, C_DEFAULT, 0), "title that is far too long for the box");
    tui_print(1, 1, 8, TS(C_TEXT, C_DEFAULT, 0), "inside the box text");
    tui_frame_end();
    CHECK_EQ(tui_check_frame(report, sizeof(report)), 0);
    /* text over the right border */
    tui_frame_begin();
    tui_box(0, 0, 10, 5, TS(C_BORDER, C_DEFAULT, 0), NULL);
    tui_print(1, 2, 20, TS(C_TEXT, C_DEFAULT, 0), "this runs out of the box");
    tui_frame_end();
    CHECK(tui_check_frame(report, sizeof(report)) > 0);
    CHECK(strstr(report, "right") != NULL);
    /* over the left border */
    tui_frame_begin();
    tui_box(5, 0, 10, 5, TS(C_BORDER, C_DEFAULT, 0), NULL);
    tui_print(0, 3, 8, TS(C_TEXT, C_DEFAULT, 0), "abcdefgh");
    tui_frame_end();
    CHECK(tui_check_frame(report, sizeof(report)) > 0);
    CHECK(strstr(report, "left") != NULL);
    /* a box drawn later on top (a dialog) is fine */
    tui_frame_begin();
    tui_box(0, 0, 20, 8, TS(C_BORDER, C_DEFAULT, 0), NULL);
    tui_box(15, 2, 10, 4, TS(C_BORDER, C_DEFAULT, 0), NULL);
    tui_frame_end();
    CHECK_EQ(tui_check_frame(report, sizeof(report)), 0);
    /* a scroll bar on a border is part of it */
    tui_frame_begin();
    tui_box(0, 0, 10, 8, TS(C_BORDER, C_DEFAULT, 0), NULL);
    tui_scrollbar(9, 1, 6, 100, 50, 6);
    tui_frame_end();
    CHECK_EQ(tui_check_frame(report, sizeof(report)), 0);
    /* invalid UTF-8 inside a box stays inside it */
    tui_frame_begin();
    tui_box(0, 0, 10, 5, TS(C_BORDER, C_DEFAULT, 0), NULL);
    tui_print(1, 1, 8, TS(C_TEXT, C_DEFAULT, 0), "\xff\xfe\xe2\x82" "caf\xe9 \x80\x80\x80\x80\x80\x80\x80");
    tui_print(1, 2, 8, TS(C_TEXT, C_DEFAULT, 0), "\xf0\x9f\x98");          /* the start of an emoji */
    tui_frame_end();
    CHECK_EQ(tui_check_frame(report, sizeof(report)), 0);
    /* a tiny report buffer is never overrun */
    tui_frame_begin();
    tui_box(0, 0, 10, 8, TS(C_BORDER, C_DEFAULT, 0), NULL);
    tui_print(0, 1, 30, TS(C_TEXT, C_DEFAULT, 0), "xxxxxxxxxxxxxxxxxxxxxxxx");
    tui_print(0, 2, 30, TS(C_TEXT, C_DEFAULT, 0), "xxxxxxxxxxxxxxxxxxxxxxxx");
    tui_frame_end();
    {
        char tiny[8];
        memset(tiny, 'Z', sizeof(tiny));
        CHECK(tui_check_frame(tiny, 5) > 0);
        CHECK(memchr(tiny, '\0', 5) != NULL);
        CHECK_EQ(tiny[5], 'Z');
    }
}

static void test_widgets(void)
{
    int i, thumb = 0, first = -1, last = -1, n;
    tui_keyhint k[] = { { "a", "first", 'a' }, { "b", "second", 'b' }, { "c", "third", 'c' } };

    g_test = "widgets";
    set_mode(TUI_COLOR_256, TUI_GLYPH_UTF8);
    tui_init_virtual(40, 12);
    /* a scroll bar only when there is something to scroll */
    tui_frame_begin();
    tui_scrollbar(0, 0, 10, 5, 0, 10);
    tui_scrollbar(1, 0, 10, 10, 0, 10);
    tui_scrollbar(2, 0, 10, 0, 0, 10);
    tui_scrollbar(3, 0, 0, 100, 0, 10);
    tui_scrollbar(4, 0, 10, 100, 0, 10);        /* at the top */
    tui_scrollbar(5, 0, 10, 100, 90, 10);       /* at the bottom */
    tui_scrollbar(6, 0, 10, 100, 500, 10);      /* past the end: clamped */
    tui_scrollbar(7, 0, 10, 100, -7, 10);       /* before the start: clamped */
    tui_frame_end();
    for (i = 0; i < 10; i++) {
        CHECK_STR(tui_cell(0, i, NULL), " ");
        CHECK_STR(tui_cell(1, i, NULL), " ");
        CHECK_STR(tui_cell(2, i, NULL), " ");
        CHECK_STR(tui_cell(3, i, NULL), " ");
    }
    for (i = 0; i < 10; i++)
        if (!strcmp(tui_cell(4, i, NULL), "┃")) {
            thumb++;
            if (first < 0)
                first = i;
            last = i;
        }
    CHECK_EQ(thumb, 1);
    CHECK_EQ(first, 0);
    CHECK_STR(tui_cell(5, 9, NULL), "┃");
    CHECK_STR(tui_cell(6, 9, NULL), "┃");
    CHECK_STR(tui_cell(7, 0, NULL), "┃");
    (void)last;

    /* key hints: what does not fit is left out whole */
    tui_frame_begin();
    n = tui_keyhints(0, 0, 40, TS(C_DIM, C_PANEL, 0), k, 3);
    tui_keyhints(0, 1, 14, TS(C_DIM, C_PANEL, 0), k, 3);
    tui_keyhints(0, 2, 2, TS(C_DIM, C_PANEL, 0), k, 3);
    tui_frame_end();
    CHECK(n > 0 && n <= 40);
    CHECK(strstr(row(0), "third") != NULL);
    CHECK(strstr(row(1), "first") != NULL);
    CHECK(strstr(row(1), "third") == NULL);
    CHECK(strstr(row(1), "thi") == NULL);       /* no half hint */
    CHECK_STR(row(2), "");
    {
        tui_mouse_ev m = { TUI_MB_LEFT, 1, 0, 1 };
        CHECK_EQ(tui_click_key(&m), 'a');
    }

    /* bars: any value, never wider than asked */
    tui_frame_begin();
    tui_bar(0, 0, 10, 0.5, C_DATA);
    tui_bar(0, 1, 10, -3, C_DATA);
    tui_bar(0, 2, 10, 7, C_DATA);
    tui_bar(0, 3, 10, NAN, C_DATA);
    tui_bar(0, 4, 10, INFINITY, C_DATA);
    tui_bar(0, 5, 0, 0.5, C_DATA);
    tui_bar(0, 6, -4, 0.5, C_DATA);
    tui_frame_end();
    for (i = 0; i < 7; i++)
        CHECKF(tui_text_width(row(i)) <= 10, "bar %d is %d wide", i, tui_text_width(row(i)));
    CHECK_STR(tui_cell(9, 2, NULL), "█");

    /* boxes of any size, even degenerate */
    tui_frame_begin();
    tui_box(0, 0, 1, 1, TS(C_BORDER, C_DEFAULT, 0), "x");
    tui_box(0, 0, 0, 0, TS(C_BORDER, C_DEFAULT, 0), NULL);
    tui_box(-5, -5, 3, 3, TS(C_BORDER, C_DEFAULT, 0), NULL);
    tui_box(35, 10, 20, 20, TS(C_BORDER, C_DEFAULT, 0), "off the edge");
    tui_frame_end();
    CHECK(1);

    /* the "too small" notice fits in any window */
    tui_init_virtual(12, 4);
    tui_frame_begin();
    tui_too_small(80, 24);
    tui_frame_end();
    for (i = 0; i < 4; i++)
        CHECK(tui_text_width(row(i)) <= 12);
    tui_init_virtual(1, 1);
    tui_frame_begin();
    tui_too_small(80, 24);
    tui_frame_end();
    CHECK(1);
}

static void test_input_field(void)
{
    char b[64];
    int cur;

    g_test = "input field";
    set_mode(TUI_COLOR_256, TUI_GLYPH_UTF8);
    tui_init_virtual(30, 3);
    /* short text: as it is, cursor after it */
    tui_frame_begin();
    nl_ui_input(0, 0, 10, "abc", 3, TS(C_TEXT, C_PANEL, 0), 1, NULL);
    tui_frame_end();
    CHECK_STR(row(0), "abc");
    /* longer than the field: it scrolls so the cursor stays in view */
    strcpy(b, "0123456789abcdefghij");
    cur = 20;
    tui_frame_begin();
    nl_ui_input(0, 0, 10, b, cur, TS(C_TEXT, C_PANEL, 0), 1, NULL);
    nl_ui_input(0, 1, 10, b, 0, TS(C_TEXT, C_PANEL, 0), 1, NULL);
    nl_ui_input(0, 2, 10, "", 0, TS(C_TEXT, C_PANEL, 0), 0, "type here please");
    tui_frame_end();
    CHECK(strstr(row(0), "hij") != NULL);
    CHECK(strncmp(row(0), "…", 3) == 0);
    CHECK(strncmp(row(1), "012345678", 9) == 0);
    CHECK(strncmp(row(2), "type here", 9) == 0);
    CHECK(tui_text_width(row(0)) <= 10);
    CHECK(tui_text_width(row(2)) <= 10);
    /* wide characters scroll too */
    tui_frame_begin();
    nl_ui_input(0, 0, 6, "日本語日本語", (int)strlen("日本語日本語"), TS(C_TEXT, C_PANEL, 0), 1, NULL);
    nl_ui_input(0, 1, 0, "zero", 0, TS(C_TEXT, C_PANEL, 0), 1, NULL);
    tui_frame_end();
    CHECK(tui_text_width(row(0)) <= 6);
    CHECK_STR(row(1), "");
}

/* ------------------------------------------------------------------ */
/* Terminals: detection, glyphs, colours                              */
/* ------------------------------------------------------------------ */

static const char *const *g_env;

static const char *fake_env(const char *name)
{
    int i;
    size_t n = strlen(name);

    for (i = 0; g_env[i]; i++)
        if (!strncmp(g_env[i], name, n) && g_env[i][n] == '=')
            return g_env[i] + n + 1;
    return NULL;
}

static tui_caps detect(const char *const *env)
{
    tui_caps c;

    g_env = env;
    tui_caps_detect(&c, fake_env);
    return c;
}

#define ENV(...) ((const char *const[]){ __VA_ARGS__, NULL })

static void test_caps(void)
{
    tui_caps c;

    g_test = "terminal detection";
    c = detect(ENV("TERM=xterm-256color", "LANG=en_US.UTF-8"));
    CHECK_EQ(c.color, TUI_COLOR_256);
    CHECK_EQ(c.glyphs, TUI_GLYPH_UTF8);
    CHECK_EQ(c.screen, 1);
    CHECK_EQ(c.mouse, 1);
    c = detect(ENV("TERM=xterm-kitty", "LANG=it_IT.utf8"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_UTF8);
    c = detect(ENV("TERM=dumb"));
    CHECK_EQ(c.screen, 0);
    CHECK_EQ(c.color, TUI_COLOR_NONE);
    c = detect(ENV("TERM=linux", "LANG=C.UTF-8"));
    CHECK_EQ(c.color, TUI_COLOR_16);
    CHECK_EQ(c.glyphs, TUI_GLYPH_CP437);
    c = detect(ENV("TERM=cons25"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_CP437);
    c = detect(ENV("TERM=vt100"));
    CHECK_EQ(c.color, TUI_COLOR_NONE);
    CHECK_EQ(c.glyphs, TUI_GLYPH_ASCII);
    c = detect(ENV("TERM=vt220", "LANG=en_US.UTF-8"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_ASCII);
    c = detect(ENV("TERM=xterm-color", "LANG=C.UTF-8"));
    CHECK_EQ(c.color, TUI_COLOR_16);
    c = detect(ENV("TERM=xterm-16color"));
    CHECK_EQ(c.color, TUI_COLOR_16);
    c = detect(ENV("TERM=ansi"));
    CHECK_EQ(c.color, TUI_COLOR_16);
    c = detect(ENV("TERM=screen-256color", "LANG=C.UTF-8"));
    CHECK_EQ(c.color, TUI_COLOR_256);
    c = detect(ENV("TERM=tmux-256color", "LANG=C.UTF-8"));
    CHECK_EQ(c.color, TUI_COLOR_256);
    /* no TERM at all: still a screen (an IDE console, say) */
    c = detect(ENV("LANG=C.UTF-8"));
    CHECK_EQ(c.screen, 1);

    /* the locale: the first variable set decides */
    c = detect(ENV("TERM=xterm-256color", "LANG=C"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_ASCII);
    c = detect(ENV("TERM=xterm-256color", "LANG=POSIX"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_ASCII);
    c = detect(ENV("TERM=xterm-256color", "LC_ALL=C", "LANG=en_US.UTF-8"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_ASCII);
    c = detect(ENV("TERM=xterm-256color", "LC_ALL=en_US.UTF-8", "LANG=C"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_UTF8);
    c = detect(ENV("TERM=xterm-256color", "LC_CTYPE=C.UTF-8", "LANG=C"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_UTF8);
    c = detect(ENV("TERM=xterm-256color", "LC_ALL=", "LANG=C"));       /* empty = not set */
    CHECK_EQ(c.glyphs, TUI_GLYPH_ASCII);
    c = detect(ENV("TERM=xterm-256color"));                             /* none set */
    CHECK_EQ(c.glyphs, TUI_GLYPH_UTF8);
    c = detect(ENV("TERM=xterm-256color", "LANG=en_US.ISO-8859-1"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_ASCII);

    /* user overrides */
    c = detect(ENV("TERM=xterm-256color", "LANG=C.UTF-8", "NO_COLOR=1"));
    CHECK_EQ(c.color, TUI_COLOR_NONE);
    c = detect(ENV("TERM=xterm-256color", "LANG=C.UTF-8", "NO_COLOR="));         /* empty: ignored */
    CHECK_EQ(c.color, TUI_COLOR_256);
    c = detect(ENV("TERM=xterm-256color", "NO_COLOR=1", "HOPLAB_COLOR=16"));
    CHECK_EQ(c.color, TUI_COLOR_16);
    c = detect(ENV("TERM=xterm-256color", "HOPLAB_COLOR=never"));
    CHECK_EQ(c.color, TUI_COLOR_NONE);
    c = detect(ENV("TERM=vt100", "HOPLAB_COLOR=256"));
    CHECK_EQ(c.color, TUI_COLOR_256);
    c = detect(ENV("TERM=xterm-256color", "HOPLAB_COLOR=banana"));             /* nonsense: ignored */
    CHECK_EQ(c.color, TUI_COLOR_256);
    c = detect(ENV("TERM=xterm-256color", "LANG=C.UTF-8", "HOPLAB_ASCII=1"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_ASCII);
    c = detect(ENV("TERM=xterm-256color", "LANG=C", "HOPLAB_ASCII=0"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_UTF8);
    c = detect(ENV("TERM=xterm-256color", "LANG=C.UTF-8", "RDT_BASIC=1"));
    CHECK_EQ(c.color, TUI_COLOR_16);
    CHECK_EQ(c.glyphs, TUI_GLYPH_CP437);
    c = detect(ENV("TERM=linux", "RDT_BASIC=0"));
    CHECK_EQ(c.glyphs, TUI_GLYPH_UTF8);
    CHECK_EQ(c.color, TUI_COLOR_256);
    c = detect(ENV("TERM=xterm-256color", "HOPLAB_MOUSE=0"));
    CHECK_EQ(c.mouse, 0);
    c = detect(ENV("TERM=xterm-256color", "HOPLAB_MOUSE=off"));
    CHECK_EQ(c.mouse, 0);
    c = detect(ENV("TERM=xterm-256color", "HOPLAB_MOUSE=1"));
    CHECK_EQ(c.mouse, 1);

    /* --color */
    CHECK(tui_color_option("auto") >= 0);
    CHECK(tui_color_option("always") >= 0);
    CHECK(tui_color_option("never") >= 0);
    CHECK_EQ(tui_stream_color(stdout), TUI_COLOR_NONE);
    CHECK(tui_color_option("16") >= 0);
    CHECK_EQ(tui_stream_color(stdout), TUI_COLOR_16);
    CHECK(tui_color_option("256") >= 0);
    CHECK_EQ(tui_stream_color(stdout), TUI_COLOR_256);
    CHECK_EQ(tui_color_option("sometimes"), -1);
    CHECK_EQ(tui_color_option(""), -1);
    CHECK_EQ(tui_color_option(NULL), -1);
    tui_color_option("auto");
}

static void test_glyphs_and_ansi(void)
{
    char out[512];
    size_t n;

    g_test = "glyphs and colour";
    /* every glyph the interface uses has a stand-in on old terminals */
    {
        static const char *const used[] = { "─", "│", "╭", "╮", "╰", "╯", "┌", "┐", "└", "┘", "├", "┤", "┄", "┊",
                                            "●", "○", "◆", "▣", "✗", "✓", "▸", "◂", "▾", "▴", "▶", "◀", "…", "·",
                                            "↑", "↓", "←", "→", "↔", "━", "┃", "█", "▌", "░", "◷", "‖", "↯",
                                            "⌕", "▁", "▄", "▀", "╲", "╱", "—", "▏", NULL };
        int i, mode;

        for (mode = TUI_GLYPH_CP437; mode <= TUI_GLYPH_ASCII; mode++) {
            set_mode(TUI_COLOR_16, mode);
            for (i = 0; used[i]; i++) {
                const char *g = tui_glyph_out(used[i]);
                CHECKF(g && g[0], "%s has no stand-in", used[i]);
                if (mode == TUI_GLYPH_ASCII)
                    CHECKF(g && (unsigned char)g[0] < 0x80 && strlen(g) == 1, "%s -> \"%s\" in ASCII", used[i],
                           g ? g : "");
            }
        }
        /* Latin-1 letters keep their base letter in ASCII */
        set_mode(TUI_COLOR_16, TUI_GLYPH_ASCII);
        CHECK_STR(tui_glyph_out("è"), "e");
        CHECK_STR(tui_glyph_out("Ç"), "C");
        CHECK_STR(tui_glyph_out("a"), "a");
        CHECK_STR(tui_glyph_out("日"), "?");
        set_mode(TUI_COLOR_256, TUI_GLYPH_UTF8);
        CHECK_STR(tui_glyph_out("─"), "─");
    }

    /* markup to escape codes */
    n = tui_markup_ansi(T_BOLD "ok" T_RESET " " T_ERR "no", out, sizeof(out), TUI_COLOR_NONE);
    CHECK_STR(out, "ok no");
    CHECK_EQ(n, 5);
    tui_markup_ansi(T_ERR "no" T_RESET, out, sizeof(out), TUI_COLOR_256);
    CHECK(strstr(out, "\033[") != NULL);
    CHECK(strstr(out, "38;5;203") != NULL);
    CHECK(strstr(out, "no") != NULL);
    tui_markup_ansi(T_ERR "no" T_RESET, out, sizeof(out), TUI_COLOR_16);
    CHECK(strstr(out, "38;5;") == NULL);
    CHECK(strstr(out, "\033[") != NULL);
    /* control characters are dropped, except newline and tab */
    tui_markup_ansi("a\033[2Jb\x07" "c\n\td", out, sizeof(out), TUI_COLOR_NONE);
    CHECK_STR(out, "a[2Jbc\n\td");
    /* a small buffer is filled, terminated, and never overrun */
    {
        char small[8];
        memset(small, 'Z', sizeof(small));
        tui_markup_ansi(T_ERR "abcdefghijklmnop", small, 6, TUI_COLOR_256);
        CHECK(memchr(small, '\0', 6) != NULL);
        CHECK_EQ(small[6], 'Z');
        tui_markup_ansi("abc", small, 0, TUI_COLOR_NONE);
        CHECK_EQ(small[0] == 'Z' || small[0] == '\0', 1);
    }
    /* a dangling markup byte at the end */
    tui_markup_ansi("abc\001", out, sizeof(out), TUI_COLOR_NONE);
    CHECK_STR(out, "abc");

    /* frames in every mode: no colour means no colour codes at all */
    set_mode(TUI_COLOR_NONE, TUI_GLYPH_ASCII);
    tui_init_virtual(20, 4);
    tui_frame_begin();
    tui_box(0, 0, 20, 4, TS(C_INFO, C_DEFAULT, TA_BOLD), "box");
    tui_print(1, 1, 18, TS(C_ERR, C_SELECT, 0), "red on grey");
    tui_frame_end();
    {
        size_t len, i;
        const char *o = tui_virtual_output(&len);
        int has_color = 0, high = 0;
        for (i = 0; o && i + 3 < len; i++) {
            if (!strncmp(o + i, "38;5", 4) || !strncmp(o + i, "48;5", 4))
                has_color = 1;
            if ((unsigned char)o[i] >= 0x80)
                high = 1;
        }
        CHECK(!has_color);
        CHECK(!high);                   /* ASCII mode sends only ASCII */
        CHECK(row(0)[0] == '+');
    }
    set_mode(TUI_COLOR_16, TUI_GLYPH_CP437);
    tui_init_virtual(20, 4);
    tui_frame_begin();
    tui_print(1, 1, 18, TS(C_ERR, C_SELECT, 0), "red");
    tui_frame_end();
    {
        size_t len, i;
        const char *o = tui_virtual_output(&len);
        int has256 = 0;
        for (i = 0; o && i + 3 < len; i++)
            if (!strncmp(o + i, "38;5", 4) || !strncmp(o + i, "48;5", 4))
                has256 = 1;
        CHECK(!has256);
    }
    set_mode(TUI_COLOR_256, TUI_GLYPH_UTF8);
}

/* ------------------------------------------------------------------ */
/* Markdown                                                           */
/* ------------------------------------------------------------------ */

static void test_markdown(void)
{
    int scroll = 0, total, t1, t3;
    const char *doc = "# Title\n"
                      "A paragraph that is\njoined from two lines.\n"
                      "\n"
                      "- a bullet with **bold** and `code`\n"
                      "<!-- a comment -->\n"
                      ">2 only from detail 2\n"
                      "<!-- detail: 3 -->\n"
                      "deep text\n"
                      "<!-- detail: 1 -->\n"
                      "```\n"
                      "code block\n"
                      "```\n"
                      "[a link](http://example.org) here\n";

    g_test = "markdown";
    set_mode(TUI_COLOR_256, TUI_GLYPH_UTF8);
    tui_init_virtual(60, 20);
    tui_frame_begin();
    t1 = nl_md_draw(0, 0, 60, 20, doc, &scroll, 1);
    tui_frame_end();
    CHECK_STR(row(0), "Title");
    CHECK_STR(row(1), "A paragraph that is joined from two lines.");
    CHECK(strstr(row(3), "• a bullet with bold and code") != NULL);
    {
        int y, deep = 0, d2 = 0, comment = 0, code = 0, link = 0;
        for (y = 0; y < 20; y++) {
            deep |= strstr(row(y), "deep text") != NULL;
            d2 |= strstr(row(y), "only from detail") != NULL;
            comment |= strstr(row(y), "comment") != NULL;
            code |= strstr(row(y), "code block") != NULL;
            link |= strstr(row(y), "a link here") != NULL;
        }
        CHECK(!deep);
        CHECK(!d2);
        CHECK(!comment);
        CHECK(code);
        CHECK(link);
    }
    tui_frame_begin();
    t3 = nl_md_draw(0, 0, 60, 20, doc, &scroll, 3);
    tui_frame_end();
    CHECK(t3 > t1);
    /* scrolling is clamped to what there is */
    scroll = 1000;
    tui_frame_begin();
    total = nl_md_draw(0, 0, 60, 3, doc, &scroll, 3);
    tui_frame_end();
    CHECK_EQ(scroll, total - 3);
    scroll = -4;
    tui_frame_begin();
    nl_md_draw(0, 0, 60, 3, doc, &scroll, 3);
    tui_frame_end();
    CHECK_EQ(scroll, 0);
    /* empty and NULL text */
    scroll = 0;
    tui_frame_begin();
    CHECK_EQ(nl_md_draw(0, 0, 60, 3, "", &scroll, 3), 0);
    CHECK_EQ(nl_md_draw(0, 0, 60, 3, NULL, &scroll, 3), 0);
    tui_frame_end();
    /* a narrow column wraps, and the total says so */
    scroll = 0;
    tui_frame_begin();
    total = nl_md_draw(0, 0, 10, 20, "one two three four five six seven", &scroll, 1);
    tui_frame_end();
    CHECK(total >= 3);
    /* a paragraph cut by the top edge still shows its visible part */
    scroll = 1;
    tui_frame_begin();
    nl_md_draw(0, 0, 10, 20, "one two three four five six seven", &scroll, 1);
    tui_frame_end();
    CHECK(row(0)[0] != '\0');
    CHECK(strstr(row(0), "one") == NULL);
}

/* the log keeps two rings: per-frame lines (detail 3) must never push the
   protocol lines (detail 1 and 2) out, and at detail 3 the two are merged
   newest first */
static void test_log_rings(void)
{
    nl_logit it;
    const nl_logrec *r;
    char want[64];
    int i, n, ordered;
    uint64_t last;

    g_test = "log rings";
    nl_world_init();
    W.headless = 0;
    nl_log_iter(&it, 3);
    CHECK(nl_log_prev(&it) == NULL);                    /* empty */

    nl_log(NULL, 3, 1, 0, "one");
    nl_log(NULL, 2, 3, 0, "frame a");
    nl_log(NULL, 3, 2, 0, "two");
    nl_log(NULL, 2, 3, 0, "frame b");
    nl_log_iter(&it, 2);
    r = nl_log_prev(&it);
    CHECK(r && strcmp(r->text, "two") == 0);
    r = nl_log_prev(&it);
    CHECK(r && strcmp(r->text, "one") == 0);
    CHECK(nl_log_prev(&it) == NULL);
    nl_log_iter(&it, 3);
    r = nl_log_prev(&it);
    CHECK(r && strcmp(r->text, "frame b") == 0);
    r = nl_log_prev(&it);
    CHECK(r && strcmp(r->text, "two") == 0);
    r = nl_log_prev(&it);
    CHECK(r && strcmp(r->text, "frame a") == 0);
    r = nl_log_prev(&it);
    CHECK(r && strcmp(r->text, "one") == 0 && r->level == 1);
    CHECK(nl_log_prev(&it) == NULL);
    nl_log_iter(&it, 1);                                /* detail 1 reads the same ring as 2 */
    n = 0;
    while (nl_log_prev(&it))
        n++;
    CHECK_EQ(n, 2);

    /* a flood of frames: the protocol lines stay */
    for (i = 0; i < 3 * NL_LOG_RING; i++)
        nl_log(NULL, 2, 3, 0, "frame %d", i);
    nl_log_iter(&it, 2);
    r = nl_log_prev(&it);
    CHECK(r && strcmp(r->text, "two") == 0);
    r = nl_log_prev(&it);
    CHECK(r && strcmp(r->text, "one") == 0);
    CHECK(nl_log_prev(&it) == NULL);
    /* detail 3: the newest ring of frames and the two lines, newest first */
    nl_log_iter(&it, 3);
    n = 0, ordered = 1, last = UINT64_MAX;
    while ((r = nl_log_prev(&it)) != NULL) {
        if (r->seq >= last)
            ordered = 0;
        last = r->seq;
        n++;
    }
    CHECK(ordered);
    CHECK_EQ(n, NL_LOG_RING + 2);

    /* the protocol ring wraps too, keeping the newest */
    for (i = 0; i < NL_LOG_RING + 10; i++)
        nl_log(NULL, 3, 2, 0, "line %d", i);
    nl_log_iter(&it, 2);
    n = 0;
    while (nl_log_prev(&it))
        n++;
    CHECK_EQ(n, NL_LOG_RING);
    nl_log_iter(&it, 2);
    r = nl_log_prev(&it);
    snprintf(want, sizeof(want), "line %d", NL_LOG_RING + 9);
    CHECK(r && strcmp(r->text, want) == 0);

    /* a long line is cut, not overrun */
    memset(want, 'x', sizeof(want) - 1);
    want[sizeof(want) - 1] = '\0';
    nl_log(NULL, 3, 2, 0, "%s%s%s%s%s", want, want, want, want, want);
    nl_log_iter(&it, 2);
    r = nl_log_prev(&it);
    CHECK(r && strlen(r->text) == sizeof(r->text) - 1);

    /* a new lab starts with an empty log */
    nl_world_init();
    nl_log_iter(&it, 3);
    CHECK(nl_log_prev(&it) == NULL);
}

int main(void)
{
    setenv("HOPLAB_LANG", "en", 1);
    nl_i18n_init("en");
    test_keys();
    test_utf8_keys();
    test_mouse();
    test_key_names();
    test_line_edit();
    test_width();
    test_draw();
    test_clip_regions();
    test_check_frame();
    test_widgets();
    test_input_field();
    test_caps();
    test_glyphs_and_ansi();
    test_markdown();
    test_log_rings();
    printf("%d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
