/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* CPU hashes and GPU sequence numbers are independent namespaces.
 * A switch counts once, then a held GPU sequence must count as held. */
typedef struct {
    uint64_t key;
    bool gpu, valid;
} PresentPicture;

static inline bool PresentPicture_Changed(PresentPicture *last, bool gpu, uint64_t key) {
    bool changed = !last->valid || last->gpu != gpu || last->key != key;
    *last = (PresentPicture){key, gpu, true};
    return changed;
}

typedef struct {
    uint64_t start, last, worst;
    unsigned fresh, slow;
    bool running;
} PresentInterval;

typedef struct {
    unsigned fps, worstGapMs10, slow;
} PresentIntervalStats;

/* Count intervals between completed swaps, including waits outside
 * Present_NoteFrame's work span. The boundary is shared by adjacent
 * windows. A first picture establishes time zero, with no assumed gap. */
static inline bool PresentInterval_Note(PresentInterval *window, uint64_t finish,
                                         bool fresh, uint64_t hz, PresentIntervalStats *out) {
    if (!window->running) {
        window->start = window->last = finish;
        window->running = true;
        return false;
    }
    uint64_t gap = finish - window->last;
    window->last = finish;
    if (gap > window->worst) window->worst = gap;
    if (gap > hz / 20) ++window->slow;
    if (fresh) ++window->fresh;
    uint64_t elapsed = finish - window->start;
    if (elapsed < hz / 2) return false;
    out->fps = (unsigned)((window->fresh * hz + elapsed / 2) / elapsed);
    out->worstGapMs10 = (unsigned)(window->worst * 10000ull / hz);
    out->slow = window->slow;
    window->start = finish;
    window->fresh = window->slow = 0;
    window->worst = 0;
    return true;
}
