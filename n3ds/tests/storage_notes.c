/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ARM regression. Use the same flags as follower_feed.c. */
#define main pbw2_game_main
#include "../../src/field/map/fieldmap.c"
#undef main
#include <assert.h>

static BoxPkm stored[BOX_MAX_POS];
static unsigned trays, reads;
static FieldNotes notes;
BoxSaveAccessor *GameData_GetBoxSaveAccessor(GameData *data) { return (BoxSaveAccessor *)data; }
u8 BoxSaveAccessor_GetAvailableBoxCount(BoxSaveAccessor *b) { return trays; }
u32 BoxSaveAccessor_GetLastOpenedBox(BoxSaveAccessor *b) { return 7; }
BoxPkm *BoxSaveAccessor_GetPkm(BoxSaveAccessor *b, u32 tray, u32 slot) {
    assert(tray < trays && slot < BOX_MAX_POS);
    ++reads;
    return &stored[slot];
}
BOOL PML_PkmDecrypt(BoxPkm *p) {
    p->boxDecrypted = 1;
    return TRUE;
}
u32 PML_PkmGetParam(BoxPkm *p, u32 key, void *out) {
    assert(p->boxDecrypted);
    if (key == PKM_PARAM_SPECIES) return p->pid;
    if (key == PKM_PARAM_EGG_OR_BAD_EGG) return p->pid == 25;
    assert(p->pid == 519);
    return 1;
}
BOOL PML_PkmIsRare(BoxPkm *p) { return p->pid == 519; }

int main(void) {
    GameData *data = (GameData *)&stored;
    stored[0].pid = 519;
    stored[1].pid = 25;
    stored[29].pid = 650;
    FieldRequest request = {0};
    trays = 8;
    pbw2_box_notes(&notes, data, &request);
    assert(!reads && !notes.boxReady && notes.boxCount == trays && notes.boxIndex == 7);
    request.action = NOTE_BOX;
    for (trays = 8; trays <= 24; trays += 8) {
        request.index = trays;
        reads = 0;
        pbw2_box_notes(&notes, data, &request);
        assert(!reads && !notes.boxReady);
        --request.index;
        pbw2_box_notes(&notes, data, &request);
        assert(reads == BOX_MAX_POS && notes.boxReady && notes.occupied == 2);
        assert(notes.box[0].shiny && notes.box[0].moves[3] && notes.box[0].species == 519);
        assert(notes.box[1].egg && !notes.box[1].species && !notes.box[1].item && !notes.box[1].moves[0]);
        assert(!notes.box[29].species);
        for (int i = 0; i < BOX_MAX_POS; ++i) assert(!stored[i].boxDecrypted);
    }
    reads = 0;
    pbw2_box_notes(&notes, data, &request);
    assert(!reads && !notes.boxCount && !notes.box[0].species);
    pbw2_box_notes(&notes, NULL, &request);
    assert(!notes.boxReady && !reads);
    return 0;
}
