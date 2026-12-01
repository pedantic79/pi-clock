CC     ?= cc
CFLAGS ?= -O2 -Wall -Wextra
BINDIR ?= $(HOME)/bin
PKGS    = x11 xft xext

pi-clock: pi-clock.c
	$(CC) $(CFLAGS) $(shell pkg-config --cflags $(PKGS)) -o $@ $< $(shell pkg-config --libs $(PKGS)) -lm

install: pi-clock
	install -Dm755 pi-clock $(DESTDIR)$(BINDIR)/pi-clock

clean:
	rm -f pi-clock

.PHONY: install clean
