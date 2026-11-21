# macos: catd and catkeys build as tiny ui-less app bundles so tcc grants stick to a signed identity

APPS ?= $(HOME)/Applications
AGENTS = $(HOME)/Library/LaunchAgents
FLIP ?= 0
UID := $(shell id -u)

CFLAGS += -mmacosx-version-min=14.2
HDR = catd.h loop.h loop_int.h ../proto.h

CATD_SRC = catd.c board.c board_mac.c loop.c loop_mac.c keys.c
CATD_OBJ = $(CATD_SRC:%.c=build/%.o)
CATD_FW = -framework CoreFoundation -framework IOKit

all: build/catd.app

build:
	mkdir -p build

build/%.o: %.c $(HDR) | build
	$(CC) $(CFLAGS) -c -o $@ $<

build/catd.app: $(CATD_OBJ) mac/catd.plist mac/sign.sh
	rm -rf $@
	mkdir -p $@/Contents/MacOS
	cp mac/catd.plist $@/Contents/Info.plist
	$(CC) -o $@/Contents/MacOS/catd $(CATD_OBJ) $(CATD_FW)
	sh mac/sign.sh $@ --identifier in.codelif.catd

# launchd won't expand ~, so the agent plists get real paths baked in
define agent
	awk -v apps="$(APPS)" -v home="$(HOME)" -v flags="$(2)" \
		'{ gsub("@APPS@", apps); gsub("@HOME@", home); gsub("@FLAGS@", flags) } 1' \
		mac/$(1).plist.in > $(AGENTS)/$(1).plist
	launchctl bootout gui/$(UID)/$(1) 2>/dev/null || true
	launchctl bootstrap gui/$(UID) $(AGENTS)/$(1).plist
endef

install: build/catd.app
	mkdir -p $(APPS) $(AGENTS) $(HOME)/.local/bin
	launchctl bootout gui/$(UID)/in.codelif.catd 2>/dev/null || true
	rm -rf $(APPS)/catd.app
	ditto build/catd.app $(APPS)/catd.app
	ln -sf $(APPS)/catd.app/Contents/MacOS/catd $(HOME)/.local/bin/catd
	$(call agent,in.codelif.catd,$(if $(filter 1,$(FLIP)),\t\t<string>-f</string>\n,))

uninstall:
	launchctl bootout gui/$(UID)/in.codelif.catd 2>/dev/null || true
	rm -rf $(APPS)/catd.app $(AGENTS)/in.codelif.catd.plist $(HOME)/.local/bin/catd

clean:
	rm -rf build

.PHONY: all install uninstall clean
