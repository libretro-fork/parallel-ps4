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
- **Core option** (Draw Pipe), off by default until it has been run in games; with it off
  nothing changes.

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
| waits on memory and on the constant engine | `WriteData`, end-of-pipe and end-of-shader fences and their interrupts, `ReleaseMem`, `MemSemaphore` signals, occlusion results, `GetLodStats`, `DmaData` |
| the constant engine's `DumpConstRam` (stage A reads what it dumps) | the drawing engine's counter, which the constant engine waits on before it dumps over constants a draw still to be recorded reads |
| the pipeline cache, its compiles and what it lets go of | `PipelineCache::Defer` (`SetDeferSink`): deferred on stage B's scheduler after the draws before it |
| whether a draw may be left out while its pipeline is made, by target address (`common/target_addrs.h`, its own frame count, counted at each flip it sends) | |
| | commands sent to the GPU thread (`SendCommand`): flips and the rest |
| | submissions, flushes, markers, the device-loss notes (stage A's notes go to stage B, `Instance::SetThreadNoteForward`) |
| | the flip interrupt of a patched flip (`PatchedFlip` NOP): its handler reads the buffer's label, set by the frame's end-of-pipe write |
| | the end of a submission (`Liverpool::pipe_submits`: the GPU is idle once stage B has recorded it) and the idle interrupt |

Stage B counts as the GPU thread where a fault handler asks (it holds the caches' locks
while it writes).

### The waits beside the full ring

- **A fault of stage A's own** that needs the GPU thread (with GPU Readbacks on: stage A
  reads or writes a page the GPU wrote, which is flushed first): the command goes straight
  to stage B (`Liverpool::SendToRecorder`), which runs it in order, and stage A waits for
  it. Stage A reads the game's memory a packet copies before it begins the packet
  (`PipeTouch`, and the constants copied before), so such a fault never comes with a
  packet half written.

- **A read after a copy into the game's memory** (`DmaData` to memory, a fill or a copy):
  stage A reads the game's memory for a draw's pick (the tables its resources are walked
  from, the V#s its vertex buffers are read through), and a game may copy what a draw's
  tables point at just before the draw. Stage A notes the copy's packet and goes on. A pick
  made while such a copy is not done yet, whose pipeline did read the game's memory (a
  stage with a table walker, a fetch shader or tessellation constants read through a
  pointer), waits until stage B has done that packet (`PipeWaitReached`) and is made again;
  a pick that read nothing there waits for nothing. Several copies in a row cost one wait.
  Decided by a council of three agents (correctness, speed, the rules) over a wait at
  every copy, which would have emptied stage B's queue each time. Finer still, later: wait
  only when the tables walked overlap the copy (the walker would have to say where it
  reads; its code is kept in the pipeline cache, so that changes the cache's walkers).
- **`CondExec`**: its condition is read on stage A; it first waits until stage B has done
  every write sent before it (fences, labels, `WriteData`). Rare.
- **A write fault of stage A's own** (the constant engine's dump) on memory something is
  being read back into: stage B lands the read back and stage A waits for it
  (`PipeWaitWritebacks`); a command would not do, stage A being the one to pass it on.

### What it does not do yet

- A cached shader permutation found to differ from its translation is kept for the session
  (the cache is started again at the next start, as before): the program's description is
  replaced in place, while stage B may be recording with it.
- Not run in a game yet.

## Steps

1. The rasterizer reads registers through `Regs()`, `CbExtent()`, `DbExtent()` and `CsRegs()`
   (no change in behaviour). Done.
2. Liverpool marks the register blocks it writes (a bitmap of 32-word blocks), and a C89
   module copies the marked blocks into a packet and applies them to a register file, with a
   test (`common`: `video_core/amdgpu/reg_blocks.h`, `libretro/tests/reg_blocks_test.c`).
   Done; the marks are taken only while the pipe runs (`Liverpool::track_reg_writes`).
3. Shader user data through a snapshot the rasterizer installs per draw: `Shader::Info`'s
   `UserData()`, `FlatBuf()` and `FlatSize()` read a thread's own view (`ud_views`, none on
   every thread for now) or the Info's own. Done.
4. The ring (C89, `video_core/amdgpu/draw_ring.h`, `libretro/tests/draw_ring_test.c`):
   packets written in place and read where they lie, the one wait the ring full. Done.
   What stage A needs to pick pipelines on its own: `PipelineCache::Defer` and its sink,
   `Rasterizer::ClassifyDraw`, `common/target_addrs.h`. Done. Stage B's thread, behind the
   core option Draw Pipe (off by default): draws and dispatches go through it, everything
   else too, in order, as in the table above. Done; `sceGnmSetGsRingSizes` is marked by
   stage A (`Liverpool::gs_rings_written`).
5. The constant ring: stage A copies a draw's small read-only buffers (16 KiB at most, as
   the buffer cache's stream buffer takes) from the game's memory into a room of its own
   (`video_core/buffer_cache/const_ring.h`, 16 MiB, mapped) as it picks the draw, and the
   packet says where; stage B binds them there instead of finding them in the buffer cache.
   Taken only where stage B would have copied them too: none of it written by the GPU, nor
   by a write sent before still to be done (`video_core/amdgpu/pending_writes.h`: the
   ranges of the fences, labels, `WriteData`, DMA and the buffers the draws write, by the
   packet they are in), nor by the draw itself. With no room free (the GPU not done with
   it) the buffer is bound as before: no wait. Stage B gives the room back as the GPU's
   ticks complete. bbport measured +32% for the pipe with its constant ring. Done; not run
   in a game yet.
6. Measure in a game.
