# Changelog

## Unreleased

### Interface

- **A new look throughout**: a top bar with the lab's progress along its
  timeline, its state and clock; panels with titles, scroll bars and
  highlighted focus; packets on the map labelled with their direction, never
  drawn over a node, a queue or another packet; a bottom bar of key hints
  that adapts to the view; messages that confirm a command or explain an
  error.
- **Every screen adapts to the window**, from 80×24 up: columns that size
  themselves to what they hold (routes, packets, hex dump), the help in one
  or two columns, the catalog side by side or stacked; below 44×12 a notice
  instead of a broken frame. The screen is redrawn after a resize, and
  Ctrl+L redraws it at any time.
- **Mouse**: click a node, a tab, a packet, a topic, a choice, a button or a
  key in the bottom bar; the wheel scrolls.
- **Menu**: a new home screen; the catalog with search (type to start),
  filters by layer and a detail pane; forms with sections, scrolling,
  inline validation that says what is expected, and the whole label of a
  field when it does not fit; dialogs over a dimmed screen. Esc goes back
  and never quits.
- **Study guide**: search across topics, clickable depths and labs, scroll
  bars, one pane on narrow windows.
- **Input**: a line editor everywhere text is typed (cursor keys, Home/End,
  Ctrl+A/E/U/K/W, UTF-8), command history in the lab, every key spelling of
  xterm, rxvt, tmux and the Linux console.
- **Terminals**: 256 colours, 16 colours on the Linux console (with the
  line drawing of its font), ASCII when there is no UTF-8 locale, no colour
  with `NO_COLOR` or `--color never`. `HOPLAB_COLOR`, `HOPLAB_ASCII` and
  `HOPLAB_MOUSE` override the detection.
- **The command line**: colour on a terminal (and only there: piped output
  is unchanged); `--color`, `--no-color`, `-V`; unknown options and missing
  values are reported; `check` runs the labs in parallel (`--jobs`) with a
  progress bar; `list --names` and `modules --names` for scripts.
- **`hoplab snapshot`** draws any screen off-screen and prints it as text or
  with colours (`--size`, `--at`, `--keys`, `--ansi`), and with `--check`
  finds anything drawn over the border of a panel.

### Fixes

- The log no longer loses its protocol lines in busy labs: the per-frame
  lines of detail 3 have a ring of their own, so a TCP transfer of thousands
  of segments leaves the story of detail 1 and 2 intact.
- F1 on the Linux console opens the help.

### Packaging and documentation

- `make install` and `make uninstall` (`PREFIX`, `DESTDIR`): the program,
  the labs, the guide and the catalogs under `share/hoplab`, a man page, and
  completion for bash, zsh and fish (`contrib/completions/`).
- README: terminal support, installation, tests; screenshots and preview
  recorded again with the new interface (`tools/media/record.py --no-video`
  leaves the published video alone).

### Tests

- Unit tests of the terminal layer and the interface helpers (`make unit`).
- The command line (`tests/cli.sh`), the layout of every screen at several
  sizes in both languages (`tests/layout.sh`, more than 4500 screens), and a
  real terminal in tmux (`tests/tui.sh`).
- `make test` runs the quick ones; `make regress` all of them, the interface
  and the unit tests also under the sanitizers.

## 1.0.0 — 2026-11-25

First release of hoplab, a network laboratory in the terminal.

### What it contains

- **Emulator**: hosts, routers and switches exchanging real, byte-exact frames
  over links with bandwidth, delay, jitter, loss, bit errors, queues and MTU,
  on virtual time (pause, step, speed, reproducible from a seed).
- **Protocols and tools** (30+ modules, one C file each):
  - link: ARP, learning switches, 802.1Q VLANs, spanning tree and rapid
    spanning tree, link codes from parity to Reed–Solomon, medium access
    (ALOHA, CSMA, CSMA/CD, CSMA/CA)
  - network: IPv4 and IPv6 (Neighbor Discovery, SLAAC, ICMPv6, path MTU),
    static routing, RIP and RIPng, OSPF and OSPFv3, BGP over TCP with
    multiprotocol extensions and IPv4 over IPv6 next hops, NAT, queue
    disciplines (RED, CoDel, PIE, fair queueing, priority, token bucket)
  - transport: UDP; TCP with SACK, delayed ACKs, path MTU discovery and
    Tahoe / Reno / NewReno / CUBIC / BBR v1, over both address families;
    a layer-4 load balancer
  - application: DNS (A and AAAA, authoritative and recursive), DHCP and
    DHCPv6, HTTP/1.1, traffic generators
  - distributed systems: Raft, gossip and SWIM, logical clocks and ordered
    broadcast, two- and three-phase commit, Chord, CRDTs
- **Interface**: network map with packets in flight, node inspector, event
  log, packet dissection down to the hex dump, sequence diagram, graphs,
  command line, three levels of detail.
- **78 labs** in four levels, each with parameters, a narrated timeline and
  checked expectations; a wizard to build topologies; a text scenario language.
- **Three ways to run**: one window, tiled windows as separate processes
  joined by UDP tunnels, or several machines.
- **Study guide** inside the program: 41 topics in five tracks, three reading
  depths, labs started with one key.
- **English and Italian** throughout (PO catalogs, labs, guide, README).
- **The classic demos** the project started from: stop-and-wait, Go-Back-N
  and Selective Repeat over real UDP sockets.
- **Regression suite** (`make regress`): every lab with five seeds, more than
  700 parameter variants, sanitizers, the multi-process mode, the classic
  demos, translation and guide consistency.

### Known limits

- Linux only; needs a 256-colour UTF-8 terminal.
- Not exercised: the kitty layout of `hoplab windows` (tmux is), and runs
  across physically separate machines (several processes on one machine are).
- A teaching emulator, not a performance simulator: at most 64 nodes and 160
  links per lab. Some protocols are deliberately reduced, and each module's
  help says how: for example BGP is eBGP with one router per AS, OSPF has one
  area and no designated router, TCP has no timestamps, DHCPv6 has no relay
  or prefix delegation.
