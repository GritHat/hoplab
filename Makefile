CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Wpedantic -O2 -D_DEFAULT_SOURCE

COMMON  = rdt.c channel.c tui.c i18n.c
HEADERS = rdt.h channel.h tui.h i18n.h rdt_i18n.h
PROGS   = stop_and_wait_send stop_and_wait_recv \
          go_back_n_send go_back_n_recv \
          selective_repeat_send selective_repeat_recv

# hoplab: every .c file in src/ is part of the program (modules register
# themselves, so adding a protocol means adding a file)
NL_SRC  = $(wildcard src/*.c)
NL_OBJ  = $(patsubst src/%.c,build/%.o,$(NL_SRC)) $(patsubst %.c,build/common-%.o,$(COMMON))
NL_HDR  = $(wildcard src/*.h) $(HEADERS)

# make install (PREFIX=/usr/local, DESTDIR for packaging)
PREFIX  ?= /usr/local
BINDIR   = $(PREFIX)/bin
DATADIR  = $(PREFIX)/share/hoplab
MANDIR   = $(PREFIX)/share/man/man1
BASHDIR  = $(PREFIX)/share/bash-completion/completions
ZSHDIR   = $(PREFIX)/share/zsh/site-functions
FISHDIR  = $(PREFIX)/share/fish/vendor_completions.d

.PHONY: all clean test unit regress install uninstall
all: $(PROGS) hoplab

# each demo program is one .c file plus the common modules
%: %.c $(COMMON) $(HEADERS)
	$(CC) $(CFLAGS) $< $(COMMON) -o $@

hoplab: $(NL_OBJ)
	$(CC) $(CFLAGS) $(NL_OBJ) -lm -o $@

build/%.o: src/%.c $(NL_HDR) | build
	$(CC) $(CFLAGS) -I. -Isrc -c $< -o $@

build/common-%.o: %.c $(HEADERS) | build
	$(CC) $(CFLAGS) -c $< -o $@

build:
	mkdir -p build

# unit tests of the terminal layer and the interface helpers
build/unit.o: tests/unit/unit.c $(NL_HDR) | build
	$(CC) $(CFLAGS) -I. -Isrc -c $< -o $@

build/unit: build/unit.o $(filter-out build/main.o,$(NL_OBJ))
	$(CC) $(CFLAGS) $^ -lm -o $@

unit: build/unit
	./build/unit

# the quick tests: units, the command line, the layout of every lab at one
# size, and every scenario of the catalog with its `expect` lines
test: all build/unit
	./build/unit
	tests/cli.sh
	tests/layout.sh quick
	./hoplab check

# the full regression suite: seeds, parameter variants, sanitizers, tunnels,
# classic demos, translations, layouts, a real terminal (tmux)
# (tests/regress.sh quick for a fast pass)
regress: all build/unit
	tests/regress.sh

install: all
	install -d $(DESTDIR)$(BINDIR) $(DESTDIR)$(DATADIR) $(DESTDIR)$(MANDIR) \
	           $(DESTDIR)$(BASHDIR) $(DESTDIR)$(ZSHDIR) $(DESTDIR)$(FISHDIR)
	install -m 755 hoplab $(DESTDIR)$(BINDIR)/hoplab
	install -m 755 demo.sh $(PROGS) $(DESTDIR)$(DATADIR)/
	cp -R scenarios guide locale $(DESTDIR)$(DATADIR)/
	install -m 644 docs/hoplab.1 $(DESTDIR)$(MANDIR)/hoplab.1
	install -m 644 contrib/completions/hoplab.bash $(DESTDIR)$(BASHDIR)/hoplab
	install -m 644 contrib/completions/_hoplab $(DESTDIR)$(ZSHDIR)/_hoplab
	install -m 644 contrib/completions/hoplab.fish $(DESTDIR)$(FISHDIR)/hoplab.fish

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/hoplab $(DESTDIR)$(MANDIR)/hoplab.1 $(DESTDIR)$(BASHDIR)/hoplab \
	      $(DESTDIR)$(ZSHDIR)/_hoplab $(DESTDIR)$(FISHDIR)/hoplab.fish
	rm -rf $(DESTDIR)$(DATADIR)

clean:
	rm -rf $(PROGS) hoplab build
