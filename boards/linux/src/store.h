/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Everything the device keeps: a few small files in one directory that only its own user can enter. Nothing here is
 * ever logged. There is no hardware protection on a general Linux board: whoever can read the disk can read the
 * device key (README, "Known limits").
 */
#ifndef SG_STORE_H
#define SG_STORE_H
#include <stddef.h>

typedef enum { SG_STORE_SEED, SG_STORE_DEVICE_ID, SG_STORE_CODE, SG_STORE_CONFIRMED, SG_STORE_KEYS } sg_store_key;

#define SG_STORE_ABSENT (-1)
#define SG_STORE_FAULT (-2)

/* Refuses, with -1, a directory that is not this user's, that others can enter, or that is not a directory.
 * A directory that is not there is refused as well unless `create` is set: on a device it is made when the
 * software is installed, so that a volume that failed to mount is a fault and not a new device. Refused too while
 * another process has it open: the directory is held, with an exclusive lock, until this process ends. */
int sg_store_open(const char *dir, int create);
/* The length read; SG_STORE_ABSENT when there is no such value; SG_STORE_FAULT when it could not be read, is not a
 * plain file of this user's, or does not fit in `cap` - 1 bytes. `out` is NUL-terminated. "Absent" lets a caller
 * make a new value; a fault must never do that. */
int sg_store_get(sg_store_key key, void *out, size_t cap);
/* 0 when the value is on the disk, whole: written beside the old one, synced, then renamed over it. -1 otherwise:
 * the old value is still there, except when only the last step failed (the rename is done but not yet known to be
 * on the disk), where either may be found after a power cut. A caller treats -1 as a storage fault either way. */
int sg_store_set(sg_store_key key, const void *value, size_t len);
/* 0 when the value is gone (also when it was not there); -1 when it could not be removed. */
int sg_store_erase(sg_store_key key);
/* Erases every value, the key first: a wipe cut short leaves no key, and the next start, which erases every pairing
 * value before it makes a new key, finishes it. 0 only when all are gone; -1 with nothing touched when the key could
 * not be erased. */
int sg_store_wipe(void);
#endif
