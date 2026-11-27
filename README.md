# purrkey

A cat that lives on a Waveshare RP2350-GEEK and doubles as a security key.

The cat reacts to what your laptop is doing: music beats, volume, typing, notifications, battery, idle, power profile, mic and camera. The same board is also a FIDO2 passkey, an OpenPGP card and a TOTP vault, and every secret operation waits for a press on the board while the cat holds up the prompt.

## what's in here

- the firmware at the top level (`cat.c` is the entry point)
- `host/` has `purrkeyd`, the daemon that feeds the cat, plus the `purrkey` CLI ([host/README.md](host/README.md))
- `tools/osu-preview/` renders the osu! overlay to PNGs off the board

## firmware

Needs the Pico SDK (2.x) and an arm-none-eabi toolchain.

```sh
cmake -S . -B build -G Ninja
ninja -C build purrkey
picotool load -x build/purrkey.uf2 -f --vid 0x234b --pid 0x0000
```

For a first flash or a board that won't boot, hold BOOT while plugging it in and run `picotool load -x build/purrkey.uf2`.

The board shows up as `234b:0000` so pcscd's ccid driver picks up the card.

## security key

- **passkeys:** CTAP2 and U2F over HID, with credProtect, hmac-secret and largeBlob
- **openpgp:** an ed25519 signing key sealed by your PIN, over CCID
- **totp:** codes are computed on the board, and the host only syncs the time

A short press approves, and holding declines. `purrkey backup` writes a gpg-encrypted backup of the passkeys.

## osu!

While osu!lazer runs, the cat plays along: circles and sliders on the display, a cursor ring from your tablet, the cat's gaze following your pen, and bursts on every judgement. It needs [tosu](https://github.com/tosuapp/tosu), and osu has to be started through `purrkey-osu` (see the host README).

The font is [Cozette](https://github.com/slavfox/Cozette) (MIT, see `cozette/LICENSE`).
