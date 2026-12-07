/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The status as a view (spec/device.md 10.7): the board's texts, in the board's language, over what the core read. */
#ifndef SG_STATUS_VIEW_H
#define SG_STATUS_VIEW_H

#include <sg/core.h>

#include "sg_strings.h"

/* The largest number a view writes in full; a larger one is written as this number followed by "+", eight code points,
 * which is what a figure's value may hold. */
#define SG_STATUS_VIEW_NUMBER_MAX 9999999u

#ifdef __cplusplus
extern "C" {
#endif
/*
 * Makes the status view from `s`: id `status`, source service, shape sphere. Its tone follows the level (calm,
 * decision pending: attention, critical) whatever `fresh` says; the level unknown has none. `line` is made from the
 * headline's label and count, `figures` from `monitored`, `more` (critical only) from the first item and how many
 * services of the count it does not name. Nothing of the company is used while `s` shows no status (before the company is confirmed,
 * after 60 seconds, when the hub cannot be read): the view then only says that the status is being read, with no
 * tone. `out` always passes sg_view_ok.
 */
void sg_view_from_status(const sg_status *s, sg_lang lang, sg_view *out);
#ifdef __cplusplus
}
#endif
#endif
