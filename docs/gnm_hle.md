# Graphics at the GNM level instead of PM4: what the code and the games say

Lib's question: games call Sony's libSceGnmDriver and the GNMX library (GfxContext,
ConstantUpdateEngine, LCUE), which write raw PM4 packets that the core then reads back and turns
into Vulkan. Taking the calls at the GNMX level would give the exact intent of each draw, render
pass and buffer, cut the parsing cost, make memory tracking simpler, and allow clean per-game
graphics mods.

This is what the core and three games show. Every address is from the flat images (file offset
= address) of Bloodborne, Dark Souls III and Sekiro. Every timing is from
`tools/pm4_parse_bench.c`.

## 1. How the core handles libSceGnmDriver today

- `src/core/libraries/gnmdriver/gnmdriver.c` implements libSceGnmDriver in C. The functions
  that build commands **only write PM4 words into the game's own command buffer** and return.
  None of them calls the GPU:
  - `sceGnmDrawIndex` (gnmdriver.c:450) writes DRAW_INDEX_2 (6 words) and then a NOP packet of
    3 words. `sceGnmDrawIndexAuto` writes DRAW_INDEX_AUTO and a NOP. The indirect draws and
    `sceGnmDispatchDirect`/`Indirect` work the same way.
  - `sceGnmSetVsShader` (1851) writes 2 SET_SH_REG packets, 3 SET_CONTEXT_REG packets and a
    NOP. `sceGnmSetPsShader` (1698) writes 2 SET_SH_REG packets, 6 SET_CONTEXT_REG packets and
    a NOP. `sceGnmSetEmbeddedVsShader` (1488) writes the same packets as `sceGnmSetVsShader`,
    pointing at a full-screen-triangle shader in the core's own memory.
  - All of these run on the game's thread **while it records**, which is before the buffer is
    submitted.
- Submission goes: `sceGnmSubmitCommandBuffers` (2271) → `gnm_gpu_submit_gfx` →
  `Liverpool::SubmitGfx` (liverpool.cpp:1269). With Copy GPU Buffers on, the buffer is copied
  into `cmd_copy_ring` first. Then a `ProcessGraphics` coroutine is queued, and the GPU thread
  (`Liverpool::Process`, 144) runs it. `ProcessGraphics` (289) reads packet by packet: register
  packets are copied into `regs.reg_array`, and draw packets call `Rasterizer::Draw`
  (vk_rasterizer.cpp:329). Compute rings go through `sceGnmDingDong` → `ProcessCompute` (974)
  the same way.
- So the PM4 stream is the only record of a frame that keeps everything in order. It holds the
  state the game wrote inline and the packets the core's own HLE wrote, interleaved in one
  stream.

## 2. GNMX and libGnm are compiled into each game

Neither shows up in any import table, and the images keep no symbols. What the games import
(resolved from their import tables, `bb_got.json` and `ds3_got.json`):

| | Bloodborne | Dark Souls III |
|---|---|---|
| imports in total | 661 | 758 |
| sceGnm* imports | 45 | 108 |
| draw or dispatch imports (`sceGnmDraw*`, `sceGnmDispatch*`) | **none** apart from the two `*InitDefaultHardwareState` | all of them: DrawIndex, DrawIndexAuto, DrawIndexOffset, every indirect draw, DispatchDirect/Indirect, SetEmbeddedVs/PsShader |

**Bloodborne** (older SDK): libGnm's command buffer code writes the draw packets itself. The
image holds the DRAW_INDEX_2 header `0xc0042700` as a 32-bit immediate twice, DRAW_INDEX_AUTO
`0xc0012d00` twice, DRAW_INDEX_OFFSET_2 once and DISPATCH_DIRECT (`0xc0031502`) 4 times. The
shader-setting imports have one call site each, all in one cluster (0x1075400–0x1075a70),
which is the statically linked `DrawCommandBuffer`. **No Bloodborne draw passes through code the
core owns before the PM4 parse.**

**Dark Souls III** (SDK 3.50/4.00): there are no inline draw headers. Every draw goes through
the core's HLE, called from two copies of a statically linked libGnm `DrawCommandBuffer`, at
0x6d5774–0x6dbcd9 (dispatch at 0x6ef594–0x6f14d9) and at 0x9ec238–0x9fa8f2. Every wrapper has
the same shape:

- it loads the end of the buffer (+0x8) and the write pointer (+0x10);
- if there is not enough room, it calls the reserve callback at +0x18;
- it calls `sceGnmXxx(write pointer, packet size, …)`;
- on success it advances +0x10.

The engine calls these wrappers from many places. For example, the DrawIndexAuto wrapper
(0x6d7030) has 130 direct call sites (0x20b0d35, 0x20b2a1c, …). The DrawIndexOffset wrapper
(0x6d7450) has 21, the PS-shader wrapper (0x6d8750) 31 and DispatchDirect (0x6d8070) 20. GNMX
and the engine's renderer are inlined around those call sites.

One wrapper, 0x6d6e60, calls `sceGnmDrawIndex` with the index address set to the write pointer
+ 0x30. That means the index data sits **inside the command buffer**, behind a NOP whose payload
is `0x68752000`, so the draw reads its indices from the command buffer's own address. With Copy
GPU Buffers on, the packets are read from the copy, but those indices are still read from the
game's original buffer. Nothing in the flat image references 0x6d6e60 directly, so whether the
game uses it is not known.

**Sekiro**: this repo has no import table for it, so its slots were identified by the packet
size each call passes (the `size` argument). The distribution is exactly Dark Souls III's:
- one import slot with 8 call sites, all passing size 10 (DrawIndex): 0x3b41af0;
- one with 8 sites passing size 9: 0x3b41ae0;
- 6, 6 and 5 sites passing size 7: 0x3b41b40, 0x3b41ae8, 0x3b41af8;
- 5, 4 and 4 sites passing size 9: 0x3b41b18, 0x3b41b20, 0x3b41b00;
- 3 sites passing size 7 (WaitFlipDone): 0x3b41b78.

So it is the same libGnm, with draws through the HLE. This is inferred from argument shapes,
not from import names.

**What this means for interception**

- The **libSceGnmDriver boundary is the only interface common to every game**, and the core
  already owns it. Above it, the API (Gnm `DrawCommandBuffer`, GNMX `GfxContext`) is compiled
  into each game. Its functions are reached from hundreds of inlined call sites, and their
  layout depends on the SDK version (Bloodborne's differs from Dark Souls III's and Sekiro's).
- Hooking GNMX therefore means pattern-located hooks per game and per SDK. That is what the
  Patch Manager's `mask_jump32` lines already are. There is no generic mechanism. The byte
  shape of a wrapper (`48 8b 43 08 48 8b 7b 10` … `ff 53 18`) is too common to find them on its
  own: it appears 28/4/77 times and `call *0x18(%rbx)` 349/385/537 times in
  Bloodborne/Dark Souls III/Sekiro.
- Even in the games whose draws go through the HLE, the state each draw uses (user data,
  render targets, blend and depth) is mostly written inline by GNMX's constant update engine.
  The 4-byte header of a one-register SET_CONTEXT_REG occurs 132 times in Dark Souls III's
  image and a one-register SET_SH_REG's 18 times; in Bloodborne's, 67 and 13. So the PM4 path has to stay
  complete for every game.

## 3. What parsing costs (measured)

`tools/pm4_parse_bench.c` repeats `ProcessGraphics`' per-packet work up to the rasterizer call:
- the pending-command check;
- header decode;
- register copies, with the colour/depth target hint checks and the compute range check;
- draw fields;
- the next-packet bounds check.

The draws are calls that do nothing. The packets are the ones the core's own writers and a game
write. It also times copying the same words (Copy GPU Buffers).

The figures are the fastest of 15 rounds, from 20,000 draws, on a 2.1 GHz Xeon (the sandbox):

| draw shape | words | packets | ns/packet | ns/draw | ms per MB parsed | ms per MB copied |
|---|---|---|---|---|---|---|
| draw packet only (DRAW_INDEX_2 + NOP) | 10 | 2 | 3.95 | 7.9 | 0.21 | 0.03 |
| + VS/PS user data (2 x 16 SH regs), 4 context regs, index type, instances | 62 | 10 | 5.0 | 50 | 0.21 | 0.08 |
| + new VS and PS every draw (sceGnmSet*Shader) | 131 | 25 | 6.1 | 153 | 0.31 | 0.08 |
| + a render target setup every draw | 149 | 27 | 6.0 | 160 | 0.29 | 0.08 |

What the figures mean:

- Parsing a heavy frame costs about **0.5 ms on the GPU thread**: 3,000 draws, each with new
  shaders and a target setup. A light frame costs about 0.15 ms. The GPU thread is not the
  game's thread, so neither delays the game directly.
- The draw packet's own share is **about 8 ns per draw**, which is 24 µs for 3,000 draws.
  Taking intent straight from the HLE'd `sceGnmDraw*` calls could save only that much. It would
  save it only in Dark Souls III and Sekiro (nothing in Bloodborne), and every state packet
  around the draw would still have to be parsed.
- What the GPU thread spends per draw beyond that is in `Rasterizer::Draw`: `FilterDraw` and
  its notes, `DrawPipeline` (a key built from the registers and then looked up),
  `BindResources`, `BeginRendering` and the Vulkan calls. Measuring that takes a GPU and a
  game's frame, and it has not been done yet. The parse is not where the time goes.

## 4. Why the HLE draws are not sent to the rasterizer directly

The HLE call happens at record time on the game's thread. The draw runs at parse time on the
GPU thread, after any number of these:

- the buffer is submitted more than once (prebuilt command buffers);
- it is copied (Copy GPU Buffers);
- the game rewrites it.

Dark Souls III's inline-index wrapper writes index data after the call returns, and predication
can apply to the draw. A side channel keyed by packet address would have to be checked against
the packet on every use, which costs at least as much as parsing the 10-word packet it replaces.
Then there would be two sources of truth for one draw. There is nothing measurable to gain and a
real risk, so this is not done.

## 5. Ways forward that are exact

1. **Use the stream itself as the side channel.** The core already does this. Flips are NOP
   packets with core-chosen payloads (`PREPARE_FLIP`, `PATCHED_FLIP`), and
   `sceGnmSetEmbeddedVsShader` points the VS at the core's own full-screen shader. A draw with
   that VS address is a full-screen pass, which is exact and needs no lookup. The NOP that
   `sceGnmDrawIndex` and the `sceGnmSet*Shader` functions write after their packets belongs to
   the core: only its first word is set today. A tag there (which HLE function wrote it, and
   its arguments) travels with the packets through copies and resubmits, and the parse reads it
   where it already steps over the NOP. Nothing uses such a tag yet, so none is written yet.
2. **Recover intent from the packets cheaply.** As the parse copies registers it knows which
   ones changed. A small dirty mask over context and SH register blocks would let `DrawPipeline`
   skip rebuilding and looking up its key when only user data changed between draws, which is
   the common case. This works for every game, Bloodborne included, and the PM4 stays the
   source of truth. It is the first change worth making, **once `Rasterizer::Draw`'s per-draw
   cost has been measured** so the gain can be shown.
3. **Per-game graphics mods** (resolution, ultrawide, upscaling) belong where the game decides
   them: its engine's render target and camera setup, through the Patch Manager (pattern-located
   `mask_jump32`/`cave_code` lines and the drawparam/gparam lines already used for Bloodborne,
   Dark Souls III and Sekiro). GNMX itself only sees registers. A render target's purpose (scene
   colour, post-process input, UI) is the engine's knowledge, not GNMX's.
4. **Memory tracking** keeps coming from the packets and the shaders' resource descriptors (V#,
   T#). GNMX does not track buffers, and the game's own allocator is outside the API.

## 6. Status

- Done: this document and `tools/pm4_parse_bench.c`. The suite builds the tool and runs it on
  200 draws of each shape, and it fails unless the parse steps over exactly the packets it
  wrote and lands their registers.
- Not done: no runtime change. The PM4 path is unchanged and complete. Nothing in this document
  has been run in a game.
