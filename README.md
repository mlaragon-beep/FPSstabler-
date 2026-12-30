# FPSstabler 1.0.0

A Perlin client mod aimed at frame-time spikes and 1% lows. Built against Perlin API revision 27.

**Test status:** compiled, unit-tested and run against a simulated Perlin host. It has **not** been run in the
real Perlin client, on Minecraft 1.26.70 or on a Xiaomi Pad 6, so no FPS gain is claimed. Use the built-in A/B
benchmark to find out what it does on your device.

## Install

1. Use a current Perlin client (culling needs API revision 27; older builds show a message instead).
2. Copy `fpsstabler.wasm` and `fpsstabler.json` into `<Perlin data dir>/mods/`.
3. Open **Pause > Mods > FPSstabler > Settings**. It asks for no dangerous permissions, so no approval is needed.

Keep those two file names. This is not a `.perlinmod` archive: the API project does not document that
archive's layout, so the documented loose-file install is used.

## Profiles

| | Balanced | Low-Latency | Extreme |
|---|---|---|---|
| Mobs hidden beyond (blocks) | 96 | 64 | 48 |
| Dropped items and XP hidden beyond | 64 | 40 | 24 |
| Chests, signs, heads hidden beyond | 64 | 48 | 32 |
| Mobs never hidden within | 24 | 16 | 12 |
| Particle multiplier | 1.0 | 0.6 | 0.2 |
| Far terrain not drawn | no | no | beyond 10 chunks (adjustable) |

These are starting values. Adaptive recovery can tighten them by two steps. Within those distances, things
fully behind opaque blocks are hidden too. Players, bosses, TNT and projectiles are never hidden. Hidden
mobs still move, make sound and can be hit.

"Low-Latency" means less to draw. The API exposes no input-latency or synchronisation controls.

## Implemented

- **Frame-time guardian:** 30 s rolling history from Perlin's frame trace. A spike is a frame over 2.5x the
  median or median + 4 ms, whichever is larger. 1% low = FPS of the average of the slowest 1% of frames
  (other counters may define it differently).
- **Adaptive recovery:** tightens after 10 s of frequent spikes or thermal throttling, restores after 20 s
  calm. If tightening does not cut spikes, it undoes it and waits 2 minutes.
- **Scheduler:** no per-frame callback; at most one heavy job per 50 ms tick.
- **Culling:** mobs, block entities and (Extreme) far terrain sections. Overrides expire if the mod stops.
- **Particle reduction.**
- **Dashboard:** average, 1% and 0.1% low, frame average and maximum, spikes, profile, level, the renderer
  stage that grows most during spikes, GPU time, thermal status, hidden counts and the mod's own cost.
- **A/B benchmark:** 77 s in the order OFF ON ON OFF OFF ON, menus excluded. Saved to
  `mods/fpsstabler.data/benchmark_<number>.txt`.

## Not possible with this API

- Chunk loading, meshing or rebuild scheduling and prioritising.
- Entity update or animation throttling.
- Game memory, allocation or garbage-collection control, and reading memory usage.
- Vulkan, Adreno driver, shader compilation, buffer, draw-call or synchronisation control for the game's renderer.
- Real frame pacing changes. The only related control is a frame cap, which you ruled out.

## Benchmarking the five scenarios

Keep graphics settings the same and let the tablet cool between runs. Press **Start A/B benchmark** and close
the menu.

1. Standing still.
2. Walking a loaded loop.
3. Flying into new chunks.
4. Facing many entities.
5. A particle-heavy scene.

Run each at least three times. Scenarios 2 and 3 are noisy because the segments see different scenery.
"OFF" releases the mod's culling and particle changes but leaves its monitoring running, so also compare
once with the whole mod disabled, using the same external FPS counter both times.

## Things to watch

- The mod has its own cost. On a desktop CPU with a small simulated scene it was about 0.005 ms for a typical
  tick and about 0.2 ms for the heaviest (Extreme terrain). The Pad 6 and a busy world will be slower.
  Check "Mod cost" on the dashboard.
- If culling raises your spikes, turn the individual toggles off and compare.
- Extreme leaves a visible edge where far terrain stops. Set the terrain limit to 0 to turn that off.
- The API documentation does not define the particle multiplier precisely. Check it looks right in game.
- If "Spike cause" points to world or chunk work while moving, this mod cannot fix that part.

## Build from source

`PERLIN_API=/path/to/perlin-api ./build.sh` (needs clang and wasm-ld; plain C, 32-bit WebAssembly).

Tests: `node tests/test_mod.mjs`. Core tests: `cc -Isrc tests/test_core.c src/core.c -lm && ./a.out`.
