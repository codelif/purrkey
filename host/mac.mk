# macos: purrkeyd and purrkey-keys build as tiny ui-less app bundles so tcc grants stick to a signed identity

APPS ?= $(HOME)/Applications
AGENTS = $(HOME)/Library/LaunchAgents
FLIP ?= 0
UID := $(shell id -u)
AUBIO := $(shell brew --prefix aubio)
OPENSSL := $(shell brew --prefix openssl@3)

# pinned, the framework gets loaded into perl running as you, read the diff before bumping
MRA_REPO = https://github.com/ungive/mediaremote-adapter.git
MRA_TAG = v0.7.7
MRA_COMMIT = e3ff5021eb0875858bd05f48d2e9ba2e962d1cf6
MRA = build/mediaremote-adapter

CFLAGS += -mmacosx-version-min=14.2 -I$(AUBIO)/include -I$(OPENSSL)/include
OBJCFLAGS = -fobjc-arc
HDR = purrkeyd.h loop.h loop_int.h ../proto.h

PURRKEYD_SRC = purrkeyd.c board.c vault.c board_mac.c loop.c loop_mac.c keys.c cam_mac.c music_mac.c
PURRKEYD_OBJC = audio_mac.m desk_mac.m power_mac.m
PURRKEYD_OBJ = $(PURRKEYD_SRC:%.c=build/%.o) $(PURRKEYD_OBJC:%.m=build/%.o)
PURRKEYD_LIBS = $(AUBIO)/lib/libaubio.a $(OPENSSL)/lib/libcrypto.a -framework CoreFoundation -framework IOKit -framework CoreAudio \
	-framework CoreMediaIO -framework CoreGraphics -framework AppKit -framework Foundation \
	-framework Accelerate -framework AudioToolbox

KEYS_OBJ = build/purrkey-keys_mac.o build/loop.o build/loop_mac.o
KEYS_LIBS = -framework CoreFoundation -framework ApplicationServices

all: build/purrkeyd.app build/purrkey-keys.app

build:
	mkdir -p build

build/%.o: %.c $(HDR) | build
	$(CC) $(CFLAGS) -c -o $@ $<

build/%.o: %.m $(HDR) | build
	$(CC) $(CFLAGS) $(OBJCFLAGS) -c -o $@ $<

$(MRA)/.built: | build
	rm -rf $(MRA)
	git clone -q --depth 1 --branch $(MRA_TAG) $(MRA_REPO) $(MRA)
	test "$$(git -C $(MRA) rev-parse HEAD)" = $(MRA_COMMIT)
	cmake -S $(MRA) -B $(MRA)/build -DCMAKE_BUILD_TYPE=Release >/dev/null
	cmake --build $(MRA)/build --target MediaRemoteAdapter >/dev/null
	touch $@

build/purrkeyd.app: $(PURRKEYD_OBJ) $(MRA)/.built mac/purrkeyd.plist mac/sign.sh
	rm -rf $@
	mkdir -p $@/Contents/MacOS $@/Contents/Resources $@/Contents/Frameworks
	cp mac/purrkeyd.plist $@/Contents/Info.plist
	$(CC) -o $@/Contents/MacOS/purrkeyd $(PURRKEYD_OBJ) $(PURRKEYD_LIBS)
	ditto $(MRA)/build/MediaRemoteAdapter.framework $@/Contents/Frameworks/MediaRemoteAdapter.framework
	cp $(MRA)/bin/mediaremote-adapter.pl $@/Contents/Resources/
	sh mac/sign.sh $@/Contents/Frameworks/MediaRemoteAdapter.framework
	sh mac/sign.sh $@ --identifier in.codelif.purrkeyd

build/purrkey-keys.app: $(KEYS_OBJ) mac/purrkey-keys.plist mac/sign.sh
	rm -rf $@
	mkdir -p $@/Contents/MacOS
	cp mac/purrkey-keys.plist $@/Contents/Info.plist
	$(CC) -o $@/Contents/MacOS/purrkey-keys $(KEYS_OBJ) $(KEYS_LIBS)
	sh mac/sign.sh $@ --identifier in.codelif.purrkey-keys --options runtime

# launchd won't expand ~, so the agent plists get real paths baked in
define agent
	awk -v apps="$(APPS)" -v home="$(HOME)" -v flags="$(2)" \
		'{ gsub("@APPS@", apps); gsub("@HOME@", home); gsub("@FLAGS@", flags) } 1' \
		mac/$(1).plist.in > $(AGENTS)/$(1).plist
	launchctl bootout gui/$(UID)/$(1) 2>/dev/null || true
	launchctl bootstrap gui/$(UID) $(AGENTS)/$(1).plist
endef

install: build/purrkeyd.app
	mkdir -p $(APPS) $(AGENTS) $(HOME)/.local/bin
	launchctl bootout gui/$(UID)/in.codelif.purrkeyd 2>/dev/null || true
	rm -rf $(APPS)/purrkeyd.app
	ditto build/purrkeyd.app $(APPS)/purrkeyd.app
	ln -sf $(APPS)/purrkeyd.app/Contents/MacOS/purrkeyd $(HOME)/.local/bin/purrkeyd
	ln -sf $(APPS)/purrkeyd.app/Contents/MacOS/purrkeyd $(HOME)/.local/bin/purrkey
	$(call agent,in.codelif.purrkeyd,$(if $(filter 1,$(FLIP)),\t\t<string>-f</string>\n,))

install-keys: build/purrkey-keys.app
	mkdir -p $(APPS) $(AGENTS)
	launchctl bootout gui/$(UID)/in.codelif.purrkey-keys 2>/dev/null || true
	rm -rf $(APPS)/purrkey-keys.app
	ditto build/purrkey-keys.app $(APPS)/purrkey-keys.app
	$(call agent,in.codelif.purrkey-keys,)

uninstall:
	for a in in.codelif.purrkeyd in.codelif.purrkey-keys; do launchctl bootout gui/$(UID)/$$a 2>/dev/null || true; done
	rm -rf $(APPS)/purrkeyd.app $(APPS)/purrkey-keys.app $(HOME)/.local/bin/purrkeyd $(HOME)/.local/bin/purrkey
	rm -f $(AGENTS)/in.codelif.purrkeyd.plist $(AGENTS)/in.codelif.purrkey-keys.plist

clean:
	rm -rf build

.PHONY: all install install-keys uninstall clean
