# osu-preview

This tool builds the firmware's cat and osu overlay renderer for the desktop and autoplays a real beatmap. It writes frames as PNGs, so you can tweak the visuals without flashing.

```sh
make
./osu-preview MAP.osu THEME START_MS FRAMES EVERY OUTDIR [game.ini]
```

- `THEME` is a theme index.
- `START_MS` is the song time to start at.
- The tool renders `FRAMES` frames at 60 fps and saves every `EVERY`th one.
- Pass lazer's `game.ini` to use your skin's combo colours.

It also prints the overlay's draw time. Expect the board to run roughly 20x slower.
