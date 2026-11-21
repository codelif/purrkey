CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=gnu17 -Wall -Wextra -Wno-unused-parameter

ifeq ($(shell uname),Darwin)
include mac.mk
else

CFLAGS += -D_GNU_SOURCE
PKGS = libsystemd libudev libpulse aubio wayland-client
PROTO = /usr/share/wayland-protocols/staging/ext-idle-notify/ext-idle-notify-v1.xml

SRC = catd.c board.c board_linux.c loop.c loop_linux.c pulse.c bus.c hypr.c sys.c idle.c keys.c idle-proto.c
OBJ = $(SRC:.c=.o)
HDR = catd.h loop.h loop_int.h ../proto.h idle-proto.h

all: catd catkeys units/catkeys.socket

catd: $(OBJ)
	$(CC) -o $@ $(OBJ) $(shell pkg-config --libs $(PKGS)) -lm

catkeys: catkeys.c loop.c loop_linux.c loop.h loop_int.h
	$(CC) $(CFLAGS) -o $@ catkeys.c loop.c loop_linux.c $(shell pkg-config --cflags --libs libsystemd)

%.o: %.c $(HDR)
	$(CC) $(CFLAGS) $(shell pkg-config --cflags $(PKGS)) -c -o $@ $<

idle-proto.h: $(PROTO)
	wayland-scanner client-header $< $@

idle-proto.c: $(PROTO)
	wayland-scanner private-code $< $@

units/catkeys.socket: units/catkeys.socket.in
	sed "s/@GROUP@/$(shell id -gn)/" $< > $@

install: catd
	install -Dm755 catd $(HOME)/.local/bin/catd
	install -Dm644 units/catd.service $(HOME)/.config/systemd/user/catd.service

install-keys: catkeys units/catkeys.socket
	install -Dm755 catkeys /usr/local/bin/catkeys
	install -Dm644 units/catkeys.sysusers /etc/sysusers.d/catkeys.conf
	install -Dm644 units/70-catkeys.rules /etc/udev/rules.d/70-catkeys.rules
	install -Dm644 units/catkeys.socket /etc/systemd/system/catkeys.socket
	install -Dm644 units/catkeys.service /etc/systemd/system/catkeys.service

clean:
	rm -f catd catkeys *.o idle-proto.[ch] units/catkeys.socket

.PHONY: all clean install install-keys

endif
