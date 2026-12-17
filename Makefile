# Nema Panel
CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE
LDFLAGS += -pie -Wl,-z,relro,-z,now

PKGS    := cairo x11
CFLAGS  += $(shell pkg-config --cflags $(PKGS))
LIBS    := $(shell pkg-config --libs $(PKGS)) -lcairo -lm -ldl

# Optional: proper text shaping (needed for Arabic joining) via Pango
HAVE_PANGO := $(shell pkg-config --exists pangocairo && echo 1)
ifeq ($(HAVE_PANGO),1)
CFLAGS  += -DHAVE_PANGO $(shell pkg-config --cflags pangocairo)
LIBS    += $(shell pkg-config --libs pangocairo)
endif

PREFIX  ?= /usr/local
SYSCONFDIR ?= /etc
OBJS    := main.o util.o config.o icons.o sysinfo.o dbus.o

nema-panel: $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LIBS)

%.o: %.c nema.h
	$(CC) $(CFLAGS) -c -o $@ $<

install: nema-panel
	install -Dm755 nema-panel $(DESTDIR)$(PREFIX)/bin/nema-panel
	install -Dm644 panel.conf.example $(DESTDIR)$(PREFIX)/share/nema/panel.conf.example
	# Started automatically at login by sessions that honour XDG autostart (Nema Desktop does)
	install -Dm644 nema-panel.desktop $(DESTDIR)$(SYSCONFDIR)/xdg/autostart/nema-panel.desktop

clean:
	rm -f $(OBJS) nema-panel

.PHONY: install clean
