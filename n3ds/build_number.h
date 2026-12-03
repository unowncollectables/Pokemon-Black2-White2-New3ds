/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PBW2_BUILD_NUMBER_H
#define PBW2_BUILD_NUMBER_H

/* The port's build number, stamped into the log header and the settings
 * card so any hardware log identifies the build it came from.
 *
 * Nobody bumps it by hand. n3ds/Makefile counts it from git: the port's
 * first commit on main was build 47, and every merge to main since adds
 * one (47 + `git rev-list --count --first-parent <first commit>..HEAD`).
 * It goes in as -DPBW2_BUILD_NUMBER next to PBW2_BUILD_COMMIT, the short
 * hash. The value below is only the fallback for a tree built without
 * git history (a source zip or a shallow clone); 0 says "unknown". */
#ifndef PBW2_BUILD_NUMBER
#define PBW2_BUILD_NUMBER 0
#endif

#define PBW2_BUILD_NUMBER_TEXT_(x) #x
#define PBW2_BUILD_NUMBER_TEXT(x) PBW2_BUILD_NUMBER_TEXT_(x)

#endif /* PBW2_BUILD_NUMBER_H */
