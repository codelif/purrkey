# host

- `purrkeyd` watches the laptop and streams state to the board over USB serial. It runs as a user service.
- `purrkey` is the CLI. It is the same binary as `purrkeyd`, chosen by the name it's started as, and it talks to the daemon over `$XDG_RUNTIME_DIR/purrkeyd.sock`.
- `purrkey-keys` is a tiny socket-activated system service that reads keyd's virtual keyboard and passes keypress counts (not keys) to purrkeyd, so the cat reacts to typing.
- `purrkey-osu` launches osu!lazer so tosu is allowed to read its memory.

## build and install (linux)

Deps: libsystemd, libudev, libpulse, aubio, wayland-client, wayland-protocols, openssl, libwebsockets, json-c.

```sh
make
make install                    # purrkeyd, purrkey, pickers, user unit, purrkey-osu
pkexec make install-keys        # purrkey-keys, udev rules, sysusers
systemctl --user enable --now purrkeyd
```

`60-purrkey.rules` gives the logged-in user access to the board. The rest of the Linux side assumes Hyprland.

macOS builds go through `mac.mk`: the binaries are wrapped in signed app bundles so TCC permissions stick.

## cli

Run `purrkey` with no arguments for the full list. The everyday ones:

```sh
purrkey theme [NAME]            # list or switch themes, `purrkey save` keeps it
purrkey tune NAME VALUE         # live tunables
purrkey flip [on|off]           # upside down screen, remembered across restarts
purrkey passkeys | totp         # list, pick, delete; codes need a press on the board
purrkey totp import             # otpauth uris or qr codes, no file opens a wizard
purrkey backup -o FILE          # gpg encrypted
purrkey log                     # follow board logs
```

## osu!

- Put the [tosu](https://github.com/tosuapp/tosu) release zip in `~/.local/share/tosu`. purrkeyd starts tosu when osu is running and stops it when osu exits.
- Start osu with `purrkey-osu` (the installed `osu-lazer` desktop entry and PATH shim do this for you). A plain launch can't be read under `ptrace_scope=1`.
- Tablet cursor support reads the tablet's hidraw directly and uses lazer's tablet area. Only the XP-Pen Deco mini7 V2 is listed so far, in `tablet.c`.
- `PURRKEY_OSU_DEMO=path/to/map.osu purrkeyd -v` autoplays a map on the board without osu.
