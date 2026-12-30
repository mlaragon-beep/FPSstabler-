// A stand-in Perlin client: runs the real .wasm and answers the host calls it makes, in the wire format.
import fs from 'node:fs';
import assert from 'node:assert/strict';

const root = new URL('..', import.meta.url).pathname;
const api = process.env.PERLIN_API ?? root + '../perlin-api-main';
const header = fs.readFileSync(api + '/sdk/perlin_abi.h', 'utf8');
const num = (name) => {
  const m = header.match(new RegExp(`\\b${name}\\s*=\\s*(0x[0-9A-Fa-f]+|\\d+)`)) ?? header.match(new RegExp(`#define ${name} \\(?(0x[0-9A-Fa-f]+|\\d+)`));
  assert(m, name); return Number(m[1]);
};
const OP = Object.fromEntries(['CULL_ACTORS_GET', 'CULL_ACTORS_SET', 'CULL_BOXES_TEST', 'CULL_BLOCK_ENTITIES_GET',
  'CULL_BLOCK_ENTITIES_SET', 'CULL_VIEW_GET', 'CULL_SECTIONS_GET', 'CULL_SECTIONS_SET', 'CULL_STATS_GET', 'PARTICLE_FILTER_SET',
  'FRAME_TRACE_READ', 'GPU_FRAME_TRACE', 'GAME_RUNTIME_GET', 'FRAME_POLICY_GET', 'SETTING_LIST', 'UI_SUBMIT', 'UI_CLEAR',
  'STORAGE_WRITE', 'LOG', 'CLOCK', 'PLUGIN_PROFILE_GET', 'PLUGIN_PROFILE_RESET', 'PLUGIN_PROFILE_ENABLE'].map((n) => [num('PERLIN_OP_' + n), n]));
const EV = Object.fromEntries(['LOAD', 'UNLOAD', 'TICK', 'SETTING_CHANGED', 'SCREEN_CHANGED', 'LEVEL_LOADED'].map((n) => [n, num('PERLIN_EVENT_' + n)]));

class W {
  b = [];
  u8(v) { this.b.push(v & 255); return this; }
  #n(size, fn, v) { const a = new Uint8Array(size); new DataView(a.buffer)[fn](0, v, true); this.b.push(...a); return this; }
  u32(v) { return this.#n(4, 'setUint32', v); }
  i32(v) { return this.#n(4, 'setInt32', v); }
  u64(v) { return this.#n(8, 'setBigUint64', BigInt(v)); }
  f32(v) { return this.#n(4, 'setFloat32', v); }
  f64(v) { return this.#n(8, 'setFloat64', v); }
  str(s) { const e = new TextEncoder().encode(s); this.u32(e.length); this.b.push(...e); return this; }
  list(items, fn) { this.u32(items.length); for (const x of items) fn(x); return this; }
}
class R {
  at = 0;
  constructor(a) { this.a = a; this.v = new DataView(a.buffer, a.byteOffset, a.byteLength); }
  #n(size, fn) { const x = this.v[fn](this.at, true); this.at += size; return x; }
  u8() { return this.#n(1, 'getUint8'); }
  u32() { return this.#n(4, 'getUint32'); }
  i32() { return this.#n(4, 'getInt32'); }
  u64() { return Number(this.#n(8, 'getBigUint64')); }
  f32() { return this.#n(4, 'getFloat32'); }
  f64() { return this.#n(8, 'getFloat64'); }
  str() { const n = this.u32(); const s = new TextDecoder().decode(this.a.subarray(this.at, this.at + n)); this.at += n; return s; }
  list(fn) { return Array.from({ length: this.u32() }, fn); }
  end() { assert.equal(this.at, this.a.length, 'trailing bytes in request'); }
}

export async function boot({ settings = {}, unknown = [] } = {}) {
  const s = { enabled: 'true', profile: 'Balanced', adaptive: 'true', cull_entities: 'true', cull_blocks: 'true', particles: 'true', overlay: 'true', terrain_chunks: '10', ...settings };
  const host = {
    calls: {}, hiddenActors: [], hiddenBlocks: [], hiddenSections: [], particles: null, overlay: null, files: {}, seq: 0, frames: [],
    sentOverrides: 0, hostMs: 0, wasmMs: [],
    actors: [
      { id: 1, type: 'minecraft:player', d: 200 }, { id: 2, type: 'minecraft:zombie', d: 5 }, { id: 3, type: 'minecraft:zombie', d: 200 },
      { id: 4, type: 'minecraft:zombie', d: 40, wall: true }, { id: 5, type: 'minecraft:cow', d: 40 }, { id: 6, type: 'minecraft:tnt', d: 200 },
      { id: 7, type: 'minecraft:item', d: 70 },
    ],
  };
  const box = (w, a) => { w.f64(a.d).f64(64).f64(a.wall ? 1 : 0).f64(a.d + 1).f64(66).f64(2); };
  const answer = (op, r) => {
    const w = new W();
    switch (op) {
      case 'SETTING_LIST': w.list(Object.entries(s), ([k, v]) => w.str(k).str(v)); break;
      case 'CULL_ACTORS_GET': r.f32(); r.u32();
        w.list(host.actors, (a) => { w.u64(a.id).str(a.type); box(w, a); w.f32(a.d).u8(a.type.endsWith('player')).u8(1).u8(1).u8(0); }); break;
      case 'CULL_BOXES_TEST': {
        const boxes = r.list(() => Array.from({ length: 6 }, () => r.f64())); const frustum = r.u8(), occ = r.u8(); r.f32();
        assert.equal(frustum, 0); assert.equal(occ, 1);
        w.list(boxes, (b) => w.u8(b[2] > 0 ? 0 : 1)); break;          // wall boxes keep a positive z
      }
      case 'CULL_ACTORS_SET': host.hiddenActors = r.list(() => r.u64()); r.u8(); r.i32(); host.sentOverrides++; break;
      case 'CULL_VIEW_GET': w.f64(0).f64(64).f64(0); for (let i = 0; i < 24; i++) w.f32(0); w.i32(24); break;
      case 'CULL_BLOCK_ENTITIES_GET': r.f32(); r.u32();
        w.list([{ x: 100, hidden: true }, { x: 2 }], (b) => { w.i32(b.x).i32(64).i32(0).str('minecraft:chest'); box(w, { d: b.x }); w.u8(1).u8(0); }); break;
      case 'CULL_BLOCK_ENTITIES_SET': host.hiddenBlocks = r.list(() => [r.i32(), r.i32(), r.i32()]); r.i32(); host.sentOverrides++; break;
      case 'CULL_SECTIONS_GET': r.i32(); r.u32();
        w.list(Array.from({ length: 16384 }, (_, i) => i), (i) => w.i32(i % 48 - 24).i32(i % 8).i32(Math.floor(i / 48) % 48 - 24).u8(1).u8(0)); break;
      case 'CULL_SECTIONS_SET': host.hiddenSections = r.list(() => [r.i32(), r.i32(), r.i32()]); r.i32(); host.sentOverrides++; break;
      case 'CULL_STATS_GET': for (const v of [7, 4, host.hiddenActors.length, 2, 1, host.hiddenBlocks.length, 100, 80, host.hiddenSections.length]) w.u32(v); break;
      case 'PARTICLE_FILTER_SET': { const hidden = r.list(() => r.str()); const m = r.list(() => [r.str(), r.f32()]); assert.equal(hidden.length, 0); host.particles = m.length ? Math.round(m[0][1] * 100) / 100 : 1; break; }
      case 'FRAME_TRACE_READ': { const after = r.u64(); const limit = r.u32();
        const f = host.frames.filter((x) => x.seq > after).slice(-limit);
        w.list(['world', 'ui'], (n) => w.str(n));
        w.list(f, (x) => { w.u64(x.seq).f64(x.ms).u8(1); w.list([x.ms * 0.8, x.ms * 0.2], (v) => w.f64(v)); }); break; }
      case 'GPU_FRAME_TRACE': { const after = r.u64(); const limit = r.u32();
        w.list(host.frames.filter((x) => x.seq > after).slice(-limit), (x) => w.u64(x.seq).f64(x.ms).f64(1.5)); break; }
      case 'GAME_RUNTIME_GET': w.u32(2).u32(34).u32(1).u8(1).u8(0).i32(0); break;
      case 'FRAME_POLICY_GET': w.i32(0).i32(0).u8(0).f64(144).u8(0); break;
      case 'UI_SUBMIT': { assert.equal(r.str(), 'fpsstabler'); r.i32(); const n = r.u32(); const end = r.at + n; const lines = [];
        while (r.at < end) { const kind = r.u8(); if (kind === 1) { r.f32(); r.f32(); r.f32(); r.f32(); r.u32(); } else { assert.equal(kind, 2); r.f32(); r.f32(); r.u32(); r.f32(); r.u8(); r.u8(); lines.push(r.str()); } }
        host.overlay = lines; break; }
      case 'UI_CLEAR': r.str(); host.overlay = null; break;
      case 'STORAGE_WRITE': { const p = r.str(); host.files[p] = r.str(); break; }
      case 'LOG': r.u32(); r.str(); break;
      case 'CLOCK': w.u64(123456); break;
      case 'PLUGIN_PROFILE_GET': w.u8(1); for (const v of [100, 5e6, 2e5, 1, 1, 1, 1]) w.u64(v); break;
      case 'PLUGIN_PROFILE_RESET': break;
      case 'PLUGIN_PROFILE_ENABLE': r.u8(); break;
      default: assert.fail('unexpected op ' + op);
    }
    r.end();
    return Uint8Array.from(w.b);
  };

  let ex;
  const { instance } = await WebAssembly.instantiate(fs.readFileSync(root + 'build/fpsstabler.wasm'), { perlin: { call(op, inp, inLen, out, cap) {
    const t0 = performance.now();
    try {
    const name = OP[op >>> 0]; assert(name, 'unknown opcode ' + op);
    host.calls[name] = (host.calls[name] ?? 0) + 1;
    if (unknown.includes(name)) return -1;
    const req = new Uint8Array(ex.memory.buffer.slice(inp, inp + inLen));
    const res = answer(name, new R(req));
    if (res.length > cap) return -(res.length + 16);
    new Uint8Array(ex.memory.buffer, out, res.length).set(res);
    return res.length;
    } finally { host.hostMs += performance.now() - t0; }
  } } });
  ex = instance.exports;
  host.event = (id, w = new W()) => {
    const p = ex.perlin_alloc(w.b.length);
    new Uint8Array(ex.memory.buffer, p, w.b.length).set(w.b);
    return ex.perlin_event(id, p, w.b.length);
  };
  let tick = 0, carry = 0;
  // One 50 ms tick, with the frames that would have been drawn during it.
  host.tick = (frameMs = () => 2.3) => {
    carry += 50;
    while (carry > 0) { const seq = ++host.seq; const ms = frameMs(seq); host.frames.push({ seq, ms }); carry -= ms; }
    host.frames.splice(0, Math.max(0, host.frames.length - 256));
    const msg = new W().f32(0.05).u64(++tick);
    const before = host.hostMs, t = performance.now();
    host.event(EV.TICK, msg);
    host.wasmMs.push(performance.now() - t - (host.hostMs - before));
  };
  host.run = (n, f) => { for (let i = 0; i < n; i++) host.tick(f); };
  host.setting = (id, value, kind = 0) => host.event(EV.SETTING_CHANGED, new W().str(id).str(value).u8(kind));
  host.screen = (from, to) => host.event(EV.SCREEN_CHANGED, new W().i32(from).i32(to));
  host.event(EV.LOAD);
  const mask = ex.perlin_subscriptions_word(0);
  assert(mask & (1 << EV.TICK)); assert(!(mask & (1 << num('PERLIN_EVENT_FRAME'))), 'must not subscribe to Frame');
  host.ex = ex; host.EV = EV; host.num = num;
  return host;
}
