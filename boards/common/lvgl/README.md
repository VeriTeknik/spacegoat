# Third-party parts of the LVGL screen layer

| Part | Where | Version | Licence |
|---|---|---|---|
| LVGL | fetched when a board is configured (`boards/linux/CMakeLists.txt`, `boards/dfrobot-dfr1221/components/lvgl/CMakeLists.txt`): the archive of one commit, checked against its SHA-256 (both in `cmake/lvgl-pin.cmake`) | v9.6.0, commit `80ca777e37a2b176770726a02e07a6fb79ef0b39` | MIT |
| IBM Plex Sans | `fonts/IBMPlexSans.ttf` (`fonts/SHA256SUMS`) | as published by IBM | SIL Open Font License 1.1 (`fonts/OFL.txt`) |
| Space Grotesk Medium, a subset | `fonts/SpaceGrotesk-Medium-subset.ttf` (`fonts/SHA256SUMS`) | 2.000, `fonts/ttf/static/SpaceGrotesk-Medium.ttf` of the Space Grotesk project, subset as below | SIL Open Font License 1.1 (`fonts/SpaceGrotesk-OFL.txt`) |
| Maylo Quota Dial, the look of its dial (derived, written again in C with LVGL) | `src/view_draw.c`, the round display's dial: ticks, gauge, seven-segment digits, bars, the row of pills (the full notice is in the file) | `MayloQuotaDial/Dial.h` and `MayloQuotaDial.ino` at commit `3a343806e9a5f0f25efc2dac14e2f3312fd32a8b` | MIT |

LVGL is not vendored: the archive's digest pins its content.
One line of it is changed after the digest is checked and before it is built: `cmake/lvgl-canvas-cache-drop.cmake` says which and why.
IBM Plex Sans is vendored unmodified: every text of the board is drawn in it, and its digits are all as wide, so numbers stand in columns.

Space Grotesk draws the eyebrow and the line of a view: a face with more character for the few words read from across the room.
It is vendored as a subset (31 132 bytes in place of 116 664), modified as the licence allows (it reserves no font name): the letters of Basic Latin, Latin-1 and Latin Extended-A (Turkish among them: ç ğ ı İ ö ş ü and their capitals), the punctuation the texts use, the euro and lira signs; kerning kept, hinting and other layout features dropped (the board's rasteriser uses neither).
A letter it does not have is drawn in IBM Plex Sans.
The subset is made, byte for byte, with fontTools 4.69.1:

```
pyftsubset SpaceGrotesk-Medium.ttf --unicodes="U+0020-007E,U+00A0-00FF,U+0100-017F,U+2013-2014,U+2018-201A,U+201C-201E,U+2022,U+2026,U+20AC,U+20BA,U+2032-2033" \
  --layout-features=kern --no-hinting --desubroutinize --name-IDs='*' --output-file=SpaceGrotesk-Medium-subset.ttf
```
