// Host check for main/chandwell.c: cc -I main tools/chandwell_test.c main/chandwell.c && ./a.out
#include <assert.h>
#include <stdio.h>
#include "chandwell.h"

int main(void) {
    uint8_t b[6] = {1, 2, 3, 4, 5, 6};
    assert(chd_note_bssid(b));
    assert(!chd_note_bssid(b));
    for (int i = 0; i < 5000; i++) { b[4] = i >> 8; b[5] = i; chd_note_bssid(b); }   // rolls over, never hangs
    chd_reset();
    const uint8_t plan[] = {1, 6, 11, 36, 40, 44, 48, 149};
    chd_update(6, 10, 120);    // 83/s -> 21
    chd_update(36, 2, 120);    // 16/s -> 4
    chd_update(11, 20, 120);   // 166/s -> 42
    uint8_t out[CHD_BONUS_MAX];
    size_t k = chd_pick_bonus(plan, sizeof(plan), out, CHD_BONUS_MAX);
    assert(k == 3 && out[0] == 11 && out[1] == 6 && out[2] == 36);
    for (int i = 0; i < 40; i++) chd_update(11, 0, 120);   // a quiet channel fades out
    assert(chd_score(11) == 0);
    k = chd_pick_bonus(plan, sizeof(plan), out, 1);
    assert(k == 1 && out[0] == 6);
    puts("chandwell ok");
    return 0;
}
