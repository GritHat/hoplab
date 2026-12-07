/*
 * main.c - hoplab command line.
 */
#include "nl_int.h"
#include "rdt.h"

#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

/* Help text with a little colour on a terminal: headings in bold, the
 * first column of each entry (commands, options) highlighted. The text
 * itself is the translated string, untouched when piped. */
static void print_help(FILE *f, const char *text)
{
    const char *p = text;
    int color = tui_stream_color(f) != TUI_COLOR_NONE, first = 1;

    if (!color) {
        fputs(text, f);
        return;
    }
    while (*p) {
        const char *e = strchr(p, '\n');
        int len = e ? (int)(e - p) : (int)strlen(p), ind = 0, col;

        while (ind < len && p[ind] == ' ')
            ind++;
        if (first) {                    /* "hoplab — tagline" */
            const char *dash = strstr(p, " — ");
            int nl = dash && dash < p + len ? (int)(dash - p) : len;
            tui_fprintf(f, T_INFO T_BOLD "%.*s" T_RESET T_DIM "%.*s" T_RESET "\n", nl, p, len - nl, p + nl);
            first = 0;
        } else if (len > 0 && ind == 0 && p[len - 1] == ':') {
            tui_fprintf(f, T_BOLD "%.*s" T_RESET "\n", len, p);
        } else if (ind == 2 && len > 2) {
            /* the first column ends at the first run of two spaces */
            for (col = ind; col + 1 < len && !(p[col] == ' ' && p[col + 1] == ' '); col++)
                ;
            if (col + 1 >= len)
                col = len;
            tui_fprintf(f, "%.*s" T_INFO "%.*s" T_RESET "%.*s\n", ind, p, col - ind, p + ind, len - col, p + col);
        } else {
            tui_fprintf(f, T_DIM "%.*s" T_RESET "\n", len, p);
        }
        if (!e)
            break;
        p = e + 1;
    }
}

static void usage(FILE *f)
{
    print_help(f,
               _("hoplab — a network laboratory in your terminal\n"
                 "\n"
                 "Usage:\n"
                 "  hoplab                         interactive menu: catalog, guide, wizard\n"
                 "  hoplab run SCENARIO [k=v ...]  simulate every node in this window\n"
                 "  hoplab windows SCENARIO [...]  one tiled window per node plus a monitor\n"
                 "  hoplab node SCENARIO NODE[,NODE...]   run only these nodes (other machines\n"
                 "                                 or windows run the others; links are UDP tunnels)\n"
                 "  hoplab monitor SCENARIO        global view of a distributed run\n"
                 "  hoplab plan SCENARIO           print the commands for a distributed run\n"
                 "  hoplab check [SCENARIO ...]    run headless and verify the `expect` lines\n"
                 "  hoplab list                    scenarios in the catalog\n"
                 "  hoplab modules | help MODULE   protocols and tools, and how to use them\n"
                 "  hoplab guide [TOPIC]           study guide and curriculum\n"
                 "  hoplab snapshot SCREEN         print one frame of a screen as text: menu,\n"
                 "                                 catalog, guide, modules, wizard, demos or a SCENARIO\n"
                 "\n"
                 "Options:\n"
                 "  --headless        no interface: print the event log (default when not a terminal)\n"
                 "  --until TIME      headless run length (default: the scenario's `duration`)\n"
                 "  --detail 1|2|3    overview, protocol messages, every frame\n"
                 "  --speed X         time scale (0.1 slow motion ... 100)\n"
                 "  --seed N          random seed (same seed, same run)\n"
                 "  --quiet           headless: only the result of the expectations\n"
                 "  --monitor H[:P]   node mode: report to a monitor\n"
                 "  --mode M          windows: auto, kitty, tmux, print\n"
                 "  --nodes a,b,c     windows: the nodes that get a window of their own\n"
                 "  --hub             node mode: also be the monitor for the other processes\n"
                 "  --baseport N      first UDP port used by tunnels (monitor: N-1)\n"
                 "  --lang xx         language (default from HOPLAB_LANG / LANG)\n"
                 "  --color WHEN      auto, always, never, 16 or 256 (NO_COLOR is honoured)\n"
                 "  --jobs N          check: scenarios run in parallel (default: one per CPU)\n"
                 "  --names           list, modules: only the names, one per line\n"
                 "  --size WxH        snapshot: the size of the screen (default 120x36)\n"
                 "  --at TIME         snapshot: the virtual time of the frame (default 1s)\n"
                 "  --keys \"K ...\"    snapshot: keys pressed first (Enter, Tab, Up, C-l, click:X,Y)\n"
                 "  --ansi            snapshot: keep the colours\n"
                 "  --check           snapshot: fail if a panel's border was drawn over\n"
                 "\n"
                 "SCENARIO is a file or a catalog name (see `hoplab list`); k=v pairs set the\n"
                 "scenario parameters. Environment: HOPLAB_COLOR, NO_COLOR, HOPLAB_ASCII,\n"
                 "HOPLAB_MOUSE, HOPLAB_LANG, HOPLAB_HOME.\n"));
}

typedef struct {
    const char *until, *monitor, *mode, *lang, *color, *size, *at, *keys;
    int   headless, quiet, detail, hub, baseport, jobs, names, ansi, check;
    const char *nodes;
    double speed;
    uint64_t seed;
    char *pos[64];
    int   npos;
    const char *bad;                    /* an option missing its value */
} options;

static void parse_options(int argc, char **argv, options *o)
{
    static const char *const with_value[] = { "--until", "--detail", "--speed", "--seed", "--monitor", "--mode",
                                              "--lang", "--baseport", "--nodes", "--color", "--jobs", "--size",
                                              "--at", "--keys" };
    int i;
    size_t k;

    memset(o, 0, sizeof(*o));
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;

        if (!strncmp(a, "--color=", 8))               o->color = a + 8;
        else if (!strcmp(a, "--headless"))            o->headless = 1;
        else if (!strcmp(a, "--quiet"))               o->quiet = o->headless = 1;
        else if (!strcmp(a, "--hub"))                 o->hub = 1;
        else if (!strcmp(a, "--names"))               o->names = 1;
        else if (!strcmp(a, "--ansi"))                o->ansi = 1;
        else if (!strcmp(a, "--check"))               o->check = 1;
        else if (!strcmp(a, "--no-color"))            o->color = "never";
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) { o->pos[0] = "help"; o->npos = 1; return; }
        else if (!strcmp(a, "-V"))                    { o->pos[0] = "version"; o->npos = 1; return; }
        else if (a[0] == '-' && a[1] == '-' && a[2]) {
            for (k = 0; k < sizeof(with_value) / sizeof(with_value[0]); k++)
                if (!strcmp(a, with_value[k]))
                    break;
            if (k == sizeof(with_value) / sizeof(with_value[0])) {
                if (!strcmp(a, "--version")) {
                    if (o->npos < 64)
                        o->pos[o->npos++] = argv[i];
                    continue;
                }
                o->bad = a;
                return;
            }
            if (!v) {
                o->bad = a;
                return;
            }
            i++;
            if (!strcmp(a, "--until"))          o->until = v;
            else if (!strcmp(a, "--detail"))    o->detail = atoi(v);
            else if (!strcmp(a, "--speed"))     o->speed = atof(v);
            else if (!strcmp(a, "--seed"))      o->seed = strtoull(v, NULL, 0);
            else if (!strcmp(a, "--monitor"))   o->monitor = v;
            else if (!strcmp(a, "--mode"))      o->mode = v;
            else if (!strcmp(a, "--lang"))      o->lang = v;
            else if (!strcmp(a, "--baseport"))  o->baseport = atoi(v);
            else if (!strcmp(a, "--nodes"))     o->nodes = v;
            else if (!strcmp(a, "--color"))     o->color = v;
            else if (!strcmp(a, "--jobs"))      o->jobs = atoi(v);
            else if (!strcmp(a, "--size"))      o->size = v;
            else if (!strcmp(a, "--at"))        o->at = v;
            else if (!strcmp(a, "--keys"))      o->keys = v;
        } else if (o->npos < 64) {
            o->pos[o->npos++] = argv[i];
        }
    }
}

static void error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void error(const char *fmt, ...)
{
    char msg[600];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    tui_fprintf(stderr, T_ERR T_BOLD "hoplab:" T_RESET " %s\n", msg);
}

static int load(const options *o, int first_param)
{
    char path[1024];

    if (o->npos < 2) {
        error("%s", _("which scenario? (see `hoplab list`)"));
        return -1;
    }
    if (!nl_scenario_path(o->pos[1], path, sizeof(path))) {
        error("%s: %s", o->pos[1], _("scenario not found (see `hoplab list`)"));
        return -1;
    }
    W.seed = o->seed;
    W.hub = o->hub;
    if (o->baseport) {
        W.baseport = o->baseport;
        W.baseport_fixed = 1;
    }
    if (o->monitor) {
        char host[64];
        int port = W.baseport - 1;
        const char *colon = strrchr(o->monitor, ':');

        snprintf(host, sizeof(host), "%.*s", colon ? (int)(colon - o->monitor) : 63, o->monitor);
        if (colon)
            port = atoi(colon + 1);
        if (rdt_resolve(host, port, &W.mon_addr) == 0)
            W.mon_sock = -2;
    }
    if (nl_scenario_load(path, o->npos - first_param, (char **)o->pos + first_param) != 0)
        return -1;
    if (!W.seed)
        W.seed = (uint64_t)rdt_now_ms() ^ ((uint64_t)getpid() << 20);
    nl_srand(W.seed);
    if (o->detail)
        W.detail = o->detail < 1 ? 1 : o->detail > 3 ? 3 : o->detail;
    if (o->speed > 0) {
        W.speed = o->speed;
        W.speed_set = 1;
    }
    if (o->until && !nl_parse_time(o->until, &W.duration)) {
        error("--until: %s", _("bad time"));
        return -1;
    }
    return 0;
}

/* Headless: virtual time runs as fast as possible when everything is in
 * this process, in real time when tunnels are involved. */
static int run_headless(void)
{
    int failed;

    W.headless = 1;
    if (!W.quiet)
        tui_fprintf(stdout, T_DIM "# " T_RESET T_BOLD "%s" T_RESET T_DIM " — seed %llu" T_RESET "\n", W.m.title,
                    (unsigned long long)W.seed);
    if (W.mode == NL_MODE_RUN) {
        for (;;) {
            nl_time t = nl_next_event();
            if (t < 0 || t > W.duration)
                break;
            nl_step(t);
        }
        nl_step(W.duration);
    } else {
        long long t0 = rdt_now_ms();
        int fds[NL_MAX_NODES + 1], nf = nl_net_fds(fds, NL_MAX_NODES + 1), i;
        struct pollfd pf[NL_MAX_NODES + 1];

        for (i = 0; i < nf; i++) {
            pf[i].fd = fds[i];
            pf[i].events = POLLIN;
        }
        long long last = t0;

        while (W.now < W.duration) {
            nl_time next = nl_next_event();
            int wait_ms = next < 0 ? 50 : (int)((double)(next - W.now) / 1000.0 / W.speed);
            long long now;

            poll(pf, (nfds_t)nf, wait_ms < 1 ? 1 : wait_ms > 50 ? 50 : wait_ms);
            now = rdt_now_ms();
            nl_net_sync();
            if (!W.waiting)             /* advance first: arrivals are stamped with the current time */
                nl_step(W.now + (nl_time)((double)(now - last) * 1000.0 * W.speed));
            last = now;
            nl_net_poll();
        }
    }
    if (W.nexpects == 0)
        return 0;
    if (!W.quiet)
        tui_fprintf(stdout, T_DIM "# " T_RESET T_BOLD "%s" T_RESET "\n", _("expectations"));
    /* quiet: only the expectations that failed, before the verdict */
    failed = nl_expect_check(W.quiet ? 2 : 1);
    tui_fprintf(stdout, "%s" T_RESET "  %s\n", failed ? T_ERR T_BOLD "FAIL" : T_OK T_BOLD "PASS", W.m.title);
    return failed ? 1 : 0;
}

static int cmd_run(const options *o, int mode)
{
    int first_param = 2, i;

    nl_world_init();
    W.mode = mode;
    if (mode == NL_MODE_NODE) {
        if (o->npos < 3) {
            error("%s", _("usage: hoplab node SCENARIO NODE[,NODE...]"));
            return 2;
        }
        first_param = 3;
    }
    if (load(o, first_param) != 0)
        return 2;
    if (mode == NL_MODE_NODE) {
        char list[256];
        char *tok, *save = NULL;

        for (i = 0; i < W.nnodes; i++)
            W.nodes[i].local = 0;
        snprintf(list, sizeof(list), "%s", o->pos[2]);
        for (tok = strtok_r(list, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            nl_node *n = nl_node_find(tok);
            if (!n) {
                error("%s '%s'", _("unknown node"), tok);
                return 2;
            }
            n->local = 1;
        }
    } else if (mode == NL_MODE_MONITOR) {
        for (i = 0; i < W.nnodes; i++)
            W.nodes[i].local = 0;
    }
    if (nl_net_open() != 0)
        return 2;
    W.quiet = o->quiet;
    if (o->headless || !tui_screen_ok())
        return run_headless();
    return nl_ui_run();
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Sorted list of scenario files in the catalog; returns the count */
static int catalog(char **out, int max)
{
    char dir[600];
    DIR *d;
    struct dirent *e;
    int n = 0;

    snprintf(dir, sizeof(dir), "%s/scenarios", nl_home());
    d = opendir(dir);
    if (!d)
        return 0;
    while ((e = readdir(d)) != NULL && n < max) {
        size_t el = strlen(e->d_name);
        char path[1024];

        if (el < 4 || strcmp(e->d_name + el - 3, ".nl") != 0)
            continue;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        out[n++] = strdup(path);
    }
    closedir(d);
    qsort(out, (size_t)n, sizeof(char *), cmp_str);
    return n;
}

/* "dir/101-ping.nl" -> "101-ping" */
static const char *lab_name(const char *path, char *out, size_t n)
{
    const char *base = strrchr(path, '/');
    size_t len;

    base = base ? base + 1 : path;
    len = strlen(base);
    if (len > 3 && !strcmp(base + len - 3, ".nl"))
        len -= 3;
    snprintf(out, n, "%.*s", (int)len, base);
    return out;
}

static const char *level_markup(int level)
{
    return level == 1 ? T_OK : level == 2 ? T_INFO : level == 3 ? T_WARN : level == 4 ? T_FIN : T_DIM;
}

static int cmd_list(const options *o)
{
    static const char *const levels[] = { "", N_("Foundations"), N_("Core"), N_("Advanced"), N_("Frontier") };
    char *files[512], name[256];
    int n = catalog(files, 512), i, last = -1, color = tui_stream_color(stdout) != TUI_COLOR_NONE;
    nl_meta *m = malloc(sizeof(*m));

    if (!m)
        return 1;
    for (i = 0; i < n; i++) {
        lab_name(files[i], name, sizeof(name));
        if (o->names) {
            printf("%s\n", name);
            free(files[i]);
            continue;
        }
        nl_scenario_peek(files[i], m);
        if (m->level != last) {
            last = m->level;
            tui_fprintf(stdout, "\n%s" T_BOLD "%s" T_RESET "\n", level_markup(last),
                        m->level >= 1 && m->level <= 4 ? _(levels[m->level]) : _("Other"));
        }
        tui_fprintf(stdout, "  " T_INFO "%-28s" T_RESET " %s\n", name, m->title);
        free(files[i]);
    }
    free(m);
    if (!n) {
        error("%s %s/scenarios", _("no scenarios found in"), nl_home());
        return 1;
    }
    if (color && !o->names)
        tui_fprintf(stdout, "\n" T_DIM "%d %s · %s" T_RESET "\n", n, _("labs"),
                    _("start one with: hoplab run NAME   (or just hoplab, for the menu)"));
    return 0;
}

/* ---- check: every scenario headless, several at a time ---- */

typedef struct {
    const char *file;
    pid_t pid;
    int   fd, state, rc, sig;           /* state: 0 waiting, 1 running, 2 done */
    char *out;
    size_t len, cap;
    double secs;
    long long t0;
} cjob;

static int term_cols(void)
{
    struct winsize ws;
    return ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 20 ? ws.ws_col : 80;
}

static void job_append(cjob *j, const char *b, size_t n)
{
    if (j->len + n + 1 > j->cap) {
        size_t cap = (j->len + n + 1) * 2;
        char *p = realloc(j->out, cap);
        if (!p)
            return;
        j->out = p;
        j->cap = cap;
    }
    memcpy(j->out + j->len, b, n);
    j->len += n;
    j->out[j->len] = '\0';
}

static int job_start(cjob *j, const char *self, const char *lang)
{
    int p[2];

    if (pipe(p) != 0)
        return -1;
    j->t0 = rdt_now_ms();
    j->pid = fork();
    if (j->pid == 0) {
        dup2(p[1], STDOUT_FILENO);
        dup2(p[1], STDERR_FILENO);
        close(p[0]);
        close(p[1]);
        execl("/proc/self/exe", self, "run", j->file, "--quiet", "--seed", "1", "--color", "never", "--lang",
              lang, (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    if (j->pid < 0) {
        close(p[0]);
        return -1;
    }
    j->fd = p[0];
    j->state = 1;
    return 0;
}

/* The result of one scenario: on a terminal a ✓ or ✗ line, with the
 * expectations that failed below it; otherwise the child's own lines */
static void job_report(const cjob *j, int color)
{
    char name[256];
    const char *out = j->out ? j->out : "", *verdict = NULL, *p;
    int crashed = j->sig || j->rc > 1;

    lab_name(j->file, name, sizeof(name));
    for (p = out; *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : p + strlen(p))
        if (!strncmp(p, "PASS  ", 6) || !strncmp(p, "FAIL  ", 6))
            verdict = p;
    if (!color) {
        fputs(out, stdout);
        if (crashed)
            printf("FAIL  %s (%s)\n", j->file, _("error or crash"));
        return;
    }
    if (!crashed && j->rc == 0) {
        const char *title = verdict ? verdict + 6 : "";
        int tl = (int)strcspn(title, "\n");
        tui_fprintf(stdout, "  " T_OK "✓" T_RESET " %-28s " T_DIM "%.*s" T_RESET " " T_FAINT "%.1fs" T_RESET "\n",
                    name, tl, title, j->secs);
        return;
    }
    if (crashed) {
        tui_fprintf(stdout, "  " T_ERR "✗ %-28s" T_RESET " " T_CHIP_ERR " %s " T_RESET " %s\n", name,
                    _("error or crash"), j->sig ? strsignal(j->sig) : "");
    } else {
        const char *title = verdict ? verdict + 6 : "";
        tui_fprintf(stdout, "  " T_ERR "✗ %-28s" T_RESET " %.*s\n", name, (int)strcspn(title, "\n"), title);
    }
    /* what the child said, minus the verdict line */
    for (p = out; *p;) {
        int l = (int)strcspn(p, "\n");
        if (p != verdict && l > 0)
            tui_fprintf(stdout, "      " T_DIM "%.*s" T_RESET "\n", l, p);
        p += l + (p[l] ? 1 : 0);
    }
}

static void progress(int done, int total, int failed, const char *running, int color)
{
    char bar[400], line[800];
    int cols = term_cols(), bw = cols - 40, i, k = 0, fill;

    if (!color)
        return;
    if (bw > 40)
        bw = 40;
    if (bw < 10)
        bw = 10;
    fill = total ? done * bw / total : 0;
    for (i = 0; i < bw && k + 8 < (int)sizeof(bar); i++)
        k += snprintf(bar + k, sizeof(bar) - (size_t)k, "%s", i < fill ? "━" : "─");
    snprintf(line, sizeof(line), "\r\033[K  %s%.*s" T_RESET T_FAINT "%s" T_RESET " %d/%d %s%s" T_RESET " " T_DIM "%.*s" T_RESET,
             failed ? T_ERR : T_INFO, fill * 3, bar, bar + fill * 3, done, total, failed ? T_ERR : T_OK,
             failed ? "✗" : "✓", cols - bw - 18 > 0 ? cols - bw - 18 : 0, running ? running : "");
    tui_fprintf(stdout, "%s", line);
    fflush(stdout);
}

static int cmd_check(const options *o, const char *self)
{
    char *files[512], name[256];
    int n = 0, i, failed = 0, done = 0, printed = 0, running = 0, next = 0, owned = 0, jobs;
    int color = tui_stream_color(stdout) != TUI_COLOR_NONE;
    long long t0 = rdt_now_ms();
    cjob *J;

    if (o->npos > 1) {
        for (i = 1; i < o->npos && n < 512; i++) {
            char path[1024];
            if (!nl_scenario_path(o->pos[i], path, sizeof(path))) {
                error("%s: %s", o->pos[i], _("scenario not found (see `hoplab list`)"));
                return 2;
            }
            files[n++] = o->pos[i];
        }
    } else {
        n = catalog(files, 512);
        owned = 1;
        if (!n) {
            error("%s %s/scenarios", _("no scenarios found in"), nl_home());
            return 2;
        }
    }
    jobs = o->jobs > 0 ? o->jobs : (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (jobs < 1)
        jobs = 1;
    if (jobs > 32)
        jobs = 32;
    J = calloc((size_t)n, sizeof(*J));
    if (!J)
        return 2;
    for (i = 0; i < n; i++)
        J[i].file = files[i];
    signal(SIGPIPE, SIG_IGN);
    while (done < n) {
        struct pollfd pf[32];
        int map[32], np = 0;

        while (running < jobs && next < n) {
            if (job_start(&J[next], self, nl_lang()) != 0) {
                J[next].state = 2;
                J[next].rc = 127;
                done++;
            } else {
                running++;
            }
            next++;
        }
        for (i = 0; i < n && np < 32; i++)
            if (J[i].state == 1) {
                pf[np].fd = J[i].fd;
                pf[np].events = POLLIN;
                map[np++] = i;
            }
        if (np && poll(pf, (nfds_t)np, 200) < 0 && errno != EINTR)
            break;
        for (i = 0; i < np; i++) {
            cjob *j = &J[map[i]];
            char buf[4096];
            ssize_t r;

            if (!(pf[i].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
            r = read(j->fd, buf, sizeof(buf));
            if (r > 0) {
                job_append(j, buf, (size_t)r);
                continue;
            }
            if (r < 0 && errno == EINTR)
                continue;
            {
                int status = 0;
                close(j->fd);
                waitpid(j->pid, &status, 0);
                j->rc = WIFEXITED(status) ? WEXITSTATUS(status) : 0;
                j->sig = WIFSIGNALED(status) ? WTERMSIG(status) : 0;
                j->secs = (double)(rdt_now_ms() - j->t0) / 1000.0;
                j->state = 2;
                running--;
                done++;
                if (j->rc || j->sig)
                    failed++;
            }
        }
        /* results in catalog order, as soon as the ones before are known */
        if (color && printed < n && J[printed].state == 2)
            printf("\r\033[K");
        while (printed < n && J[printed].state == 2)
            job_report(&J[printed++], color);
        for (i = 0; i < n && J[i].state != 1; i++)
            ;
        progress(done, n, failed, i < n ? lab_name(J[i].file, name, sizeof(name)) : "", color);
    }
    while (printed < n)
        job_report(&J[printed++], color);
    if (color) {
        printf("\r\033[K");
        tui_fprintf(stdout, "\n  %s%d %s" T_RESET T_DIM " · " T_RESET "%s%d %s" T_RESET T_DIM " · %.1f s · %d %s" T_RESET "\n",
                    T_OK T_BOLD, n - failed, _("passed"), failed ? T_ERR T_BOLD : T_DIM, failed, _("failed"),
                    (double)(rdt_now_ms() - t0) / 1000.0, jobs, _("in parallel"));
    } else {
        printf("\n%d %s, %d %s\n", n, _("scenarios"), failed, _("failed"));
    }
    for (i = 0; i < n; i++)
        free(J[i].out);
    free(J);
    if (owned)
        for (i = 0; i < n; i++)
            free(files[i]);
    return failed ? 1 : 0;
}

static int cmd_modules(const options *o, const char *name)
{
    const nl_module *m;
    int i, last = -1;

    if (name) {
        m = nl_module_find(name);
        if (!m) {
            error("%s '%s' (%s)", _("unknown module"), name, _("see `hoplab modules`"));
            return 1;
        }
        tui_fprintf(stdout, T_INFO T_BOLD "%s" T_RESET " — " T_BOLD "%s" T_RESET "\n\n%s\n", m->name, _(m->title),
                    m->usage ? _(m->usage) : "");
        if (m->theory)
            printf("\n%s\n", _(m->theory));
        return 0;
    }
    if (o && o->names) {
        for (i = 0; (m = nl_module_at(i)) != NULL; i++)
            printf("%s\n", m->name);
        return 0;
    }
    for (i = 0; (m = nl_module_at(i)) != NULL; i++) {
        if (m->layer != last) {
            last = m->layer;
            tui_fprintf(stdout, "\n" T_BOLD "%s" T_RESET "\n", nl_layer_name(m->layer));
        }
        tui_fprintf(stdout, "  " T_INFO "%-12s" T_RESET " %s\n", m->name, _(m->title));
    }
    tui_fprintf(stdout, "\n" T_BOLD "%s" T_RESET "\n", _("Queue disciplines (link ... qdisc=NAME):"));
    tui_fprintf(stdout, "  " T_INFO "%-12s" T_RESET " %s\n", "droptail", _("drop arrivals when the queue is full (default)"));
    for (i = 0; nl_qdisc_at(i); i++)
        tui_fprintf(stdout, "  " T_INFO "%-12s" T_RESET " %s\n", nl_qdisc_at(i)->name, _(nl_qdisc_at(i)->title));
    tui_fprintf(stdout, "\n" T_BOLD "%s" T_RESET "\n", _("Link codes (link ... codec=NAME):"));
    tui_fprintf(stdout, "  " T_INFO "%-12s" T_RESET " %s\n", "fcs",
                _("frame check sequence: damaged frames are discarded (default)"));
    tui_fprintf(stdout, "  " T_INFO "%-12s" T_RESET " %s\n", "none", _("no check: damaged frames reach the upper layers"));
    for (i = 0; nl_codec_at(i); i++)
        tui_fprintf(stdout, "  " T_INFO "%-12s" T_RESET " %s\n", nl_codec_at(i)->name, _(nl_codec_at(i)->title));
    return 0;
}

/* The commands to start a scenario on several machines */
static int cmd_plan(const options *o)
{
    int i;

    nl_world_init();
    W.mode = NL_MODE_RUN;
    if (load(o, 2) != 0)
        return 2;
    tui_fprintf(stdout, T_DIM "%s" T_RESET "\n\n", _("# Copy hoplab and the scenario file to every machine, then run:"));
    for (i = 0; i < W.nnodes; i++) {
        nl_node *n = &W.nodes[i];
        tui_fprintf(stdout, "  " T_DIM "[%s]" T_RESET "  hoplab node %s " T_INFO "%s" T_RESET "\n",
                    n->under_host[0] ? n->under_host : "127.0.0.1", o->pos[1], n->name);
    }
    tui_fprintf(stdout, "\n" T_DIM "%s" T_RESET "\n  hoplab monitor %s\n\n" T_DIM "%s" T_RESET "\n",
                _("# and, on the machine named in the `monitor` line:"), o->pos[1],
                _("# Each node listens on the UDP port of its `place` line (default: baseport + index).\n"
                  "# Nodes placed on the same machine can share one process: hoplab node FILE a,b,c"));
    return 0;
}

/* One frame of a screen, drawn off-screen and printed as text */
static int cmd_snapshot(const options *o)
{
    const char *what = o->npos > 1 ? o->pos[1] : "menu";
    int w = 120, h = 36, rc, y, bad = 0;
    char row[8192];

    if (o->size && (sscanf(o->size, "%dx%d", &w, &h) != 2 || w < 10 || h < 4 || w > 1000 || h > 500)) {
        error("--size: %s (%s)", _("expected WIDTHxHEIGHT"), o->size);
        return 2;
    }
    if (o->ansi && !o->color && tui_get_caps()->color == TUI_COLOR_NONE)
        tui_color_option("256");        /* --ansi asks for colour even when piped */
    rc = nl_menu_snapshot(what, w, h, o->npos > 2 ? o->pos[2] : NULL, o->keys);
    if (rc == -1) {
        nl_time at = NL_SEC(1);
        nl_world_init();
        W.mode = NL_MODE_RUN;
        if (load(o, 2) != 0)
            return 2;
        if (o->at && !nl_parse_time(o->at, &at)) {
            error("--at: %s", _("bad time"));
            return 2;
        }
        if (nl_net_open() != 0)
            return 2;
        W.headless = 0;
        rc = nl_ui_snapshot(w, h, at, o->keys);
    }
    if (rc < 0) {
        error("%s", _("could not draw the screen"));
        return 2;
    }
    for (y = 0; y < h; y++) {
        if (o->ansi)
            tui_row_ansi(y, row, sizeof(row));
        else {
            size_t l;
            tui_row_text(y, row, sizeof(row));
            for (l = strlen(row); l > 0 && row[l - 1] == ' '; l--)
                row[l - 1] = '\0';     /* text: no trailing blanks, easier to diff */
        }
        printf("%s\n", row);
    }
    if (o->check) {
        char report[2000];
        bad = tui_check_frame(report, sizeof(report));
        if (bad)
            fprintf(stderr, "%s\n", report);
    }
    return bad ? 1 : 0;
}

int main(int argc, char **argv)
{
    options o;
    const char *cmd;

    parse_options(argc, argv, &o);
    nl_i18n_init(o.lang);
    if (o.color && tui_color_option(o.color) < 0) {
        error("--color: %s '%s' (auto, always, never, 16, 256)", _("unknown value"), o.color);
        return 2;
    }
    if (o.bad) {
        error("%s '%s'", _("unknown option, or missing value:"), o.bad);
        tui_fprintf(stderr, T_DIM "%s" T_RESET "\n", _("see `hoplab help`"));
        return 2;
    }
    cmd = o.npos ? o.pos[0] : "menu";

    if (!strcmp(cmd, "help") && o.npos > 1)
        return cmd_modules(&o, o.pos[1]);
    if (!strcmp(cmd, "help")) {
        usage(stdout);
        return 0;
    }
    if (!strcmp(cmd, "version") || !strcmp(cmd, "--version")) {
        printf("hoplab %s\n", HOPLAB_VERSION);
        return 0;
    }
    if (!strcmp(cmd, "run"))      return cmd_run(&o, NL_MODE_RUN);
    if (!strcmp(cmd, "node"))     return cmd_run(&o, NL_MODE_NODE);
    if (!strcmp(cmd, "monitor"))  return cmd_run(&o, NL_MODE_MONITOR);
    if (!strcmp(cmd, "list"))     return cmd_list(&o);
    if (!strcmp(cmd, "check"))    return cmd_check(&o, argv[0]);
    if (!strcmp(cmd, "modules"))  return cmd_modules(&o, o.npos > 1 ? o.pos[1] : NULL);
    if (!strcmp(cmd, "plan"))     return cmd_plan(&o);
    if (!strcmp(cmd, "snapshot")) return cmd_snapshot(&o);
    if (!strcmp(cmd, "guide"))    return nl_guide(o.npos > 1 ? o.pos[1] : NULL);
    if (!strcmp(cmd, "windows")) {
        if (o.npos < 2) {
            error("%s", _("which scenario? (see `hoplab list`)"));
            return 2;
        }
        return nl_launch_windows(o.pos[1], o.npos - 2, o.pos + 2, o.mode ? o.mode : "auto", o.nodes, o.speed);
    }
    if (!strcmp(cmd, "menu")) {
        if (!tui_screen_ok()) {
            usage(stdout);
            return 0;
        }
        return nl_menu();
    }
    error("%s '%s'", _("unknown command"), cmd);
    usage(stderr);
    return 2;
}
