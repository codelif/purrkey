CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu17 -Wall -Wextra -Wno-unused-parameter

ifeq ($(shell uname),Darwin)
include mac.mk
else

CFLAGS += -D_GNU_SOURCE
PKGS = libsystemd libudev libpulse aubio wayland-client libcrypto libwebsockets json-c
PROTO = /usr/share/wayland-protocols/staging/ext-idle-notify/ext-idle-notify-v1.xml

SRC = purrkeyd.c board.c vault.c board_linux.c loop.c loop_linux.c pulse.c bus.c hypr.c sys.c idle.c keys.c osu.c osu_map.c tablet.c idle-proto.c
OBJ = $(SRC:.c=.o)
HDR = purrkeyd.h loop.h loop_int.h ../proto.h idle-proto.h

all: purrkeyd purrkey-keys purrkey-osu units/purrkey-keys.socket

purrkeyd: $(OBJ)
	$(CC) -o $@ $(OBJ) $(shell pkg-config --libs $(PKGS)) -lm

purrkey-keys: purrkey-keys.c loop.c loop_linux.c loop.h loop_int.h
	$(CC) $(CFLAGS) -o $@ purrkey-keys.c loop.c loop_linux.c $(shell pkg-config --cflags --libs libsystemd)

%.o: %.c $(HDR)
	$(CC) $(CFLAGS) $(shell pkg-config --cflags $(PKGS)) -c -o $@ $<

idle-proto.h: $(PROTO)
	wayland-scanner client-header $< $@

idle-proto.c: $(PROTO)
	wayland-scanner private-code $< $@

purrkey-osu: purrkey-osu.c
	$(CC) $(CFLAGS) -o $@ $<

units/purrkey-keys.socket: units/purrkey-keys.socket.in
	sed "s/@GROUP@/$(shell id -gn)/" $< > $@

install: purrkeyd purrkey-osu
	install -Dm755 purrkeyd $(HOME)/.local/bin/purrkeyd
	ln -sf purrkeyd $(HOME)/.local/bin/purrkey
	install -Dm755 purrkey-pick $(HOME)/.local/bin/purrkey-pick
	install -Dm755 purrkey-totp-pick $(HOME)/.local/bin/purrkey-totp-pick
	install -Dm644 units/purrkeyd.service $(HOME)/.config/systemd/user/purrkeyd.service
	install -Dm755 purrkey-osu $(HOME)/.local/bin/purrkey-osu
	ln -sf purrkey-osu $(HOME)/.local/bin/osu-lazer
	sed 's|^Exec=.*|Exec=$(HOME)/.local/bin/purrkey-osu|' /usr/share/applications/osu-lazer.desktop > osu-lazer.desktop
	install -Dm644 osu-lazer.desktop $(HOME)/.local/share/applications/osu-lazer.desktop

install-keys: purrkey-keys units/purrkey-keys.socket
	install -Dm755 purrkey-keys /usr/local/bin/purrkey-keys
	install -Dm644 units/purrkey-keys.sysusers /etc/sysusers.d/purrkey-keys.conf
	install -Dm644 units/70-purrkey-keys.rules /etc/udev/rules.d/70-purrkey-keys.rules
	install -Dm644 units/60-purrkey.rules /etc/udev/rules.d/60-purrkey.rules
	install -Dm644 units/purrkey-keys.socket /etc/systemd/system/purrkey-keys.socket
	install -Dm644 units/purrkey-keys.service /etc/systemd/system/purrkey-keys.service

clean:
	rm -f purrkeyd purrkey-keys purrkey-osu osu-lazer.desktop *.o idle-proto.[ch] units/purrkey-keys.socket

.PHONY: all clean install install-keys

endif
