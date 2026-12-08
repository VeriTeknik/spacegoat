/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The updater's files (spec/update.md, section 5): `state` holds confirmed, trying and lastFailed as one line of text,
 * `marker` holds `switchedTo <slot> <counter>`. Every write is whole or absent after a power cut: a temporary file,
 * fsync, rename, then an fsync of the directory. Both files are in one directory on the data partition, which only
 * the updater's user can write; the display never can.
 */
#ifndef SG_UPDATE_STATE_H
#define SG_UPDATE_STATE_H
#include <stddef.h>

#include "update_flow.h"

/* Opens the directory: it must exist (a data partition that failed to mount is a fault, not a first start), be a
 * directory of this user's that no one else can write. 0 or -1. */
int sg_upd_state_open(const char *dir);
void sg_upd_state_close(void);
/* The directory as it was checked when opened, for every other file the updater keeps in it: nothing is opened again
 * by its path. -1 when it is not open. */
int sg_upd_state_dir_fd(void);

/* 0 found, 1 absent, -1 a fault (not a plain file of this user's, unreadable, or not of the form). */
int sg_upd_state_read(sg_upd_values *v);
int sg_upd_state_write(const sg_upd_values *v);
int sg_upd_marker_read(sg_upd_marker *m);
int sg_upd_marker_write(const sg_upd_marker *m);
/* 0 when the marker is gone (also when it was not there) and its removal is on the disk. */
int sg_upd_marker_remove(void);

/* The confirming mark (update.md section 5, confirming): `confirming <counter>`, written whole after a status answer and
 * before the mark-good call, then rewritten as `marked-good <counter>` once that call returned success. A run that finds
 * `marked-good` for the counter on trial stores `confirmed` without anything more; one that finds `confirming` calls
 * mark-good again without a new status answer. 0 found (`counter`, `marked`), 1 absent, -1 a fault. */
int sg_upd_confirming_read(int64_t *counter, int *marked);
int sg_upd_confirming_write(int64_t counter, int marked);
int sg_upd_confirming_remove(void);
size_t sg_upd_confirming_format(int64_t counter, int marked, char *out, size_t cap);
int sg_upd_confirming_parse(const char *text, size_t len, int64_t *counter, int *marked);

/* The text forms, for the tests: the line written, and the reading of one. */
size_t sg_upd_state_format(const sg_upd_values *v, char *out, size_t cap);
int sg_upd_state_parse(const char *text, size_t len, sg_upd_values *v);
size_t sg_upd_marker_format(const sg_upd_marker *m, char *out, size_t cap);
int sg_upd_marker_parse(const char *text, size_t len, sg_upd_marker *m);

/* A file of this directory, written whole as above. For the updater's other files (the downloaded file is not one). */
int sg_upd_file_write(int dir_fd, const char *name, const void *data, size_t len);
#endif
