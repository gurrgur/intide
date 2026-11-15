/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_GESTURES_H
#define LABWC_GESTURES_H

struct seat;

/* Call before dropping pointer focus on entering the overview. */
void gestures_cancel_for_overview(struct seat *seat);
void gestures_init(struct seat *seat);
void gestures_finish(struct seat *seat);

#endif /* LABWC_GESTURES_H */
