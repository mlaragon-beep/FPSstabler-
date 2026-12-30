/* Pure logic: frame statistics, adaptive guardian, profiles, hysteresis. No Perlin calls here. */
#ifndef FS_CORE_H
#define FS_CORE_H
#include <stdint.h>

#define FS_BINS 2000           /* 0.05 ms each, 0..100 ms; slower frames go in the last bin */
#define FS_BIN_MS 0.05

typedef struct {
    uint32_t bin[FS_BINS];
    uint32_t count, spikes;
    double sum, max;
} fs_hist;

void fs_hist_clear(fs_hist* h);
void fs_hist_add(fs_hist* h, double ms, int spike);
void fs_hist_merge(fs_hist* into, const fs_hist* from);
double fs_hist_mean(const fs_hist* h);
double fs_hist_median(const fs_hist* h);
/* FPS of the slowest `fraction` of frames: 1000 / mean frame time of those frames. */
double fs_hist_low_fps(const fs_hist* h, double fraction);
double fs_spike_threshold(double median_ms);

enum { FS_BALANCED = 0, FS_LOW_LATENCY = 1, FS_EXTREME = 2 };
#define FS_MAX_LEVEL 2

typedef struct {
    int level;
    int bad, good;      /* consecutive windows */
    int cooldown;       /* windows during which no escalation is tried */
    int trial;          /* windows left to judge the last escalation, 0 when none */
    double before;      /* spike fraction before the escalation */
    double during;
} fs_guard;

void fs_guard_reset(fs_guard* g);
/* Feed one finished window. Returns the level to use from now on. */
int fs_guard_window(fs_guard* g, uint32_t frames, uint32_t spikes, int hot);

typedef struct {
    float actor_max, actor_near;   /* blocks; beyond max is hidden, within near is never hidden */
    float clutter_max;             /* dropped items and XP orbs */
    float block_max, block_near;
    float particles;               /* multiplier, 1 = untouched */
    int terrain_chunks;            /* 0 = draw all terrain */
} fs_policy;

fs_policy fs_policy_for(int profile, int level, int terrain_setting);

enum { FS_ACTOR_NORMAL = 0, FS_ACTOR_PROTECTED = 1, FS_ACTOR_CLUTTER = 2 };
int fs_actor_class(const char* type, uint32_t len);

/* Counts in how many passes in a row something was out of sight. Fixed memory. */
#define FS_SLOTS 4096
typedef struct {
    uint64_t key[2][FS_SLOTS];
    uint8_t n[2][FS_SLOTS];
    uint32_t used;      /* entries in the table being written */
    int cur;
} fs_unseen;

void fs_unseen_clear(fs_unseen* u);
/* Returns the new streak. 0 when visible. */
int fs_unseen_update(fs_unseen* u, uint64_t key, int out_of_sight);
void fs_unseen_end_pass(fs_unseen* u);

#endif
