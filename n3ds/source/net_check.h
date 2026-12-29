/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_NET_CHECK_H
#define PBW2_NET_CHECK_H

/* Online check (setting net_check, default on): one log block per
 * launch about the console's Wi-Fi, DNS and the WFC hosts. Off starts
 * nothing. See net_check.c. */
void NetCheck_Start(void);
/* Result of the optional CPS check this launch, or NULL if disabled. */
const char *NetCheck_TestStatus(void);

#endif
