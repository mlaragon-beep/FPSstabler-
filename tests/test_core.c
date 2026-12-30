#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "core.h"

static fs_hist h;
static fs_unseen u;

int main(void) {
    /* 99% at 2 ms, 1% at 12 ms */
    for (int i = 0; i < 9900; i++) fs_hist_add(&h, 2.01, 0);
    for (int i = 0; i < 100; i++) fs_hist_add(&h, 12.01, 1);
    assert(fabs(fs_hist_low_fps(&h, 0.01) - 1000.0 / 12.025) < 0.5);
    assert(fabs(fs_hist_mean(&h) - 2.11) < 0.01);
    assert(fabs(fs_hist_median(&h) - 2.025) < 0.01);
    fs_hist_clear(&h);
    fs_hist_add(&h, 500, 1);                      /* beyond the last bin */
    assert(fabs(fs_hist_low_fps(&h, 0.01) - 2.0) < 0.01);
    assert(fs_spike_threshold(2.0) == 6.0 && fs_spike_threshold(10.0) == 25.0);

    fs_guard g;
    fs_guard_reset(&g);
    assert(fs_guard_window(&g, 2000, 60, 0) == 0);  /* one bad window is not enough */
    assert(fs_guard_window(&g, 2000, 60, 0) == 1);
    assert(fs_guard_window(&g, 2000, 20, 0) == 1);
    assert(fs_guard_window(&g, 2000, 20, 0) == 1);  /* it helped: kept */
    for (int i = 0; i < 3; i++) assert(fs_guard_window(&g, 2000, 1, 0) == 1);
    assert(fs_guard_window(&g, 2000, 1, 0) == 0);   /* calm: restored */
    fs_guard_reset(&g);
    fs_guard_window(&g, 2000, 60, 0);
    fs_guard_window(&g, 2000, 60, 0);
    fs_guard_window(&g, 2000, 60, 0);
    assert(fs_guard_window(&g, 2000, 60, 0) == 0);  /* did not help: reverted */
    for (int i = 0; i < 20; i++) assert(fs_guard_window(&g, 2000, 60, 0) == 0);  /* cooldown */
    assert(fs_guard_window(&g, 50, 50, 0) == 0);

    assert(fs_policy_for(FS_BALANCED, 0, 10).terrain_chunks == 0);
    assert(fs_policy_for(FS_EXTREME, 0, 10).terrain_chunks == 10);
    assert(fs_policy_for(FS_EXTREME, 2, 5).terrain_chunks == 4);
    assert(fs_policy_for(FS_EXTREME, 0, 0).terrain_chunks == 0);

#define C(s) fs_actor_class(s, strlen(s))
    assert(C("minecraft:player") == FS_ACTOR_PROTECTED && C("tnt") == FS_ACTOR_PROTECTED);
    assert(C("minecraft:item") == FS_ACTOR_CLUTTER && C("minecraft:zombie") == FS_ACTOR_NORMAL);
    assert(C("item_frame_thing") == FS_ACTOR_NORMAL);

    assert(fs_unseen_update(&u, 7, 1) == 1); fs_unseen_end_pass(&u);
    assert(fs_unseen_update(&u, 7, 1) == 2); fs_unseen_end_pass(&u);
    assert(fs_unseen_update(&u, 7, 0) == 0); fs_unseen_end_pass(&u);
    assert(fs_unseen_update(&u, 7, 1) == 1);
    for (uint64_t k = 0; k < 10000; k++) fs_unseen_update(&u, k, 1);   /* overfull must not hang */
    puts("core tests passed");
}
