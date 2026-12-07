# Tests

| Command | What it does |
|---|---|
| `make test` | the quick tests, a few seconds: units, the command line, the layout of every lab at one size, every lab of the catalog with its `expect` lines |
| `make regress` (`tests/regress.sh`, or `tests/regress.sh quick`) | everything below |
| `make unit` (`build/unit`) | unit tests of the terminal layer and of the interface helpers |
| `tests/cli.sh` | the command line |
| `tests/layout.sh` (`quick`) | every screen drawn off-screen, checked for damage |
| `tests/tui.sh` | hoplab in a real terminal emulator (tmux) |
| `./hoplab check` | every lab of the catalog, headless, seed 1, with its `expect` lines |
| `tests/try.sh LAB "k=v ..." ...` | quick look at a few variants of one lab: one line of P/F per variant, five seeds |
| `tests/counters.sh LAB "node:counter ..." [k=v ...]` | print the final value of counters for one run, to design `expect` and `check` lines |

## What `make regress` covers

1. **The catalog**: every lab with seeds 1 to 5; its expectations must hold.
2. **Parameter variants**: every line of `tests/variants/*.txt` (more than 700:
   labs run with the parameter values a student would try, which must still
   behave as their description says), seeds 1 to 5.
3. **Sanitizers**: the catalog under AddressSanitizer and UBSan, and the
   interface too: every menu screen and three labs in several views.
4. **Several processes**: one lab split over three processes joined by UDP
   tunnels, with the start-up rendezvous.
5. **The classic demos**: a real transfer over UDP with each protocol.
6. **Translations and guide**: no missing or stale entry in `locale/it`;
   every guide topic exists in both languages and names labs that exist.
7. **Unit tests** (`tests/unit/unit.c`, also under the sanitizers):
   - key decoding: the escape sequences of xterm (normal and application
     mode, with modifiers), rxvt, tmux and the Linux console; sequences
     nobody uses swallowed whole; Alt, Ctrl; incomplete sequences that wait
     for more; UTF-8 input, and broken, overlong, surrogate and C1 input
     refused;
   - the mouse: SGR and X10 reports, buttons, wheel, release, coordinates
     past 223, motion ignored, malformed reports, the `--keys` tokens;
   - the line editor: insertion, cursor keys, word and line deletion, UTF-8
     characters never split, a full buffer;
   - text width: ASCII, accented letters, combining marks, symbols, CJK,
     emoji, invalid UTF-8;
   - drawing: clipping, nested clips, regions and clicks, wide characters at
     the edges, the frame check (and that it catches damage), invalid UTF-8
     kept inside its box;
   - widgets: boxes, scroll bars at every position, key hints that do not
     fit, input fields that scroll;
   - terminal detection: `TERM`, the locale (`LC_ALL`, `LC_CTYPE`, `LANG`),
     `NO_COLOR`, `HOPLAB_COLOR`, `HOPLAB_ASCII`, `HOPLAB_MOUSE`, and which
     wins;
   - glyph fallbacks for the Linux console and ASCII, the escape sequences
     for 16 and 256 colours and none;
   - the Markdown renderer of the guide.
8. **The command line** (`tests/cli.sh`): the subcommands and their
   options, exit codes, what goes to stdout and to stderr, wrong input
   (unknown commands, options, values, labs, nodes, sizes; missing values),
   colour on and off (the text is the same once the colour codes are
   removed), `--names`, `check` with a failing and a broken lab and the same
   report with one job or eight, snapshots of every screen, ASCII output,
   Italian. (The distributed modes are covered by part 4.)
9. **Layout** (`tests/layout.sh`, in English and Italian): every lab in
   nineteen views (packets, dissection, hex dump, sequence diagram, graphs,
   guide, help, every node tab, zoom, the command line) at 80×24, 100×30 and
   160×44, and every menu screen and dialog at six sizes, more than 4500
   screens each time. Each is drawn with `hoplab snapshot --check`, which
   fails when anything was drawn over the border of a panel; the frame must
   also be exactly as large as the screen. Sizes too small for anything must
   show the notice, not a broken frame.
10. **A real terminal** (`tests/tui.sh`, skipped without tmux): the lab at
    three sizes, the help, the packets view, the command line (a command,
    an error, Esc), a 16-colour Linux console with no 256-colour codes, no
    colour at all, no UTF-8, `TERM=vt100` and `TERM=dumb`, a resize down to
    too small and back, the menu screens, and quitting with `q` and Ctrl+C
    giving the terminal back.

## Variants

A variant file is a list of lines

```
PASS  scenario-name  key=value key=value
```

There is no `FAIL`: a lab must hold for every value a student would give its
parameters, so its expectations describe each configuration (`expect ... if
$param == value`, or the `check` module for numeric conditions). A `FAIL` line
in a variants file is reported as an error. See "Expectations that depend
on parameters" in `docs/scenario-format.md`.
