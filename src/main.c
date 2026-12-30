/* FPSstabler: Perlin glue. Everything runs from 20 Hz ticks, never from the Frame event, so the game
 * does not wait on this mod every frame. At most one heavy job runs per tick. */
#define PERLIN_DEFINE_RUNTIME
#define PERLIN_HEAP_SIZE (1u << 17)
#include <perlin.h>

#include "core.h"

/* No libc: the compiler may still ask for these. */
void* memset(void* d, int v, unsigned long n) { unsigned char* p = d; while (n--) *p++ = (unsigned char)v; return d; }
void* memcpy(void* d, const void* s, unsigned long n) { unsigned char* p = d; const unsigned char* q = s; while (n--) *p++ = *q++; return d; }

#define MAX_ACTORS 1024
#define MAX_BLOCK_ENTITIES 1024
#define MAX_SECTIONS 16384
#define MAX_STAGES 32
#define WINDOW_TICKS 100            /* 5 s */
#define WINDOWS 6                   /* dashboard covers the last 30 s */
#define BENCH_SEGMENTS 6
#define BENCH_COUNTDOWN 100
#define BENCH_SETTLE 40
#define BENCH_RECORD 200

/* ---- memory: all static, nothing is allocated while playing ---- */
static uint8_t arena_mem[2u << 20];
static uint8_t reply_mem[1u << 20];
static uint8_t request_mem[1u << 18];
static perlin_arena arena;

static struct {
    int enabled, adaptive, cull_entities, cull_blocks, particles, overlay, profile, terrain_chunks;
} cfg = {1, 1, 1, 1, 1, 1, FS_BALANCED, 10};

static uint64_t tick_no;
static int have_cull = 1, have_trace = 1;
static int phase = 2;               /* 2 = local play until the host says otherwise */
static int thermal = -1, vsync_on;
static int screen_open;             /* menus and inventories are left out of the statistics */

static fs_guard guard;
static fs_policy policy;

/* what is currently overridden in the game, so it is only sent when it changes */
static int actors_set, blocks_set, sections_set;
static float particles_sent = 1.0f;

static fs_unseen unseen_actors, unseen_blocks;

/* frame statistics */
static fs_hist windows[WINDOWS], merged;
static int window_at;
static uint32_t window_ticks;
static uint64_t last_seq, last_gpu_seq;
static double median_ms;
static uint32_t missed_frames;
static double gpu_sum;
static uint32_t gpu_count;

/* which renderer stage grows during spikes */
static char stage_name[MAX_STAGES][24];
static uint32_t stage_count, stage_n_all, stage_n_spike;
static double stage_all[MAX_STAGES], stage_spike[MAX_STAGES];

static PerlinCullStats cull_stats;
static double mod_avg_ms, mod_max_ms;

static struct {
    int running, segment, on;
    uint32_t t;
    fs_hist arm[2];
    double gpu[2];
    uint32_t gpu_n[2];
} bench;
static char report[1600];
static uint32_t report_len;
static int report_show;             /* ticks left to show the result on screen */

/* ---- small text builder ---- */
typedef struct { char* p; uint32_t len, cap; } text;
static void t_str(text* t, const char* s) { while (*s && t->len < t->cap) t->p[t->len++] = *s++; }
static void t_int(text* t, int64_t v) { char b[24]; perlin_itoa(b, v); t_str(t, b); }
static void t_num(text* t, double v, int decimals) {
    if (v < 0) { t_str(t, "-"); v = -v; }
    int64_t scale = decimals == 2 ? 100 : decimals == 1 ? 10 : 1;
    int64_t n = (int64_t)(v * scale + 0.5);
    t_int(t, n / scale);
    if (decimals) {
        t_str(t, ".");
        if (decimals == 2 && n % 100 < 10) t_str(t, "0");
        t_int(t, n % scale);
    }
}

static void log_text(const char* s, uint32_t len) {
    PerlinLogRequest r;
    r.level = PERLIN_LOG_LEVEL_INFO;
    r.text.data = s;
    r.text.len = len;
    arena.used = 0;
    perlin_log(&r, &arena);
}

/* One host call into a buffer that is already large enough, so the host never builds a reply twice.
 * The decoded result lives in the arena until the next call. */
static int fetch(uint32_t op, const perlin_writer* request, perlin_reader* reply) {
    int32_t rc = perlin_call(op, request ? request->data : NULL, request ? request->len : 0u, reply_mem, sizeof reply_mem);
    arena.used = 0;
    if (rc < 0) return rc;
    *reply = perlin_reader_make(reply_mem, (uint32_t)rc);
    return 0;
}
static int send(uint32_t op, const perlin_writer* request) {
    int32_t rc = perlin_call(op, request->data, request->len, reply_mem, sizeof reply_mem);
    return rc < 0 ? rc : 0;
}
static perlin_writer request(void) { return perlin_writer_make(request_mem, sizeof request_mem); }

/* ---- overrides ---- */
static void send_actors(uint64_t* ids, uint32_t n, int ticks) {
    PerlinCullActorsSetRequest r;
    r.hidden.data = ids;
    r.hidden.len = n;
    r.nameTags = 1;
    r.ticks = ticks;
    perlin_writer w = request();
    perlin_write_CullActorsSetRequest(&w, &r);
    if (!w.overflow && send(PERLIN_OP_CULL_ACTORS_SET, &w) == 0) actors_set = n != 0;
}
static void send_blocks(PerlinCullCell* cells, uint32_t n, int ticks) {
    PerlinCullBlockEntitiesSetRequest r;
    r.hidden.data = cells;
    r.hidden.len = n;
    r.ticks = ticks;
    perlin_writer w = request();
    perlin_write_CullBlockEntitiesSetRequest(&w, &r);
    if (!w.overflow && send(PERLIN_OP_CULL_BLOCK_ENTITIES_SET, &w) == 0) blocks_set = n != 0;
}
static void send_sections(PerlinCullCell* cells, uint32_t n, int ticks) {
    PerlinCullSectionsSetRequest r;
    r.hidden.data = cells;
    r.hidden.len = n;
    r.ticks = ticks;
    perlin_writer w = request();
    perlin_write_CullSectionsSetRequest(&w, &r);
    if (!w.overflow && send(PERLIN_OP_CULL_SECTIONS_SET, &w) == 0) sections_set = n != 0;
}
static void set_particles(float mult) {
    if (mult == particles_sent) return;
    static PerlinPair_Str_F32 all;
    PerlinParticleFilterSetRequest r;
    all.first = perlin_cstr("*");
    all.second = mult;
    r.hidden.data = NULL;
    r.hidden.len = 0;
    r.multipliers.data = &all;
    r.multipliers.len = mult < 1.0f ? 1 : 0;
    perlin_writer w = request();
    perlin_write_ParticleFilterSetRequest(&w, &r);
    if (send(PERLIN_OP_PARTICLE_FILTER_SET, &w) == 0) particles_sent = mult;
}
static void release_all(void) {
    if (actors_set) send_actors(NULL, 0, 0);
    if (blocks_set) send_blocks(NULL, 0, 0);
    if (sections_set) send_sections(NULL, 0, 0);
    set_particles(1.0f);
}

static int active(void) { return bench.running ? bench.on : cfg.enabled; }

static void refresh_policy(void) {
    policy = fs_policy_for(cfg.profile, bench.running ? 0 : guard.level, cfg.terrain_chunks);
    if (!active()) {
        release_all();
        return;
    }
    set_particles(cfg.particles ? policy.particles : 1.0f);
    if (!cfg.cull_entities && actors_set) send_actors(NULL, 0, 0);
    if (!cfg.cull_blocks && blocks_set) send_blocks(NULL, 0, 0);
    if (!policy.terrain_chunks && sections_set) send_sections(NULL, 0, 0);
}

/* ---- culling ---- */
static PerlinCullBox test_box[MAX_ACTORS];
static uint8_t test_result[MAX_ACTORS];

/* Which of `n` boxes are not fully hidden behind opaque blocks. Returns 0 when the answer is not usable. */
static int test_occlusion(uint32_t n) {
    if (!n) return 1;
    PerlinCullBoxesTestRequest r;
    r.boxes.data = test_box;
    r.boxes.len = n;
    r.frustum = 0;              /* the game already does this; hiding on it would pop in on fast turns */
    r.occlusion = 1;
    r.maxDistance = 0;
    perlin_writer w = request();
    perlin_write_CullBoxesTestRequest(&w, &r);
    perlin_reader rb;
    if (w.overflow || fetch(PERLIN_OP_CULL_BOXES_TEST, &w, &rb) < 0) return 0;
    PerlinCullBoxesTestResponse out;
    perlin_read_CullBoxesTestResponse(&rb, &out, &arena);
    if (rb.failed || out.visible.len != n) return 0;
    memcpy(test_result, out.visible.data, n);
    return 1;
}

static PerlinCullBox grown(PerlinCullBox b) {
    b.minX -= 0.5; b.minY -= 0.25; b.minZ -= 0.5;
    b.maxX += 0.5; b.maxY += 0.5;  b.maxZ += 0.5;
    return b;
}

static void cull_actors(void) {
    static uint64_t hidden[MAX_ACTORS], candidate[MAX_ACTORS];
    PerlinCullActorsGetRequest req = {0.0f, MAX_ACTORS};
    perlin_writer w = request();
    perlin_write_CullActorsGetRequest(&w, &req);
    perlin_reader rb;
    int rc = fetch(PERLIN_OP_CULL_ACTORS_GET, &w, &rb);
    if (rc == -1) have_cull = 0;
    if (rc < 0) return;
    PerlinCullActorsGetResponse out;
    perlin_read_CullActorsGetResponse(&rb, &out, &arena);
    if (rb.failed) return;

    uint32_t n_hidden = 0, n_test = 0;
    for (uint32_t i = 0; i < out.actors.len && i < MAX_ACTORS; i++) {
        const PerlinCullActor* a = &out.actors.data[i];
        if (a->player) continue;
        int kind = fs_actor_class(a->type.data, a->type.len);
        if (kind == FS_ACTOR_PROTECTED || a->distance < policy.actor_near) continue;
        float limit = kind == FS_ACTOR_CLUTTER ? policy.clutter_max : policy.actor_max;
        if (a->distance > limit) {
            hidden[n_hidden++] = a->id;
        } else if (a->inView) {                 /* out of view is not drawn anyway */
            candidate[n_test] = a->id;
            test_box[n_test++] = grown(a->box);
        }
    }
    if (test_occlusion(n_test)) {
        for (uint32_t i = 0; i < n_test && n_hidden < MAX_ACTORS; i++)
            if (fs_unseen_update(&unseen_actors, candidate[i], !test_result[i]) >= 3)
                hidden[n_hidden++] = candidate[i];
        fs_unseen_end_pass(&unseen_actors);
    }
    if (n_hidden || actors_set) send_actors(hidden, n_hidden, 12);
}

static uint64_t cell_key(PerlinCullCell c) {
    return ((uint64_t)(c.x & 0x3FFFFFF) << 38) | ((uint64_t)(c.z & 0x3FFFFFF) << 12) | (uint64_t)(c.y & 0xFFF);
}

static void cull_block_entities(void) {
    static PerlinCullCell hidden[MAX_BLOCK_ENTITIES], candidate[MAX_BLOCK_ENTITIES];
    PerlinCullView view;
    perlin_reader rb;
    if (fetch(PERLIN_OP_CULL_VIEW_GET, NULL, &rb) < 0) return;
    perlin_read_CullView(&rb, &view, &arena);
    if (rb.failed) return;

    PerlinCullBlockEntitiesGetRequest req = {0.0f, MAX_BLOCK_ENTITIES};
    perlin_writer w = request();
    perlin_write_CullBlockEntitiesGetRequest(&w, &req);
    if (fetch(PERLIN_OP_CULL_BLOCK_ENTITIES_GET, &w, &rb) < 0) return;
    PerlinCullBlockEntitiesGetResponse out;
    perlin_read_CullBlockEntitiesGetResponse(&rb, &out, &arena);
    if (rb.failed) return;

    uint32_t n_hidden = 0, n_test = 0;
    for (uint32_t i = 0; i < out.blockEntities.len && i < MAX_BLOCK_ENTITIES; i++) {
        const PerlinCullBlockEntity* b = &out.blockEntities.data[i];
        double dx = b->cell.x + 0.5 - view.x, dy = b->cell.y + 0.5 - view.y, dz = b->cell.z + 0.5 - view.z;
        double d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < (double)policy.block_near * policy.block_near) continue;
        if (d2 > (double)policy.block_max * policy.block_max) {
            hidden[n_hidden++] = b->cell;
        } else {
            candidate[n_test] = b->cell;
            test_box[n_test++] = grown(b->box);
        }
    }
    if (test_occlusion(n_test)) {
        for (uint32_t i = 0; i < n_test && n_hidden < MAX_BLOCK_ENTITIES; i++)
            if (fs_unseen_update(&unseen_blocks, cell_key(candidate[i]), !test_result[i]) >= 2)
                hidden[n_hidden++] = candidate[i];
        fs_unseen_end_pass(&unseen_blocks);
    }
    if (n_hidden || blocks_set) send_blocks(hidden, n_hidden, 24);
}

static void cull_terrain(void) {
    static PerlinCullCell hidden[MAX_SECTIONS];
    PerlinCullView view;
    perlin_reader rb;
    if (fetch(PERLIN_OP_CULL_VIEW_GET, NULL, &rb) < 0) return;
    perlin_read_CullView(&rb, &view, &arena);
    if (rb.failed || view.renderDistance <= policy.terrain_chunks) {
        if (sections_set) send_sections(NULL, 0, 0);
        return;
    }
    PerlinCullSectionsGetRequest req;
    req.radius = view.renderDistance < 64 ? view.renderDistance : 64;
    req.limit = MAX_SECTIONS;
    perlin_writer w = request();
    perlin_write_CullSectionsGetRequest(&w, &req);
    if (fetch(PERLIN_OP_CULL_SECTIONS_GET, &w, &rb) < 0) return;
    PerlinCullSectionsGetResponse out;
    perlin_read_CullSectionsGetResponse(&rb, &out, &arena);
    if (rb.failed) return;

    double limit = policy.terrain_chunks * 16.0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < out.sections.len && i < MAX_SECTIONS; i++) {
        PerlinCullCell c = out.sections.data[i].cell;
        double dx = c.x * 16.0 + 8.0 - view.x, dz = c.z * 16.0 + 8.0 - view.z;
        if (dx * dx + dz * dz > limit * limit) hidden[n++] = c;
    }
    if (n || sections_set) send_sections(hidden, n, 30);
}

/* ---- frame statistics ---- */
static void reset_stats(void) {
    for (int i = 0; i < WINDOWS; i++) fs_hist_clear(&windows[i]);
    window_at = 0;
    window_ticks = 0;
    median_ms = 0;
    missed_frames = 0;
    gpu_sum = 0;
    gpu_count = 0;
    stage_count = stage_n_all = stage_n_spike = 0;
    for (int i = 0; i < MAX_STAGES; i++) stage_all[i] = stage_spike[i] = 0;
}

static int playing(void) { return phase >= 2; }
static int counting(void) { return playing() && !screen_open; }

static void read_frames(void) {
    PerlinFrameTraceReadRequest req;
    req.after = last_seq;
    req.limit = 256;
    perlin_writer w = request();
    perlin_write_FrameTraceReadRequest(&w, &req);
    perlin_reader rb;
    int rc = fetch(PERLIN_OP_FRAME_TRACE_READ, &w, &rb);
    if (rc == -1) have_trace = 0;
    if (rc < 0) return;
    PerlinClientTrace out;
    perlin_read_ClientTrace(&rb, &out, &arena);
    if (rb.failed || !out.frames.len) return;

    int first = last_seq == 0;          /* old history from before we started watching */
    int rec = bench.running && bench.t >= BENCH_SETTLE;
    if (!stage_count) {
        for (uint32_t i = 0; i < out.stages.len && i < MAX_STAGES; i++) {
            uint32_t n = out.stages.data[i].len < 23 ? out.stages.data[i].len : 23;
            memcpy(stage_name[i], out.stages.data[i].data, n);
            stage_name[i][n] = 0;
            stage_count = i + 1;
        }
    }
    for (uint32_t i = 0; i < out.frames.len; i++) {
        const PerlinFrameRecord* f = &out.frames.data[i];
        if (f->sequence <= last_seq) continue;
        if (!first && last_seq) missed_frames += (uint32_t)(f->sequence - last_seq - 1);
        last_seq = f->sequence;
        double ms = f->frameMs;
        if (first || !counting() || !(ms > 0.0) || ms > 1000.0) continue;
        int spike = median_ms > 0 && ms > fs_spike_threshold(median_ms);
        fs_hist_add(&windows[window_at], ms, spike);
        if (rec) fs_hist_add(&bench.arm[bench.on], ms, spike);
        if (f->measured) {
            stage_n_all++;
            stage_n_spike += spike;
            for (uint32_t s = 0; s < f->exclusiveMs.len && s < stage_count; s++) {
                stage_all[s] += f->exclusiveMs.data[s];
                if (spike) stage_spike[s] += f->exclusiveMs.data[s];
            }
        }
    }
    if (median_ms == 0 && windows[window_at].count >= 100) median_ms = fs_hist_median(&windows[window_at]);
}

static void read_gpu(void) {
    PerlinGpuFrameTraceRequest req;
    req.after = last_gpu_seq;
    req.limit = 256;
    perlin_writer w = request();
    perlin_write_GpuFrameTraceRequest(&w, &req);
    perlin_reader rb;
    if (fetch(PERLIN_OP_GPU_FRAME_TRACE, &w, &rb) < 0) return;
    PerlinGpuFrameTraceResponse out;
    perlin_read_GpuFrameTraceResponse(&rb, &out, &arena);
    if (rb.failed) return;
    int rec = bench.running && bench.t >= BENCH_SETTLE;
    for (uint32_t i = 0; i < out.samples.len; i++) {
        const PerlinGpuFrameSample* s = &out.samples.data[i];
        if (s->sequence <= last_gpu_seq) continue;
        last_gpu_seq = s->sequence;
        if (s->gpuMs < 0 || !counting()) continue;
        gpu_sum += s->gpuMs;
        gpu_count++;
        if (rec) { bench.gpu[bench.on] += s->gpuMs; bench.gpu_n[bench.on]++; }
    }
}

static const char* top_stage(double* extra) {
    if (!stage_n_spike || !stage_n_all) return NULL;
    int best = -1;
    double most = 0;
    for (uint32_t s = 0; s < stage_count; s++) {
        double d = stage_spike[s] / stage_n_spike - stage_all[s] / stage_n_all;
        if (d > most) { most = d; best = (int)s; }
    }
    *extra = most;
    return best < 0 ? NULL : stage_name[best];
}

static void end_window(void) {
    fs_hist* h = &windows[window_at];
    int hot = thermal >= 2;             /* Android: moderate throttling or worse */
    if (cfg.adaptive && cfg.enabled && !bench.running && playing()) {
        int before = guard.level;
        if (fs_guard_window(&guard, h->count, h->spikes, hot) != before) refresh_policy();
    }
    /* Kept still during a benchmark, so both arms use the same spike threshold. */
    if (h->count && !bench.running) median_ms = fs_hist_median(h);
    window_at = (window_at + 1) % WINDOWS;
    fs_hist_clear(&windows[window_at]);
}

static void read_environment(void) {
    perlin_reader rb;
    if (fetch(PERLIN_OP_GAME_RUNTIME_GET, NULL, &rb) == 0) {
        PerlinGameRuntimeGetResponse r;
        perlin_read_GameRuntimeGetResponse(&rb, &r, &arena);
        if (!rb.failed) { phase = (int)r.phase; thermal = r.thermal; }
    }
    if (fetch(PERLIN_OP_FRAME_POLICY_GET, NULL, &rb) == 0) {
        PerlinFramePolicyGetResponse r;
        perlin_read_FramePolicyGetResponse(&rb, &r, &arena);
        if (!rb.failed) vsync_on = r.vsync;
    }
}

static void read_own_cost(void) {
    perlin_reader rb;
    if (fetch(PERLIN_OP_PLUGIN_PROFILE_GET, NULL, &rb) < 0) return;
    PerlinPluginProfile p;
    perlin_read_PluginProfile(&rb, &p, &arena);
    if (rb.failed || !p.events) return;
    mod_avg_ms = p.eventNanos / 1e6 / p.events;
    mod_max_ms = p.maxEventNanos / 1e6;
    arena.used = 0;
    perlin_plugin_profile_reset(&arena);
}

/* ---- dashboard ---- */
static uint8_t draw_mem[4096];
static perlin_writer draw;
static int overlay_shown;

static void draw_rect(float x, float y, float wd, float h, uint32_t rgba) {
    perlin_w_u8(&draw, PERLIN_DRAW_RECT);
    perlin_w_f32(&draw, x); perlin_w_f32(&draw, y); perlin_w_f32(&draw, wd); perlin_w_f32(&draw, h);
    perlin_w_u32(&draw, rgba);
}
static void draw_line(int row, const char* s, uint32_t len) {
    perlin_w_u8(&draw, PERLIN_DRAW_TEXT);
    perlin_w_f32(&draw, 7.0f); perlin_w_f32(&draw, 43.0f + row * 9.0f);
    perlin_w_u32(&draw, 0xFFFFFFFFu);
    perlin_w_f32(&draw, 0.75f);
    perlin_w_u8(&draw, 1);
    perlin_w_u8(&draw, 0);
    perlin_w_u32(&draw, len);
    perlin_w_raw(&draw, s, len);
}

static void clear_overlay(void) {
    if (!overlay_shown) return;
    PerlinUiClearRequest r;
    r.layer = perlin_cstr("fpsstabler");
    arena.used = 0;
    perlin_ui_clear(&r, &arena);
    overlay_shown = 0;
}

static void submit_overlay(void) {
    PerlinUiSubmitRequest r;
    r.layer = perlin_cstr("fpsstabler");
    r.z = 0;
    r.commands.data = draw_mem;
    r.commands.len = draw.len;
    perlin_writer w = request();
    perlin_write_UiSubmitRequest(&w, &r);
    if (!draw.overflow && send(PERLIN_OP_UI_SUBMIT, &w) == 0) overlay_shown = 1;
}

static const char* profile_name(void) {
    return cfg.profile == FS_EXTREME ? "Extreme" : cfg.profile == FS_LOW_LATENCY ? "Low-Latency" : "Balanced";
}

#define LINE(...) do { char b_[128]; text t = {b_, 0, sizeof b_}; __VA_ARGS__; draw_line(row++, b_, t.len); } while (0)

static void update_overlay(void) {
    if (!cfg.overlay && !bench.running && !report_show) { clear_overlay(); return; }
    draw = perlin_writer_make(draw_mem, sizeof draw_mem);
    int row = 0;
    if (report_show && !bench.running) {
        draw_rect(4, 40, 250, 92, 0x000000C0u);
        uint32_t start = 0;
        for (uint32_t i = 0; i < report_len && row < 10; i++)
            if (report[i] == '\n') { draw_line(row++, report + start, i - start); start = i + 1; }
        submit_overlay();
        return;
    }
    draw_rect(4, 40, 200, bench.running ? 20 : 92, 0x000000A0u);
    if (bench.running) {
        LINE(t_str(&t, "FPSstabler benchmark "), t_int(&t, bench.segment + 1), t_str(&t, "/6"));
        LINE(t_str(&t, bench.t < BENCH_SETTLE ? "settling, optimizations " : "recording, optimizations "),
             t_str(&t, bench.on ? "ON" : "OFF"));
        submit_overlay();
        return;
    }
    fs_hist_clear(&merged);
    for (int i = 0; i < WINDOWS; i++) fs_hist_merge(&merged, &windows[i]);
    double mean = fs_hist_mean(&merged);
    LINE(t_str(&t, "FPSstabler  "), t_str(&t, profile_name()), t_str(&t, !cfg.enabled ? "  OFF" : "  ON"),
         cfg.enabled && cfg.adaptive ? (t_str(&t, "  L"), t_int(&t, guard.level)) : (void)0);
    if (!have_trace) {
        LINE(t_str(&t, "Frame trace not available: update Perlin"));
    } else {
        LINE(t_str(&t, "FPS avg "), t_num(&t, mean > 0 ? 1000.0 / mean : 0, 0),
             t_str(&t, "  1% "), t_num(&t, fs_hist_low_fps(&merged, 0.01), 0),
             t_str(&t, "  0.1% "), t_num(&t, fs_hist_low_fps(&merged, 0.001), 0));
        LINE(t_str(&t, "Frame avg "), t_num(&t, mean, 2), t_str(&t, " ms  max "), t_num(&t, merged.max, 1), t_str(&t, " ms"));
        LINE(t_str(&t, "Spikes (30 s) "), t_int(&t, merged.spikes), t_str(&t, "  missed "), t_int(&t, missed_frames));
        double extra = 0;
        const char* stage = top_stage(&extra);
        LINE(t_str(&t, "Spike cause: "),
             stage ? (t_str(&t, stage), t_str(&t, " +"), t_num(&t, extra, 1), t_str(&t, " ms")) : t_str(&t, "not measured"));
        LINE(t_str(&t, "GPU avg "), gpu_count ? (t_num(&t, gpu_sum / gpu_count, 2), t_str(&t, " ms")) : t_str(&t, "n/a"),
             thermal >= 0 ? (t_str(&t, "  thermal "), t_int(&t, thermal)) : (void)0,
             vsync_on ? t_str(&t, "  VSYNC ON") : (void)0);
    }
    if (have_cull) {
        LINE(t_str(&t, "Hidden: mobs "), t_int(&t, cull_stats.actorsHidden), t_str(&t, "  blocks "),
             t_int(&t, cull_stats.blockEntitiesHidden), t_str(&t, "  sections "), t_int(&t, cull_stats.sectionsHidden));
    } else {
        LINE(t_str(&t, "Culling not available: needs Perlin rev 27"));
    }
    LINE(t_str(&t, "Mod cost "), t_num(&t, mod_avg_ms, 2), t_str(&t, " ms/tick  max "), t_num(&t, mod_max_ms, 2));
    submit_overlay();
}

/* ---- A/B benchmark: OFF ON ON OFF OFF ON, so slow drift hits both arms alike ---- */
static const uint8_t bench_order[BENCH_SEGMENTS] = {0, 1, 1, 0, 0, 1};
static int bench_wait;

static void bench_report(void) {
    text t = {report, 0, sizeof report};
    double avg[2], low1[2], low01[2];
    t_str(&t, "FPSstabler A/B result ("); t_str(&t, profile_name()); t_str(&t, ")\n");
    for (int a = 0; a < 2; a++) {
        const fs_hist* h = &bench.arm[a];
        double mean = fs_hist_mean(h);
        avg[a] = mean > 0 ? 1000.0 / mean : 0;
        low1[a] = fs_hist_low_fps(h, 0.01);
        low01[a] = fs_hist_low_fps(h, 0.001);
        t_str(&t, a ? "ON  " : "OFF ");
        t_str(&t, "avg "); t_num(&t, avg[a], 0);
        t_str(&t, "  1% "); t_num(&t, low1[a], 0);
        t_str(&t, "  0.1% "); t_num(&t, low01[a], 0); t_str(&t, "\n");
        t_str(&t, "    "); t_num(&t, mean, 2); t_str(&t, " ms  max "); t_num(&t, h->max, 1);
        t_str(&t, "  spikes "); t_int(&t, h->spikes); t_str(&t, "/"); t_int(&t, h->count);
        t_str(&t, "\n");
        t_str(&t, "    GPU ");
        if (bench.gpu_n[a]) { t_num(&t, bench.gpu[a] / bench.gpu_n[a], 2); t_str(&t, " ms\n"); }
        else t_str(&t, "n/a\n");
    }
    t_str(&t, "1% low change: ");
    if (low1[0] > 0) { t_num(&t, (low1[1] / low1[0] - 1.0) * 100.0, 1); t_str(&t, "%\n"); }
    else t_str(&t, "n/a\n");
    t_str(&t, "Under 10% is within noise. Run it again.\n");
    report_len = t.len;
    log_text(report, report_len);

    int64_t now = 0;
    arena.used = 0;
    perlin_clock(&now, &arena);
    char name[64];
    text n = {name, 0, sizeof name - 1};
    t_str(&n, "benchmark_"); t_int(&n, now); t_str(&n, ".txt");
    PerlinStorageWriteRequest r;
    r.path.data = name;
    r.path.len = n.len;
    r.data.data = (const uint8_t*)report;
    r.data.len = report_len;
    perlin_writer w = request();
    perlin_write_StorageWriteRequest(&w, &r);
    send(PERLIN_OP_STORAGE_WRITE, &w);
}

static void bench_start(void) {
    if (!have_trace) return;
    fs_hist_clear(&bench.arm[0]);
    fs_hist_clear(&bench.arm[1]);
    bench.gpu[0] = bench.gpu[1] = 0;
    bench.gpu_n[0] = bench.gpu_n[1] = 0;
    bench_wait = BENCH_COUNTDOWN;
    report_show = 0;
}

static void bench_stop(void) {
    bench.running = 0;
    bench_wait = 0;
}

static void bench_segment(int s) {
    bench.segment = s;
    bench.on = bench_order[s];
    bench.t = 0;
    fs_unseen_clear(&unseen_actors);
    fs_unseen_clear(&unseen_blocks);
    refresh_policy();
}

/* Returns 1 on ticks where the segment changed, so no other heavy work runs in the same tick. */
static int bench_tick(void) {
    if (screen_open) return 0;          /* the benchmark waits while a menu is open */
    if (bench_wait) {
        if (--bench_wait) return 0;
        bench.running = 1;
        bench_segment(0);
        return 1;
    }
    if (!bench.running) return 0;
    bench.t++;
    if (bench.t != BENCH_SETTLE && bench.t != BENCH_SETTLE + BENCH_RECORD) return 0;
    /* Drain first, so frames are counted for the state they were drawn in. */
    bench.t--;
    read_frames();
    read_gpu();
    bench.t++;
    if (bench.t == BENCH_SETTLE) return 1;
    if (bench.segment + 1 < BENCH_SEGMENTS) {
        bench_segment(bench.segment + 1);
        return 1;
    }
    bench.running = 0;
    bench_report();
    report_show = 600;                  /* 30 s */
    refresh_policy();
    return 1;
}

/* ---- settings ---- */
static int equals(perlin_str s, const char* c) {
    uint32_t i = 0;
    for (; i < s.len; i++)
        if (!c[i] || s.data[i] != c[i]) return 0;
    return c[i] == 0;
}

static void apply_setting(perlin_str id, perlin_str v) {
    int on = equals(v, "true") || equals(v, "1");
    if (equals(id, "enabled")) cfg.enabled = on;
    else if (equals(id, "adaptive")) { cfg.adaptive = on; fs_guard_reset(&guard); }
    else if (equals(id, "cull_entities")) cfg.cull_entities = on;
    else if (equals(id, "cull_blocks")) cfg.cull_blocks = on;
    else if (equals(id, "particles")) cfg.particles = on;
    else if (equals(id, "overlay")) cfg.overlay = on;
    else if (equals(id, "profile")) {
        cfg.profile = equals(v, "Extreme") ? FS_EXTREME : equals(v, "LowLatency") ? FS_LOW_LATENCY : FS_BALANCED;
        fs_guard_reset(&guard);
    } else if (equals(id, "terrain_chunks")) {
        int n = 0;
        for (uint32_t i = 0; i < v.len && v.data[i] >= '0' && v.data[i] <= '9' && n < 1000; i++)
            n = n * 10 + (v.data[i] - '0');
        cfg.terrain_chunks = n;
    }
}

static void load_settings(void) {
    perlin_reader rb;
    if (fetch(PERLIN_OP_SETTING_LIST, NULL, &rb) < 0) return;
    PerlinSettingListResponse out;
    perlin_read_SettingListResponse(&rb, &out, &arena);
    if (rb.failed) return;
    for (uint32_t i = 0; i < out.settings.len; i++) apply_setting(out.settings.data[i].id, out.settings.data[i].value);
}

/* ---- events ---- */
static void on_tick(void) {
    tick_no++;
    if (report_show) report_show--;
    if (bench_tick()) return;

    int watching = have_trace && (cfg.overlay || (cfg.adaptive && cfg.enabled) || bench.running);
    int cull = have_cull && active() && playing();
    int slot = (int)(tick_no % 8);
    switch (slot) {
    case 0:
    case 4:
        if (cull && cfg.cull_entities) cull_actors();
        break;
    case 1:
        if (watching) read_frames();
        else last_seq = last_gpu_seq = 0;
        break;
    case 2:
        if (cull && cfg.cull_blocks) cull_block_entities();
        break;
    case 3:
        if (tick_no % 40 == 3) read_environment();
        else if (watching && (cfg.overlay || bench.running)) read_gpu();
        break;
    case 5:
        if (cull && policy.terrain_chunks) cull_terrain();
        break;
    case 6:
        if (cfg.overlay && tick_no % 80 == 6) read_own_cost();
        else if (cfg.overlay && have_cull && tick_no % 16 == 14) {
            perlin_reader rb;
            if (fetch(PERLIN_OP_CULL_STATS_GET, NULL, &rb) == 0) perlin_read_CullStats(&rb, &cull_stats, &arena);
        }
        break;
    case 7:
        if (tick_no % 16 == 7) update_overlay();
        break;
    }
    if (++window_ticks >= WINDOW_TICKS) {
        window_ticks = 0;
        end_window();
    }
}

static void world_changed(void) {
    bench_stop();
    release_all();
    fs_unseen_clear(&unseen_actors);
    fs_unseen_clear(&unseen_blocks);
    fs_guard_reset(&guard);
    reset_stats();
    last_seq = last_gpu_seq = 0;
    refresh_policy();
}

PERLIN_EXPORT(perlin_event) int32_t perlin_event(uint32_t id, const void* data, uint32_t len) {
    arena = perlin_arena_make(arena_mem, sizeof arena_mem);
    switch (id) {
    case PERLIN_EVENT_LOAD: {
        perlin_subscribe(PERLIN_EVENT_UNLOAD);
        perlin_subscribe(PERLIN_EVENT_TICK);
        perlin_subscribe(PERLIN_EVENT_SETTING_CHANGED);
        perlin_subscribe(PERLIN_EVENT_LEVEL_LOADED);
        perlin_subscribe(PERLIN_EVENT_LEVEL_UNLOADED);
        perlin_subscribe(PERLIN_EVENT_DIMENSION_CHANGED);
        perlin_subscribe(PERLIN_EVENT_SCREEN_CHANGED);
        fs_guard_reset(&guard);
        load_settings();
        PerlinPluginProfileEnableRequest p = {1};
        perlin_writer w = request();
        perlin_write_PluginProfileEnableRequest(&w, &p);
        send(PERLIN_OP_PLUGIN_PROFILE_ENABLE, &w);
        read_environment();
        refresh_policy();
        break;
    }
    case PERLIN_EVENT_UNLOAD:
        bench_stop();
        release_all();
        clear_overlay();
        break;
    case PERLIN_EVENT_TICK:
        on_tick();
        break;
    case PERLIN_EVENT_SETTING_CHANGED: {
        PerlinEventSettingChanged e;
        if (perlin_decode_event_setting_changed(data, len, &e, &arena) != 0) break;
        if (equals(e.id, "benchmark")) {
            bench_start();
        } else {
            bench_stop();
            apply_setting(e.id, e.value);
            refresh_policy();
            if (!cfg.overlay) clear_overlay();
        }
        break;
    }
    case PERLIN_EVENT_SCREEN_CHANGED: {
        PerlinEventScreen e;
        if (perlin_decode_event_screen_changed(data, len, &e, &arena) != 0) break;
        /* Count what was drawn so far under the old state first. */
        if (have_trace && last_seq) { read_frames(); read_gpu(); }
        screen_open = e.to != PERLIN_SCREEN_NONE;
        break;
    }
    case PERLIN_EVENT_LEVEL_LOADED:
    case PERLIN_EVENT_LEVEL_UNLOADED:
    case PERLIN_EVENT_DIMENSION_CHANGED:
        world_changed();
        break;
    }
    return 0;
}
