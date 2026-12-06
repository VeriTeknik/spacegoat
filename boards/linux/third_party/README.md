# Third-party parts of the Linux board

| Part | Where | Version | Licence |
|---|---|---|---|
| LVGL | fetched when the board is configured (`CMakeLists.txt`, `SG_LVGL_COMMIT`) | v9.6.0, commit `80ca777e37a2b176770726a02e07a6fb79ef0b39` | MIT |
| IBM Plex Sans | `fonts/IBMPlexSans.ttf` (`fonts/SHA256SUMS`) | as published by IBM | SIL Open Font License 1.1 (`fonts/OFL.txt`) |

LVGL is not vendored: the commit id pins its content.
The font is vendored unmodified.
