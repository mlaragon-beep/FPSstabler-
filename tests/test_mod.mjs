import assert from 'node:assert/strict';
import { boot } from './mock_host.mjs';

const spiky = (seq) => (seq % 40 === 0 ? 12 : 2.3);
const test = async (name, fn) => { await fn(); console.log('ok  ' + name); };

await test('balanced: culls only what is safe to leave out', async () => {
  const h = await boot();
  h.run(8); assert(!h.hiddenActors.includes(4), 'occlusion needs several passes first');
  h.run(40);
  assert.deepEqual([...h.hiddenActors].sort(), [3, 4, 7]);   // far zombie, zombie behind wall, dropped item past 64; player, near mob and tnt stay
  assert.deepEqual(h.hiddenBlocks, [[100, 64, 0]]);
  assert.equal(h.hiddenSections.length, 0);
  assert.equal(h.particles, null, 'balanced leaves particles alone at level 0');
});

await test('extreme: particles, dropped items and far terrain', async () => {
  const h = await boot({ settings: { profile: 'Extreme' } });
  h.run(40);
  assert.equal(h.particles, 0.2);
  assert(h.hiddenActors.includes(7) && !h.hiddenActors.includes(1) && !h.hiddenActors.includes(6));
  assert(h.hiddenSections.length > 1000);
  for (const [x, , z] of h.hiddenSections) assert(Math.hypot(x * 16 + 8, z * 16 + 8) > 160);
  h.setting('enabled', 'false');
  assert.equal(h.particles, 1); assert.equal(h.hiddenActors.length, 0); assert.equal(h.hiddenSections.length, 0); assert.equal(h.hiddenBlocks.length, 0);
  const sent = h.sentOverrides; h.run(40); assert.equal(h.sentOverrides, sent, 'idle when disabled');
});

await test('dashboard shows correct statistics', async () => {
  const h = await boot();
  h.run(700, spiky);
  const text = h.overlay.join('\n');
  console.log(text.replace(/^/gm, '      | '));
  assert.match(text, /1% 8[23]\b/);                       // 12 ms frames are 2.5% of all
  assert.match(text, /max 12\.0 ms/);
  assert.match(text, /Spike cause: world \+/);
});

await test('adaptive: reverts when reducing work does not help', async () => {
  const h = await boot({ settings: { profile: 'LowLatency' } });
  const seen = new Set();
  for (let i = 0; i < 1200; i++) { h.tick(spiky); seen.add(h.particles); }
  assert(seen.has(0.45), 'escalated'); assert.equal(h.particles, 0.6, 'reverted');
});

await test('adaptive: keeps a reduction that helps, then recovers', async () => {
  const h = await boot({ settings: { profile: 'LowLatency' } });
  for (let i = 0; i < 500; i++) h.tick((s) => (h.particles === 0.6 && s % 40 === 0 ? 12 : 2.3));
  assert.equal(h.particles, 0.45);
  h.run(500);
  assert.equal(h.particles, 0.6);
});

await test('A/B benchmark attributes frames to the right arm and saves a report', async () => {
  const h = await boot({ settings: { profile: 'Extreme' } });
  h.run(150);
  h.setting('benchmark', '', 4);
  // Frames are slower while nothing is culled (optimizations off).
  const frames = () => (h.particles === 1 ? 4 : 2);
  h.screen(0, 1); h.run(400, () => 30); assert(!h.overlay.join().includes('benchmark'), 'waits behind a menu'); h.screen(1, 0);
  h.run(100 + 6 * 240 + 10, frames);
  const [report] = Object.values(h.files);
  console.log(report.replace(/^/gm, '      | '));
  assert.match(report, /OFF avg 250 {2}1% 2[45]\d/);
  assert.match(report, /ON {2}avg 500 {2}1% 4[89]\d/);
  assert.match(report, /1% low change: (9\d|100)\./);
  assert.equal(h.particles, 0.2, 'profile restored');
});

await test('older Perlin without culling or tracing degrades quietly', async () => {
  const h = await boot({ unknown: ['CULL_ACTORS_GET', 'FRAME_TRACE_READ'] });
  h.run(200);
  assert.equal(h.calls.CULL_ACTORS_GET, 1); assert.equal(h.calls.FRAME_TRACE_READ, 1);
  assert.match(h.overlay.join('\n'), /Frame trace not available/);
  assert.match(h.overlay.join('\n'), /needs Perlin rev 27/);
});

await test('world change and unload release everything', async () => {
  const h = await boot({ settings: { profile: 'Extreme' } });
  h.run(40); h.event(h.EV.UNLOAD);
  assert.equal(h.particles, 1); assert.equal(h.hiddenActors.length, 0); assert.equal(h.hiddenSections.length, 0); assert.equal(h.overlay, null);
});

await test('long session: memory never grows, cost per tick', async () => {
  const h = await boot({ settings: { profile: 'Extreme' } });
  h.run(100);
  const size = h.ex.memory.buffer.byteLength;
  h.wasmMs = []; h.run(6000, spiky);
  assert.equal(h.ex.memory.buffer.byteLength, size);
  const by = Array.from({ length: 8 }, () => []); h.wasmMs.forEach((v, i) => by[(i + 101) % 8].push(v));
  const stat = (a) => { const x = [...a].sort((p, q) => p - q); return `median ${x[x.length >> 1].toFixed(3)} ms, p99 ${x[(x.length * 0.99) | 0].toFixed(3)} ms`; };
  console.log(`      memory ${(size / 1048576).toFixed(1)} MB. Time inside the mod per tick (desktop CPU, host time excluded): ${stat(h.wasmMs)}`);
  ['actors', 'frame trace', 'block entities', 'environment/gpu', 'actors', 'terrain (16384 sections)', 'stats', 'overlay'].forEach((n, i) => console.log(`        slot ${i} ${n}: ${stat(by[i])}`));
  const n = Object.entries(h.calls).map(([k, v]) => [k, +(v / 6100 * 20).toFixed(2)]);
  console.log('      host calls per second:', Object.fromEntries(n));
});
