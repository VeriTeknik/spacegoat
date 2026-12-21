# SPDX-License-Identifier: AGPL-3.0-or-later
# The LVGL every LVGL board builds: the commit of release v9.6.0 and the SHA-256 of its archive
# (https://github.com/lvgl/lvgl/archive/<commit>.tar.gz). One place, so that the boards cannot drift apart; the fix in
# lvgl-canvas-cache-drop.cmake is written for exactly this release.
set(SG_LVGL_COMMIT 80ca777e37a2b176770726a02e07a6fb79ef0b39)
set(SG_LVGL_SHA256 1c10f77b8e5e7776366d56de5645958f3312b3926b71a2a811d819fc0ad0cbaa)
