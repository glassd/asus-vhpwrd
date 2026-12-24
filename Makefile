CC      ?= cc
CFLAGS  ?= -O2
override CFLAGS += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wpedantic
PREFIX  ?= /usr/local
BINDIR  ?= $(PREFIX)/bin
CONFDIR ?= /etc
UNITDIR ?= /etc/systemd/system

LIB = src/config.c src/sensor.c src/rules.c src/action.c
HDR = $(wildcard src/*.h)

all: asus-vhpwrd asus-vhpwrd.conf

asus-vhpwrd: src/main.c $(LIB) $(HDR)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ src/main.c $(LIB)

tests/test_unit: tests/test_unit.c $(LIB) $(HDR)
	$(CC) $(CFLAGS) -Isrc -o $@ tests/test_unit.c $(LIB)

# Needs no hardware and no root: unit tests, then the guard against a simulated sensor.
test: asus-vhpwrd tests/test_unit
	./tests/test_unit
	sh tests/sim.sh ./asus-vhpwrd

# Run as root. Keeps an existing config file.
install: asus-vhpwrd asus-vhpwrd.conf
	install -Dm755 asus-vhpwrd $(DESTDIR)$(BINDIR)/asus-vhpwrd
	test -e $(DESTDIR)$(CONFDIR)/asus-vhpwrd.conf || install -Dm644 asus-vhpwrd.conf $(DESTDIR)$(CONFDIR)/asus-vhpwrd.conf
	sed 's|@BINDIR@|$(BINDIR)|' asus-vhpwrd.service.in > asus-vhpwrd.service.tmp
	install -Dm644 asus-vhpwrd.service.tmp $(DESTDIR)$(UNITDIR)/asus-vhpwrd.service
	rm -f asus-vhpwrd.service.tmp

# Run as root, after "systemctl disable --now asus-vhpwrd". Leaves the config file.
uninstall:
	rm -f $(DESTDIR)$(BINDIR)/asus-vhpwrd $(DESTDIR)$(UNITDIR)/asus-vhpwrd.service

clean:
	rm -f asus-vhpwrd asus-vhpwrd.conf tests/test_unit asus-vhpwrd.service.tmp

.PHONY: all test install uninstall clean

# The shipped config file is the built-in defaults, commented out.
asus-vhpwrd.conf: asus-vhpwrd
	./asus-vhpwrd -c /dev/null --print-config | sed 's/^[a-z_]* = /#&/' > $@
