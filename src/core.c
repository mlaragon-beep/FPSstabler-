#include "core.h"

static void zero(void* p, unsigned long n) {
    unsigned char* b = p;
    while (n--) *b++ = 0;
}

void fs_hist_clear(fs_hist* h) { zero(h, sizeof *h); }

void fs_hist_add(fs_hist* h, double ms, int spike) {
    int i = (int)(ms / FS_BIN_MS);
    if (i < 0) i = 0;
    if (i >= FS_BINS) i = FS_BINS - 1;
    h->bin[i]++;
    h->count++;
    h->sum += ms;
    if (ms > h->max) h->max = ms;
    if (spike) h->spikes++;
}

void fs_hist_merge(fs_hist* into, const fs_hist* from) {
    for (int i = 0; i < FS_BINS; i++) into->bin[i] += from->bin[i];
    into->count += from->count;
    into->spikes += from->spikes;
    into->sum += from->sum;
    if (from->max > into->max) into->max = from->max;
}

double fs_hist_mean(const fs_hist* h) { return h->count ? h->sum / h->count : 0.0; }

double fs_hist_median(const fs_hist* h) {
    uint32_t seen = 0, half = (h->count + 1) / 2;
    if (!h->count) return 0.0;
    for (int i = 0; i < FS_BINS; i++) {
        seen += h->bin[i];
        if (seen >= half) return (i + 0.5) * FS_BIN_MS;
    }
    return 0.0;
}

double fs_hist_low_fps(const fs_hist* h, double fraction) {
    if (!h->count) return 0.0;
    uint32_t want = (uint32_t)(h->count * fraction + 0.999);
    if (want < 1) want = 1;
    uint32_t left = want;
    double total = 0.0;
    for (int i = FS_BINS - 1; i >= 0 && left; i--) {
        uint32_t take = h->bin[i] < left ? h->bin[i] : left;
        /* The overflow bin has no upper edge; use the worst frame for it. */
        total += take * (i == FS_BINS - 1 ? h->max : (i + 0.5) * FS_BIN_MS);
        left -= take;
    }
    double mean = total / want;
    return mean > 0.0 ? 1000.0 / mean : 0.0;
}

double fs_spike_threshold(double median_ms) {
    double a = median_ms * 2.5, b = median_ms + 4.0;
    return a > b ? a : b;
}

void fs_guard_reset(fs_guard* g) { zero(g, sizeof *g); }

int fs_guard_window(fs_guard* g, uint32_t frames, uint32_t spikes, int hot) {
    if (frames < 100) return g->level;      /* too little data to judge */
    double frac = (double)spikes / frames;
    if (g->cooldown) g->cooldown--;

    if (g->trial) {
        g->during += frac;
        if (--g->trial == 0 && !hot && g->during / 2.0 > g->before * 0.85) {
            /* Less work did not mean fewer spikes: give the visuals back and stop trying for a while. */
            g->level--;
            g->cooldown = 24;
        }
        g->bad = g->good = 0;
        return g->level;
    }

    int bad = hot || frac > 0.01;
    int good = !hot && frac < 0.004;
    g->bad = bad ? g->bad + 1 : 0;
    g->good = good ? g->good + 1 : 0;

    if (g->bad >= 2 && g->level < FS_MAX_LEVEL && !g->cooldown) {
        g->level++;
        g->bad = 0;
        g->before = frac;
        g->during = 0.0;
        g->trial = 2;
    } else if (g->good >= 4 && g->level > 0) {
        g->level--;
        g->good = 0;
    }
    return g->level;
}

fs_policy fs_policy_for(int profile, int level, int terrain_setting) {
    static const fs_policy table[3][FS_MAX_LEVEL + 1] = {
        /* actor_max near clutter block_max near particles terrain */
        {{96, 24, 64, 64, 16, 1.00f, 0}, {80, 20, 48, 56, 16, 0.75f, 0}, {64, 16, 40, 48, 16, 0.50f, 0}},
        {{64, 16, 40, 48, 12, 0.60f, 0}, {56, 16, 32, 40, 12, 0.45f, 0}, {48, 12, 24, 32, 12, 0.30f, 0}},
        {{48, 12, 24, 32, 8, 0.20f, 0}, {40, 12, 20, 24, 8, 0.10f, 0}, {32, 12, 16, 20, 8, 0.00f, 0}},
    };
    if (profile < 0 || profile > 2) profile = FS_BALANCED;
    if (level < 0) level = 0;
    if (level > FS_MAX_LEVEL) level = FS_MAX_LEVEL;
    fs_policy p = table[profile][level];
    if (profile == FS_EXTREME && terrain_setting > 0) {
        int chunks = terrain_setting - 2 * level;
        p.terrain_chunks = chunks < 4 ? 4 : chunks;
    }
    return p;
}

static int same(const char* a, uint32_t n, const char* b) {
    uint32_t i = 0;
    for (; i < n; i++)
        if (!b[i] || a[i] != b[i]) return 0;
    return b[i] == 0;
}

int fs_actor_class(const char* type, uint32_t len) {
    static const char* const keep[] = {
        "player", "ender_dragon", "wither", "warden", "tnt", "tnt_minecart", "arrow", "thrown_trident",
        "trident", "ender_pearl", "snowball", "egg", "fireball", "small_fireball", "dragon_fireball",
        "wither_skull", "wither_skull_dangerous", "splash_potion", "lingering_potion", "wind_charge_projectile",
        "breeze_wind_charge_projectile", "shulker_bullet", "fishing_hook", "ender_crystal", "end_crystal",
        "lightning_bolt", "falling_block", "evocation_fang", "llama_spit",
    };
    static const char* const clutter[] = {"item", "xp_orb", "experience_orb"};
    uint32_t start = 0;
    for (uint32_t i = 0; i < len; i++)
        if (type[i] == ':') start = i + 1;
    const char* name = type + start;
    uint32_t n = len - start;
    for (unsigned i = 0; i < sizeof keep / sizeof *keep; i++)
        if (same(name, n, keep[i])) return FS_ACTOR_PROTECTED;
    for (unsigned i = 0; i < sizeof clutter / sizeof *clutter; i++)
        if (same(name, n, clutter[i])) return FS_ACTOR_CLUTTER;
    return FS_ACTOR_NORMAL;
}

void fs_unseen_clear(fs_unseen* u) { zero(u, sizeof *u); }

static uint32_t slot_of(uint64_t key) { return (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 52); }

/* An entry is in use when its count is not 0; visible things are simply not stored. */
int fs_unseen_update(fs_unseen* u, uint64_t key, int out_of_sight) {
    if (!out_of_sight) return 0;
    int prev = u->cur ^ 1, streak = 1;
    for (uint32_t i = slot_of(key), k = 0; k < FS_SLOTS; k++, i = (i + 1) & (FS_SLOTS - 1)) {
        if (!u->n[prev][i]) break;
        if (u->key[prev][i] == key) {
            streak = u->n[prev][i] < 200 ? u->n[prev][i] + 1 : 200;
            break;
        }
    }
    if (u->used < FS_SLOTS * 3 / 4) {
        uint32_t i = slot_of(key);
        while (u->n[u->cur][i] && u->key[u->cur][i] != key) i = (i + 1) & (FS_SLOTS - 1);
        if (!u->n[u->cur][i]) u->used++;
        u->key[u->cur][i] = key;
        u->n[u->cur][i] = (uint8_t)streak;
    }
    return streak;
}

void fs_unseen_end_pass(fs_unseen* u) {
    u->cur ^= 1;
    zero(u->n[u->cur], sizeof u->n[u->cur]);
    u->used = 0;
}
