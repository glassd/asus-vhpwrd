CC      ?= cc
CFLAGS  ?= -O2
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wpedantic
PREFIX  ?= /usr/local
BINDIR  ?= $(PREFIX)/bin
CONFDIR ?= /etc
UNITDIR ?= /etc/systemd/system

LIB = src/config.c src/sensor.c src/rules.c src/action.c
HDR = $(wildcard src/*.h)

all: vhpwrd vhpwrd.conf

vhpwrd: src/main.c $(LIB) $(HDR)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ src/main.c $(LIB)

tests/test_unit: tests/test_unit.c $(LIB) $(HDR)
	$(CC) $(CFLAGS) -Isrc -o $@ tests/test_unit.c $(LIB)

# Needs no hardware and no root: unit tests, then the guard against a simulated sensor.
test: vhpwrd tests/test_unit
	./tests/test_unit
	sh tests/sim.sh ./vhpwrd

# Run as root. Keeps an existing config file.
install: vhpwrd vhpwrd.conf
	install -Dm755 vhpwrd $(DESTDIR)$(BINDIR)/vhpwrd
	test -e $(DESTDIR)$(CONFDIR)/vhpwrd.conf || install -Dm644 vhpwrd.conf $(DESTDIR)$(CONFDIR)/vhpwrd.conf
	sed 's|@BINDIR@|$(BINDIR)|' vhpwrd.service.in > vhpwrd.service.tmp
	install -Dm644 vhpwrd.service.tmp $(DESTDIR)$(UNITDIR)/vhpwrd.service
	rm -f vhpwrd.service.tmp

# Run as root, after "systemctl disable --now vhpwrd". Leaves the config file.
uninstall:
	rm -f $(DESTDIR)$(BINDIR)/vhpwrd $(DESTDIR)$(UNITDIR)/vhpwrd.service

clean:
	rm -f vhpwrd vhpwrd.conf tests/test_unit vhpwrd.service.tmp

.PHONY: all test install uninstall clean

# The shipped config file is the built-in defaults, commented out.
vhpwrd.conf: vhpwrd
	./vhpwrd -c /dev/null --print-config | sed 's/^[a-z_]* = /#&/' > $@
