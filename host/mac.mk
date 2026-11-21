# macos: catd and catkeys build as tiny ui-less app bundles so tcc grants stick to a signed identity

APPS ?= $(HOME)/Applications
AGENTS = $(HOME)/Library/LaunchAgents
FLIP ?= 0
UID := $(shell id -u)
AUBIO := $(shell brew --prefix aubio)

# pinned, the framework gets loaded into perl running as you, read the diff before bumping
MRA_REPO = https://github.com/ungive/mediaremote-adapter.git
MRA_TAG = v0.7.7
MRA_COMMIT = e3ff5021eb0875858bd05f48d2e9ba2e962d1cf6
MRA = build/mediaremote-adapter

CFLAGS += -mmacosx-version-min=14.2 -I$(AUBIO)/include
OBJCFLAGS = -fobjc-arc
HDR = catd.h loop.h loop_int.h ../proto.h

CATD_SRC = catd.c board.c board_mac.c loop.c loop_mac.c keys.c cam_mac.c music_mac.c
CATD_OBJC = audio_mac.m desk_mac.m power_mac.m
CATD_OBJ = $(CATD_SRC:%.c=build/%.o) $(CATD_OBJC:%.m=build/%.o)
CATD_LIBS = $(AUBIO)/lib/libaubio.a -framework CoreFoundation -framework IOKit -framework CoreAudio \
	-framework CoreMediaIO -framework CoreGraphics -framework AppKit -framework Foundation \
	-framework Accelerate -framework AudioToolbox

KEYS_OBJ = build/catkeys_mac.o build/loop.o build/loop_mac.o
KEYS_LIBS = -framework CoreFoundation -framework ApplicationServices

all: build/catd.app build/catkeys.app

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

build/catd.app: $(CATD_OBJ) $(MRA)/.built mac/catd.plist mac/sign.sh
	rm -rf $@
	mkdir -p $@/Contents/MacOS $@/Contents/Resources $@/Contents/Frameworks
	cp mac/catd.plist $@/Contents/Info.plist
	$(CC) -o $@/Contents/MacOS/catd $(CATD_OBJ) $(CATD_LIBS)
	ditto $(MRA)/build/MediaRemoteAdapter.framework $@/Contents/Frameworks/MediaRemoteAdapter.framework
	cp $(MRA)/bin/mediaremote-adapter.pl $@/Contents/Resources/
	sh mac/sign.sh $@/Contents/Frameworks/MediaRemoteAdapter.framework
	sh mac/sign.sh $@ --identifier in.codelif.catd

build/catkeys.app: $(KEYS_OBJ) mac/catkeys.plist mac/sign.sh
	rm -rf $@
	mkdir -p $@/Contents/MacOS
	cp mac/catkeys.plist $@/Contents/Info.plist
	$(CC) -o $@/Contents/MacOS/catkeys $(KEYS_OBJ) $(KEYS_LIBS)
	sh mac/sign.sh $@ --identifier in.codelif.catkeys --options runtime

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

install-keys: build/catkeys.app
	mkdir -p $(APPS) $(AGENTS)
	launchctl bootout gui/$(UID)/in.codelif.catkeys 2>/dev/null || true
	rm -rf $(APPS)/catkeys.app
	ditto build/catkeys.app $(APPS)/catkeys.app
	$(call agent,in.codelif.catkeys,)

uninstall:
	for a in in.codelif.catd in.codelif.catkeys; do launchctl bootout gui/$(UID)/$$a 2>/dev/null || true; done
	rm -rf $(APPS)/catd.app $(APPS)/catkeys.app $(HOME)/.local/bin/catd
	rm -f $(AGENTS)/in.codelif.catd.plist $(AGENTS)/in.codelif.catkeys.plist

clean:
	rm -rf build

.PHONY: all install install-keys uninstall clean
