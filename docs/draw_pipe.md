# Draw pipe: each draw on two threads

Bloodborne's recomp (bbport, `docs/parallel_gpu.md` there) split the GPU thread's work per draw
in two: the GPU thread (stage A) decodes PM4, keeps the registers and picks the pipeline, and a
second thread (stage B) does the rest of the draw (textures, buffers, targets, barriers,
descriptors, dynamic state, recording). It measured +19% (16 threads and 4 cores / 8 threads
alike) and, with a constant ring, +32% in Hunter's Nightmare. Its version takes locks and makes
stage A wait for stage B to run dry about 7 times a frame. This core's is lock-free and stage A
does not wait for stage B, save when the ring between them is full.

## Design

- **One ring**, single producer (stage A) and single consumer (stage B), of fixed size, made
  once. Stage A writes packets; stage B reads them in order.
- **Everything in order on stage B.** A draw or dispatch is a packet; so is every other thing
  the rasterizer does from the GPU thread (fences and end-of-pipe events, WriteData, DmaData,
  copies and fills, flips, markers, indirect draws). Stage B runs them in stream order, so
  nothing the game can see (a fence, a label, a flip) gets ahead of a draw before it, and
  stage A never drains stage B.
- **The one wait:** the ring full. Stage A waits on an event stage B signals as it frees room
  (`retro_eventcount`), no spinning, no sleeping.
- **Registers:** stage B keeps its own register file. Liverpool marks the 32-word blocks it
  writes; each packet carries the blocks written since the packet before, and stage B applies
  them to its copy before it runs the packet. The rasterizer reads registers through
  `Rasterizer::Regs()`, `CbExtent()`, `DbExtent()` and `CsRegs()`, which point at Liverpool's
  on the GPU thread and at the copy on stage B.
- **Shader user data:** what a stage's `Shader::Info` reads through its user data span and its
  flattened user data is snapshotted with the packet (stage A fills it while it picks the
  pipeline), and stage B reads the snapshot.
- **Memory the game writes:** the end-of-pipe fence and the labels are written by stage B, in
  order, after the draws before them are recorded, so the game cannot reuse memory a draw
  still has to read.
- **Faults and other threads:** the caches stage B owns are already lock-free (combiners);
  write faults from the game's threads go on as now.
- **Core option**, off by default until it has been run in games; with it off nothing changes.

## What goes where (step 4)

Stage A runs Liverpool's PM4 decoding as now and keeps the registers; it reads the game's
memory (command buffers, user data, the tables a shader's resources are walked from) and
waits where the command buffers say to wait (`WaitRegMem`, `MemSemaphore` waits, `Rewind`,
the constant engine's counters). Stage B writes everything the game or the GPU can see.

| On stage A | Through the ring to stage B |
| --- | --- |
| PM4 decoding, register writes and their marks | the register blocks written since the packet before |
| which draws are special (`ClassifyDraw`) and the pipeline of the others | the draw, its pipeline and its user data snapshots |
| the compute pipeline of a dispatch | the dispatch, its compute registers and user data |
| waits on memory and on the constant engine | `WriteData`, end-of-pipe and end-of-shader fences and their interrupts, `MemSemaphore` signals, occlusion results, `GetLodStats`, `DmaData` |
| the constant engine's `DumpConstRam` (stage A reads what it dumps) | the drawing engine's counter, which the constant engine waits on before it dumps over constants a draw still to be recorded reads |
| the pipeline cache, its compiles and what it lets go of | `PipelineCache::Defer` (`SetDeferSink`): deferred on stage B's scheduler after the draws before it |
| whether a draw may be left out while its pipeline is made, by target address (`common/target_addrs.h`, its own frame count, counted at each flip it sends) | |
| | commands sent to the GPU thread (`SendCommand`): flips and the rest |
| | submissions, flushes, markers, the device-loss notes |

Stage B counts as the GPU thread where a fault handler asks (it holds the caches' locks
while it writes).

## Steps

1. The rasterizer reads registers through `Regs()`, `CbExtent()`, `DbExtent()` and `CsRegs()`
   (no change in behaviour). Done.
2. Liverpool marks the register blocks it writes (a bitmap of 32-word blocks), and a C89
   module copies the marked blocks into a packet and applies them to a register file, with a
   test (`common`: `video_core/amdgpu/reg_blocks.h`, `libretro/tests/reg_blocks_test.c`).
   Done; the marks are taken only while the pipe runs (`Liverpool::track_reg_writes`).
   Still to mark when the pipe runs: `sceGnmSetGsRingSizes`, which the game's thread writes
   into the registers itself.
3. Shader user data through a snapshot the rasterizer installs per draw: `Shader::Info`'s
   `UserData()`, `FlatBuf()` and `FlatSize()` read a thread's own view (`ud_views`, none on
   every thread for now) or the Info's own. Done.
4. The ring (C89, `video_core/amdgpu/draw_ring.h`, `libretro/tests/draw_ring_test.c`):
   packets written in place and read where they lie, the one wait the ring full. Done.
   What stage A needs to pick pipelines on its own: `PipelineCache::Defer` and its sink,
   `Rasterizer::ClassifyDraw`, `common/target_addrs.h`. Done. Then
   stage B's thread (`rthreads`), behind the core option: draws and dispatches go through
   it, everything else too, in order.
5. Measure in a game; then the constant ring (stage A copies small read-only buffers itself).
