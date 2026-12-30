# FPSstabler: feature to API mapping (Perlin API revision 27)

| Requested | Real API used | Status |
|---|---|---|
| Frame-time monitoring | FrameTraceRead (frameMs, stage timings), GpuFrameTrace | Implemented, polled every 8 ticks, no Frame callback |
| Adaptive guardian / recovery | rolling histograms, GameRuntimeGet thermal | Implemented with hysteresis and a "did it help?" check |
| Chunk scheduler | none (no meshing, rebuild or upload hooks) | Impossible. Alternative: CullSectionsSet to stop drawing far terrain (Extreme) |
| Entity optimiser | CullActorsGet/Set, CullBoxesTest, CullBlockEntitiesGet/Set | Draw culling only. Updates and animation are not exposed |
| Particle optimiser | ParticleFilterSet | Implemented |
| Memory allocation / GC | none | Impossible for the game. The mod itself allocates nothing at run time |
| Frame pacing | FramePolicyGet (read), stage attribution | Diagnose only. No caps (by request), no sync control |
| Profiles / settings | manifest settings, SettingList, SettingChanged | Implemented |
| Dashboard | UiSubmit retained layer | Implemented |
| Benchmark | own A/B recorder over FrameTraceRead, StorageWrite | Implemented. Memory usage not exposed |
| Adreno / Vulkan | GpuInfo is read-only; no driver, pipeline or sync control for game rendering | Impossible |
