# The Direct3D 12 renderer

A second renderer beside the Vulkan one, for a frontend that runs its Direct3D 12 driver on
Windows. This file is its plan and its record: what was decided and why, what is in the tree, and
what has been run where. It is kept true as the work goes: a step that lands moves from "to do" to
"in the tree" in the commit that lands it.

On Windows and a real GPU it has been run once, with Code Vein: its pipelines were made and its
first loading screen drawn and handed to the frontend, and within the first second the device was
lost. What it was lost for is not known; what is done about it is under "What Windows does not
forgive". Everything else said here to have been run was run on vkd3d or vkd3d-proton.

## Decisions

**Shaders are DXIL, written directly.** No HLSL, no SPIR-V taken across. The shader recompiler's
IR is emitted as DXIL by C89 code of the core's own: an LLVM bitstream writer, the DXIL module (its
metadata and `dx.op` calls), and the container Direct3D 12 takes it in, with the digest the runtime
checks. The host's own shaders (blits, detiling, the output pass) are written the same way.

**Shader model 6.2.** It has what the guest's shaders need (raw buffer loads of any type, 16-bit
values, the denormal mode) and is in every Windows 10 since 1803. What it lacks is switched off in
the recompiler's profile, as it is for a Vulkan device that lacks it: 64-bit atomics, float atomic
min/max.

**A tree of its own, and no copied logic.** `src/video_core/renderer_d3d12/` holds every Direct3D
call, in C89. The texture and buffer caches' device code (images, views, samplers, barriers,
staging) is Vulkan through and through, and an interface drawn from one implementation would carry
Vulkan's shapes into the other; so the D3D12 renderer has its own. But what those files decide
(which images overlap and what becomes of them, what a draw's key is, what is dirty) is not
Vulkan's, and is not copied: it is first moved into a shared C89 module that the Vulkan code then
calls, and the D3D12 code calls the same. A decision made twice would be fixed once.

**One seam.** `src/video_core/gpu_backend.h`: two tables of functions, the rasterizer's and the
presenter's, empty until the renderer in use installs its own. The GPU command processor
(`amdgpu/liverpool.cpp`), the memory manager and the page manager call through them and name no
renderer. Generic code never calls into a renderer that is not the one running.

**The renderer follows the frontend.** A Renderer core option: Auto, Vulkan, Direct3D 12 (Windows).
Auto asks the frontend which hardware context it prefers and takes that. There is no mixing: a
Vulkan frontend is not handed Direct3D images, nor the other way round.

**Frames are handed over on the GPU, as now.** The emulator's output images are made shareable and
their handles sent once through the shared memory, as the Vulkan ones are; the core opens them in
the frontend's device and tells the frontend which to draw (`libretro_d3d12.h`, with its fenced
call where the frontend has it). The two devices have to be the same adapter. The frame slots and
the held/busy protocol do not change.

## Order of work

1. The DXIL container, its digest and the bitstream writer. **In the tree.**
2. The DXIL module. **In the tree:** the builder (`dxil_module.c`): types and constants made
   once, declared and defined functions, metadata, bodies with calls, arithmetic, compares,
   casts, selects, struct members, branches and phis, and the attributes a function promises
   (nounwind, readnone, readonly), written as LLVM 3.7 bitcode. **To do:** loads, stores and
   the rest of the instructions as the IR needs them.
   Also **in the tree:** the container's other parts (`dxil_parts.c`): the input and output
   signatures (ISG1, OSG1) and the pipeline state validation data (PSV0, in the form that goes
   with validator 1.7: runtime info 2, resource bind info 1, signature element 0), for vertex
   and pixel shaders. The module says validator 1.7 (`dx.valver`), which is what decides the
   parts' form: names kept once, parts padded, the columns a shader uses stated, and which
   outputs depend on which inputs stated twice, in the validation data and in the module
   (`dx.viewIdState`), from one table. And the whole shader (`dxil_shader.c`): the module's metadata (versions,
   shader model, entry point, signatures), the input and output operations, and the container
   written in place: the feature flags, both signatures, the validation data and the module
   each go straight to where they stay, and nothing is copied. One description of the shader
   gives the signatures in all three places they are stated. The first whole programs are the
   renderer's own (`dxil_host.c`): a vertex shader that covers the target with one triangle
   from the vertex number, and a pixel shader of one colour. **To do:** the other stages'
   validation data; resources in the metadata; feature flags other than none; outputs that
   have no register (depth, coverage, stencil).
3. A check program for Windows (`tools/dxil_d3d12_check.c`, built by the Windows cross build
   as `dxil_d3d12_check.exe`): on the display adapter and on WARP it makes a pipeline of the
   renderer's own two shaders, draws the triangle over a 64x64 target and reads every pixel
   back. The one thing that can say the runtime takes what is written here. **In the tree;
   not run yet.** Each new kind of shader gets its case added here as it is written.
4. The seam (`gpu_backend.h`), with the Vulkan renderer installed through it and unchanged.
   **In the tree:** the rasterizer's half. The command processor, the memory manager and the
   page tracker hold a `gpu_rasterizer_t` and call `gpu_rasterizer_<name>`; none of them
   names the Vulkan rasterizer any more (run.sh checks). The entry points are one list in the
   header, from which the table, the declarations and the callers' functions are all made.
   Where there is one renderer the call is the Vulkan function by name, a direct call as
   before; on Windows it goes through the rasterizer's table. The state callers read on their
   own (the occlusion counts, whether the draw pipe runs, its frame count, whether markers
   are wanted) lives in the `gpu_rasterizer_t` itself, inside the renderer's object, and is
   read without a call as before. The presenter's half the same way: `gpu_presenter_t`, made
   by `gpu_vk_presenter_create` in `gnm_gpu_create`, which is the one place that names a
   renderer and where the second one will be chosen; libSceVideoOut's GPU side calls
   `gpu_presenter_<name>`. The texture and buffer caches are still Vulkan's own and sit under the Vulkan
   rasterizer: their shared logic moves down in step 7.
5. The device: adapter, queues, heaps, the output images, the presenter and the hand-over to the
   frontend. A blank frame and the overlays, no guest draws. **In the tree, a first part**
   (`src/video_core/renderer_d3d12/`, C89, built into the Windows core, nothing calling it
   yet):
   - `d3d12_platform.h`: the system's Direct3D 12 headers on Windows, vkd3d's anywhere
     else; an event to wait on; and the one method whose C declaration differs between
     headers (where a descriptor heap starts), called as it is built.
   - `d3d12_device.c`: the device on the adapter the frontend is on (by its LUID; the two
     libraries loaded, not linked), what it can do of what a translated shader may ask
     (`d3d12_device_caps_t`), one queue, and one fence: `d3d12_device_mark` marks the queue,
     `d3d12_device_reached` asks without waiting, `d3d12_device_wait` waits on the fence's
     event. No shader model 6.2, no renderer.
   - `d3d12_commands.c`: the batches of commands, four allocators taken in turn; taking one
     again waits only if the GPU is a whole round behind.
   - `d3d12_output_images.c`: the images frames are drawn into, with a shared handle each
     where the frontend is to open them, kept across a change of size until the GPU is done
     with them; the blank frame; and a frame read back.
   - `d3d12_guids.c`: the interfaces' identifiers, so that no library is linked for them.

   - `d3d12_presenter.c`: the renderer behind the seam. Its presenter owns the device and
     shows a black frame for every frame the game shows, read back and put straight into a
     place of the memory shared with the frontend (one copy, the rows closed up on the way;
     pushed when no place is free). Its rasterizer takes every draw and does none; what the
     emulated GPU does to the game's memory by itself it still does, on the CPU: fills and
     copies, its data store, work kept in order with the draws, and occlusion queries, which
     are answered at once with no pixels. What the presenter needs of the core's C++ it is
     given as functions (`gpu_d3d12_host_t`), filled in where the renderer is made
     (`amdgpu/liverpool.cpp`), which also binds the rasterizer to the emulated GPU and the
     memory manager.
   - The **Renderer** core option (Windows): Vulkan, or Direct3D 12, which says of itself
     that it is unfinished and shows a black picture. Chosen, the game runs with the
     emulated GPU's commands processed and nothing drawn. No device for it: Vulkan is used
     and the log says why. `Auto`, the default, goes by the frontend's video driver
     (`libretro/renderer_choice.c`), with driver switching off as well.
   - Frames handed over on the GPU, to a frontend whose video driver is Direct3D 12. With
     the Renderer option on Direct3D 12 the core asks the frontend for a Direct3D 12
     context in place of a Vulkan one (a frontend that can switches driver) and tells the
     emulator which adapter the frontend's device is on (its LUID, where a Vulkan
     frontend's device UUID goes). The presenter makes its device on that adapter and, once
     the game's size is known, the output images as six shared ones that allow
     simultaneous access, and sends a handle to each through the shared memory
     (`GpuImagesMessage::api` says whose they are). The core duplicates the handles and
     opens the images in the frontend's device (`libretro/gpu_frames_d3d12.c`, C89, called
     from `gpu_frames.cpp`); each frame is then drawn into the image the frontend is not
     drawing from and given to the frontend by `set_texture` (`libretro_d3d12.h`): no
     read back, no copy through system memory, no upload. The images rest in the common
     state, which the frontend's device copies from with no transition, so the core
     records and submits nothing on the frontend's queue. A new device of the frontend's
     has the images opened in it again from the handles kept. Whatever cannot be shared
     (another adapter, a Vulkan frontend, the Vulkan renderer fallen back on under a
     Direct3D 12 context, a device that opens none) is said once in the log with its
     reason, and frames go through the shared memory as before.

   **To do:** the frontend's side has not been run (it is Windows', and the build machine's
   vkd3d opens no shared handle). The wait for each frame's GPU work before it is handed
   over: it goes when frames are the game's, the fence being handed over with the image
   (`set_texture_fenced`, version 2 of the interface, which also lets the frontend draw
   from the image with no copy of its own). The overlays.
6. The IR to DXIL. **In the tree, a first part** (`dxil_ir.h`, `dxil_emit.c`): the flat C
   view of a program (blocks, instructions, operands and the structure's nodes, with the IR's
   own numbers; the opcodes as C are generated from `opcodes.inc` and checked against it), and
   the translator for: the structure (blocks, if, loop, break, repeat, return) and phis;
   vectors, which DXIL does not have, as their components, so that making, taking apart and
   shuffling one is no instruction; integer and float arithmetic, bit operations, shifts,
   comparisons, selects, the logical operations, the conversions between 32-bit integers,
   floats and doubles and the bit casts; the float functions DXIL has as one operation (abs,
   saturate, sqrt, reciprocal sqrt, sin, cos, exp2, log2, fract, the four roundings, min,
   max, is-NaN, is-infinite) and integer min and max; discard; and reading and writing the
   stage's attributes for vertex and pixel shaders (parameters, position, targets, the
   vertex's and instance's numbers), from which the signatures are made. The position is in
   register 0, parameter n in n + 1, target n in n, the same in the stage that writes and
   the one that reads. Anything else is refused with the instruction named, so that a shader
   is never half translated. Float arithmetic carries no fast-math flags: it is exact, as
   the SPIR-V is where it is marked no-contraction. **To do**, in this order: filling the
   flat view from a game's program (`recompiler.c`) and running real shaders through it;
   the loop budget; 8, 16 and 64-bit values; the rest of the float and integer operations
   with their NaN and range rules matched to the SPIR-V backend's; the pack and unpack
   operations; the other attributes and stages; then buffers and constants; images and
   samplers; then geometry shaders, tessellation and the rest.

   **Real shaders.** `tools/dxil_ir_text.c` reads the text the core's Dump Shaders option
   writes of a program (`.irprogram.txt`, `.asl.txt`) back into the flat view and translates
   it: a game's whole set of dumped shaders can be run through the translator without the
   game, to see what is refused most and to give the validator real shapes. The text loses
   things (floats to six digits, the type of a value in a phi, most instructions' flags), so
   it is for coverage and not for comparing results. The first count, on one game's 482
   vertex and pixel shaders: 2 translate; 372 are stopped by the barycentric inputs their
   pixel shaders interpolate with by hand, 61 by buffer loads, 40 by reads of constants.

   **Then in the tree:** resources, the first kind. A buffer the program reads (constants a
   word at a time, vectors of up to four) is a raw buffer in the register of its number,
   read with `rawBufferLoad`, one load for a whole vector; its handle is made once in the
   function's first block; the module's resource metadata, the shader's flags and the
   validation data's bindings are written from the one list. And the pixel shader's own
   interpolation: a shader that reads the barycentric weights reads its parameters at each
   of the triangle's vertices (`attributeAtVertex`, the element not interpolated) and the
   weights as `SV_Barycentrics`, which is in no register (signature elements can now be) and
   of which Direct3D has two, so a shader using a third kind of weights is refused. Also
   the fused multiply-add, reciprocal, the three-way minimum, maximum and median with the
   console's NaN rule, the upper half of a product, and the bit-field extracts. The count
   is then 92 of 482, every one of them accepted by Microsoft's validator; 335 of the rest
   stop at image sampling, 35 at a boolean attribute (the front face).

   **Then:** textures sampled. The flat view has a table of the program's images (kind, and
   what its texels are read as); a sampling instruction names an image and a sampler. An
   image is a texture in the register of its place, in space 1 (buffers are in space 0, and
   both are `t` registers), a sampler in `s` of its number. Translated: a sample at the
   filter's own level, with a bias, and at a given level, on 1D, 2D, 3D, cube and layered
   textures of floats, with constant offsets in whole texels (an offset that is not
   constants is dropped, as the SPIR-V backend drops it). The validation data lists
   resources by class (constant buffers, samplers, read, written), whatever order they are
   given in. The count: 274 of 482, all accepted by the validator and all read by
   dxil-spirv; the dump's text does not say what kind an image is, so there each was taken
   for a 2D texture of floats, which counts shapes and not truth. What stops the rest: image
   reads (88), the unpack operations (67), the front face (35), cube face arithmetic (6).
   **Then:** texels read, words unpacked, the front face, cube faces. A read of one texel
   by whole coordinates is `textureLoad`, at a level, or of one sample of a multisampled
   texture; a texture of integers is read as integers and handed on as their bits, as the
   SPIR-V backend does. Reading an image the program also writes is refused (that is another
   class of resource, to do with image writes), and so is a cube. The unpack operations
   (two 16-bit or four 8-bit fields of a word as unsigned or signed integers, as normalized
   floats, as half floats) are shifts, masks and conversions; a half float is
   `legacyF16ToF32`. The front face is `SV_IsFrontFace`, which only the pixel shader has:
   it takes the register after the last one the shader shares with the stage before, so
   the two stages' signatures still meet. The four cube face operations and the three-way
   integer minimum, maximum and median are written out as the SPIR-V backend's fallbacks
   are. The count: 470 of 482, all accepted by the validator and all read by dxil-spirv,
   with the same caution as before about image kinds. What stops the last twelve: the
   render target index as an input (5), 16-bit buffer loads (3), the lane number (2),
   gather (2).
   **Then:** the recompiler fills the flat view. `gcn_flatten_program` (in `program_dump.c`)
   lays a finished program flat, with each image as the texture bound for it, which is what
   the SPIR-V backend's image types already are: a 1D image is a 2D texture one texel high, a
   1D array a 2D array, and a cube a 2D array of its six faces (the console's cube
   arithmetic picks the face in the shader, so no cube is ever sampled as one). The
   program's coordinates are still the console's; the image table says what each image was
   (`lowered`) and the translator turns them into the bound texture's, as the SPIR-V
   backend's `FixImageCoords` does. The first user is the Dump Shaders option: beside the
   text it writes the flat program itself, `<stage>_<hash>.irflat.bin` (`dxil_ir_file.c`:
   the arrays behind a header, read back without a copy and checked so that a damaged file
   is refused, not walked), and `tools/dxil_ir_text.c flat <file>` puts one through the
   translator. With such files the count over a game's shaders is of the real programs:
   exact numbers and real image kinds. The dump at hand was made before this, so it has
   none; the filling code is compiled on both systems but has not run on a game's program
   yet, since nothing on the build machine makes one.
   **Then:** the rest of what a sampler is used for, and sizes. A sample compared
   (`sampleCmp` at the filter's own level, `sampleCmpLevelZero` at a constant level 0; with
   a bias or at another level this level of DXIL has no operation, so those are refused),
   at given rates of change (`sampleGrad`, with its least level), the four texels gathered
   (`textureGather` of floats or integers, the channel from the instruction's flags, the
   offset constant or worked out; `textureGatherCmp`), the level a sample would come from
   (`calculateLOD` twice: kept to the texture's levels, and as worked out), and an image's
   size (`getDimensions`, given back as the console's image has it: a 1D image a width
   alone). Direct3D's samplers that compare are another kind than those that filter, so a
   sampler the program compares with is a second sampler, in the register of its number in
   register space 1; the renderer will make both from the one console sampler. The count:
   472 of 482; the last ten stop at the render target index as an input (5), 16-bit buffer
   loads (3) and the lane number (2).
   **Then:** images the program writes. One is a texture in the registers of what is
   written (`u` of its place in the table, space 1), written with `textureStore` and read
   with `textureLoad` at its one level; integers go in and out as their bits. A sampler
   cannot read one, a write at a level past the first or of a sample is refused. For this
   the module builder has vector types (only to name what such a texture holds: four values
   a texel, which is how a reader of the module knows that loading from it needs the
   device's typed-load feature), and the shader's flags and the container's feature part
   say what the validator works out for itself: that feature where such a texture is read,
   written resources outside pixel and compute shaders, and more than eight of them.
   **Then:** the other widths. A byte, a 16-bit value and a half float are kept in 32 bits
   with nothing above them (a shader that computes in narrower values asks more of a
   device, and nothing here needs it): a byte or a 16-bit value read from a buffer is the
   32-bit word it is in, moved down to it; widening is nothing, narrowing a mask, with its
   sign a pair of shifts; a half float is its bits, converted with `legacyF16ToF32` and
   `legacyF32ToF16`. A 64-bit value read from a buffer is two words, and is made of and
   taken apart into two. A shader has to say of itself that it computes with 64-bit
   integers or with doubles; that was missing (the validator said so on the first shader
   that did), and is now read off the finished code by `dxil_module_computes`, into the
   flags and the feature part both. The count: 475 of 482; the last seven stop at the render
   target index as an input (5) and the lane number (2). Two of the game's shaders also
   showed a mistake in the unpack operations of the step before, corrected here: the forms
   that give integers have to hand them on as a float's bits, as the program has them.
   **Then:** the lanes, and the layer. The console's shaders look at the pixels they are
   run beside (a value as the lane with a given number has it, which is how they take
   differences across the four pixels drawn together): the lane's number is
   `waveGetLaneIndex`, a value from another lane `waveReadLaneAt`, from the first
   `waveReadLaneFirst`, from one of the four `quadReadLaneAt`, and the shader says in its
   flags that it does. Direct3D's lanes are taken for the console's, as the SPIR-V backend
   takes Vulkan's subgroup; neither promises that four pixels drawn together are four
   lanes in a row, which the console's code counts on, so this is as right as the Vulkan
   path and no more. The render target's index as a pixel shader's input is
   `SV_RenderTargetArrayIndex`, in the register after those shared; whether Direct3D gives
   it to a pixel shader when the stage before does not write it is to be seen on Windows.
   With these every one of the dumped game's 482 vertex and pixel shaders translates, is
   accepted by the validator and read by dxil-spirv; the caution about that count stands
   (the text dump's images are taken for 2D textures of floats).
   **Then:** buffers written. A buffer the program stores to anywhere is a raw buffer in
   the registers of what is written (`u` of its number, space 0), and its reads go there
   too; which buffers those are is read off the program. Words and floats are stored with
   `rawBufferStore`, a vector in one store, a 64-bit value as its two words. Stores of
   bytes and 16-bit values were refused at first: a raw buffer is written a 32-bit word at
   a time, so one would be a read and a write that another pixel's could fall between.
   **Then:** the translator meets a game's own programs. With Dump Shaders on, each
   finished vertex and pixel program is also put through the translator there and then, on
   whatever renderer is drawing, and the dump gains `<stage>_<hash>.dxil` (the shader) or
   `<stage>_<hash>.dxil.refused.txt` (one line: the instruction, the attribute or the stage
   that stopped it). So one play with the option on says, for that game, what is left to
   translate, and gives the validator real shaders with real image kinds. Nothing is drawn
   with them. The room a module needs for a program is now worked out in one place
   (`dxil_emit_limits`, `dxil_emit_container_room`), the tool's and the core's the same,
   and a program is checked (`dxil_ir_file_check`) before it is translated, as one read
   from a file is. This path is compiled on both systems and has not run: nothing on the
   build machine makes a game's program.
   **Then:** compute shaders. One has no signatures: which thread it is comes from four
   operations (`threadId`, `groupId`, `threadIdInGroup`, `flattenedThreadIdInGroup`), and
   the size of a group of threads is said in the entry point's properties and in the
   validation data. The flat view carries that size (the file form is version 2 for it),
   filled from the dispatch's runtime info; a size Direct3D does not run (none, or more
   than 1024 threads) is refused. Of the dumped game's 12 compute shaders 6 translate and
   are accepted by the validator; 5 stop at the user data registers (`GetUserData`, which
   need a constant buffer, the next thing to do) and 1 at an atomic add on a buffer. The
   text dump does not say a group's size, so the count takes one thread.
   **Then, in one step:** the user data, the atomic operations, geometry shaders.
   *User data.* The console's user data registers and the constants read through them are
   words of the buffer the recompiler gathers them in (its flat buffer); the flat view says
   which of the program's buffers that is, and `GetUserData` and `ReadConst` are raw loads
   from it. A constant whose address is worked out as the shader runs is refused.
   *Atomics.* A 32-bit word of a written buffer, or a texel of a written image of integers,
   changed in one step and given back as it was: `atomicBinOp` and
   `atomicCompareExchange`. Direct3D has none for floats, and 64-bit ones ask more of a
   device: refused.
   *Geometry shaders.* The inputs are read a vertex at a time (`loadInput` with the
   vertex), the outputs given with `emitStream` and a strip ended with `cutStream`; what
   it is given and gives, the most vertices and how often it runs are in the flat view from
   the draw's runtime info, and go to the entry point's properties and the validation
   data. The console's export stage in front of one is a vertex shader. The render
   target's index, which a geometry shader writes and a pixel shader reads, is in register
   31 in every stage, so the two meet whatever else each has (a pixel shader's was in the
   register after its last, which only it knew). And a vertex or geometry shader that
   writes only some of the position has the rest filled in (0, and 1 for w): Direct3D
   refuses a position not wholly written, and the console's export stages use it as four
   plain numbers.
   The file form of a flat program is version 3 for these. The count over everything the
   game's dump has, 496 shaders of five stages: 493 translate, all accepted by the
   validator and read by dxil-spirv. The three left are compute shaders: two read a
   constant whose place the text dump does not say, one writes the memory compute threads
   share.
   **Then:** what was left of the arithmetic, and compute shaders whose threads work
   together.
   *Shared memory* is a global of the module (an array of 32-bit words in address space 3),
   read, written and changed in one step with LLVM's own instructions, which the module
   writer has for it; its size is in the flat view (in the file form, where a vertex shader
   has its position's changes). 16 bits in it are written by an AND and an OR of the word,
   64 bits as two words. 64-bit atomics are refused.
   *Barriers*: `Barrier` is the threads' and the shared memory's, the two memory barriers
   the resources' as well (alone, outside compute shaders).
   *Narrow stores* to a buffer are an AND and an OR of the word, each in one step, so that
   nothing another thread writes beside it is lost.
   *Lanes*: ballots as 64-bit values, whether any lane, and one lane's value written.
   *Arithmetic*: the packed formats both ways (halves, normalized and whole numbers, 10-11-11
   floats), bit fields put in, bits counted, found and turned round, clamps, powers, floats
   taken apart and put together, a few of doubles (Direct3D has no roundings of them).
   `libretro/tests/dxil_compute_test.c` runs these on vkd3d-proton and holds the results to
   its own. A place the program never gets to ends the function: DXIL has no `unreachable`.
   Of 4,500 made-up compute shaders (every operation of the console's the generator knows)
   all translate and the validator takes them.
   **To do** for images: textures of integers sampled, a compared
   sample with a bias or at a level past the first, writes at other levels.

   The order of steps 5 and 6 is turned round: step 6 is done first, because everything in it
   can be checked on the build machine (the validator, dxil-spirv), and nothing of step 5
   can: no Direct3D 12 runs there, and the distribution's wine does not start in it.
7. The caches and the rasterizer, each piece of shared logic moved down before it is used twice.
   **In the tree, a first part** (`renderer_d3d12/liverpool_to_d3d12.c`, C89, no device):
   the emulated GPU's registers as Direct3D 12 says them, which is what
   `liverpool_to_vk.cpp` is to the Vulkan renderer.
   - The tables: comparisons, stencil operations, blend factors and operations, logic
     operations, address modes, fill and cull modes, topologies, component mappings.
   - The formats: every data and number format pair the Vulkan renderer has a format for,
     as a DXGI format, pair for pair. Five have none in DXGI (8 and 8_8 sRGB, signed
     2_10_10_10, 5_5_5_1) and are said to have none; 4_4_4_4 has its components in another
     order there, which the format's entry gives for a view's mapping to take in. Depth
     formats (16-bit depth with stencil becomes 24-bit: DXGI has no 16-bit one), and for
     each the typeless format its resource is made in and the formats its depth and its
     stencil are sampled through. The typeless family of each colour format, for a surface
     viewed under more than one number format.
   - Whole states, each from the register's own bits: a sampler (`D3D12_SAMPLER_DESC`), one
     target's blend with the Vulkan renderer's three corrections (alpha masked out by the
     shader, min and max of a normalized target against nought or one, the squared output
     of a scaled min or max), the depth and stencil test, the rasterizer's state.
   - What Direct3D 12 has no equal of is said, for the rasterizer to do: no fan, quad list
     or closed line (drawn with their vertices indexed anew: the indices are made here, from
     the game's 8, 16 or 32-bit ones or from none), no rectangle list (a stage added to the
     pipeline, to come), no cull mode for both faces (the draw's triangles are left out), no
     point fill mode (lines), one pair of stencil masks for both faces (the front's), and
     the constant's alpha as a colour factor only on devices that say so (elsewhere the
     blend constant is set to its alpha).
   - The registers' values are taken as numbers under C names; `amdgpu/regs.cpp` holds each
     of the 164 to the emulated GPU's own enumeration at compile time, on every platform.

   **In the tree, a second part** (`d3d12_pipeline.c`, C89): a graphics pipeline.
   - Its key (`d3d12_pipeline_key_t`): plain data, equal keys equal bytes. Beside what the
     Vulkan renderer's key holds it has the depth and stencil test, the rasterizer's state
     and the depth bias, as the registers' own words: Direct3D 12 has them in the pipeline,
     where Vulkan sets them draw by draw. More pipelines for a game than the Vulkan renderer
     makes, which the cache to come has to allow for.
   - Its layout, which is its root signature: each stage's buffers and images in a table
     of that stage's own, in the order the translated shader lists them (`dxil_emit`'s
     registers and spaces), and its samplers in another; stages with nothing are denied
     access. The layout kept with the pipeline is each resource's place in its table, which
     is all a draw reads. Tables with fixed registers, not one heap indexed by the shader:
     that needs the translator to index, and is a later step.
   - Its state (`D3D12_GRAPHICS_PIPELINE_STATE_DESC`) from the key and the shaders: the
     input layout from the vertex shader's own inputs (what it does not read is left out;
     what it reads and the key has not is refused), blend per target or one logic
     operation, the tests and the rasterizer through `liverpool_to_d3d12.c`, and what a
     draw has to know beside (`d3d12_pipeline_info_t`: its topology, its indices to be made
     anew, both faces culled, the constant's alpha wanted).
   - `d3d12_pipeline_create`: all of it, the root signature serialized by the system's
     own function (loaded with the device's library, not linked).

   - Compute pipelines (`d3d12_pipeline_create_compute`): one shader, its resources laid
     out as a graphics stage's are and seen by every stage.
   - What the driver made of a pipeline's shaders is taken from it
     (`d3d12_pipeline_driver_blob`) and given back when the pipeline is made again: the
     driver then compiles nothing. A blob it no longer takes is left aside and the pipeline
     made without.

   **In the tree, a third part** (`d3d12_pipeline_cache.c`, C89, no device): the table of
   pipelines, and the record one is kept in.
   - The table is the drawing thread's alone, as the Vulkan renderer's are: a draw finds
     its pipeline by its key, or adds it as one being made; the compiler thread makes it
     and never touches the table; what it made is filed by the drawing thread. Nothing is
     locked. An entry never moves. Graphics pipelines by their whole key, compute
     pipelines by their shader's hash.
   - Memory: the table's index is made once for every entry there can be (32768); entries
     are made 256 at a time, a block allocated when a pipeline is added that there is no
     room for, never when one is looked up.
   - The record (`d3d12_pipeline_record_*`): a pipeline's key and the driver's blob, to go
     in the cache's one file (`blob_pack.h`, through `cache_storage.cpp`) one record a
     pipeline. Read where it lies in the file's mapping, key and blob lent, nothing
     copied. It names the adapter and driver the blob is good for: on another the key is
     still read, so the pipeline is made ahead all the same, and the blob left aside.

   **In the tree, a fourth part** (C89): what a draw's data and descriptors are put in.
   - `d3d12_ring.c`: room handed out in a circle, numbers only. A piece is free when no
     batch the GPU is not done with was given any of it; the caller says how far the GPU
     has got and is told to submit its batch, or which mark a piece is free at.
   - `d3d12_stream_buffer.c`: the upload buffer, made and mapped once, written straight
     into (vertices, indices and constants that are not read from where the game has them;
     texture uploads). The GPU's fence is asked, not waited on; the one wait is when the
     circle comes round to what the GPU still reads, which its size is to keep from
     happening.
   - `d3d12_descriptors.c`: the heap shaders read buffers and images from, a draw's tables
     taken from it in a circle the same way; sampler tables, each set of samplers a stage
     uses written into the sampler heap once and found again by what it holds (Direct3D 12
     lets shaders read 2048 sampler descriptors, no more); and descriptors only the CPU
     names (target and depth views, views kept for copying), taken and given back.
   All made once at full size: nothing is allocated as draws are made.

   **In the tree, a fifth part** (`d3d12_image.c`, C89): an image, what the texture cache
   keeps for each of the game's textures and targets.
   - Its resource, from a description of its own (size, levels, layers or depth, samples,
     DXGI format, what it is used for). A depth image's resource is typeless, so that its
     depth can be sampled as well as tested against; so is one viewed under more than one
     number format.
   - Its state, and the transition recorded when it is needed in another. One state for
     the whole image for now; levels and layers each in their own is to come with draws
     that read one level while writing another.
   - Texels in, with one copy: an upload is begun (room in the upload buffer, laid out as
     the device wants that level's rows), the caller writes or decodes the level straight
     into it, and the upload is ended (the GPU's copy into the image recorded). Texels out
     for the game to read back, into a buffer.
   - Its views: sampled (with the component mapping), drawn into, depth (also read-only,
     for depth sampled while it is tested against), written by shaders; 1D, 2D, arrays,
     cubes and volumes, and multisampled ones.

   **Run on a Direct3D 12 that takes DXIL** (`tools/d3d12_wine_rig.sh`): the renderer's
   tests and the check program, built as Windows programs and run on vkd3d-proton under
   wine, over the software Vulkan driver. There:
   - `dxil_d3d12_check.exe` passes: the renderer's own two shaders are taken, the pipeline
     is made (also from a key, and again from the driver's blob), the triangle is drawn and
     every pixel read back is the shader's colour;
   - `d3d12_draw_test` passes: a pixel shader translated from a program of the IR reads two
     buffers through the table the pipeline's layout describes, out of the upload buffer,
     and every pixel drawn is what the buffers hold;
   - the Windows branches of the device, the upload buffer, the descriptors, the images, the
     pipelines and the presenter run (the libraries loaded and not linked, the system's
     root signature serializer).
   - `dxil_d3d12_corpus.exe` makes a pipeline of every translated shader it is given, each
     with the root signature the renderer lays out for its resources and, a vertex shader,
     the input layout of what it reads; a shader is given the least company that makes a
     pipeline of it (a pixel shader that reads nothing; a vertex shader made to write what
     a pixel shader reads). `tools/dxil_ir_text.c` writes beside each container what the
     translator said of the shader, which is what the tool reads. Of the Code Vein dump's
     493 translated shaders, all 116 that the software driver can take make their pipeline:
     every one of the 94 vertex shaders, the 9 compute shaders, the geometry shader and its
     export stage, and 11 pixel shaders. The other 377 pixel shaders take the barycentric
     weights (the console's shaders interpolate for themselves), which that driver has not,
     so no pipeline of them can be made there; they are counted and not tried. The suite
     gives the tool the shaders its own translator tests made.
   It also settled a question the translator had left open: a pixel shader that reads the
   target's layer (`SV_RenderTargetArrayIndex`) is refused unless the stage before it
   writes the layer. So when pipelines are made of a game's own pairs, a pixel shader that
   reads the layer needs the vertex or geometry shader in front of it to write one (nought,
   when the game's writes none): to do with the pipeline cache.
   It found one fault: the device was asked for at feature level 12, which this driver has
   not; nothing the renderer uses is of that level, and it is now asked for at the least
   level Direct3D 12 has, with shader model 6.2 as the real requirement.
   Not shown there: pixel shaders that take the barycentric weights, which is most of a
   game's (a GPU's driver has them; on a device that has not, the renderer is to ask the
   recompiler for shaders without, as the Vulkan renderer does); images shared between two
   devices (the software driver has no memory
   another device opens, so the hand-over to the frontend is still unrun), and anything a
   real GPU's driver does differently.

   **In the tree, a sixth part: what a draw sets beside its pipeline.**
   - The viewports and scissors a draw has are worked out from the registers in one place,
     `amdgpu/viewports.c` (C89), which the Vulkan renderer now calls where it had the
     arithmetic itself: the innermost of the three scissors and the window offset, each
     viewport's own scissor, the depth range by clip space, the whole hardware window when
     clipping is off, the resolution scale. Its test has the cases by hand.
   - `d3d12_draw_state.c` puts the result as Direct3D 12 has it and keeps what the command
     list was last given (viewports, scissors, blend factor, stencil reference, topology),
     so that a draw gives the list only what is other than the draw before had. A game's
     usual viewport has its top at the top; Vulkan is given that as a height below nought,
     Direct3D 12 as it is. A viewport the other way up (and the hardware-window one of a
     draw with clipping off) Direct3D 12 has none for: the state says which those are,
     and the vertex stage will have to turn y round for them. **Not done:** that turn in
     the translator, and the depth bounds.
   - Vertex inputs from the fetch shader's attributes, the same file: the pipeline key's
     inputs (attribute n is `TEXCOORD<n>` in slot n, as the Vulkan renderer's), the
     stretches of the game's memory the attributes' buffers cover with those that touch
     made one (so that a vertex buffer read by five attributes is put before the GPU once),
     and the views to bind.
   The draw test on the rig now draws through a viewport that comes from registers, into
   the middle of its target, and checks every pixel inside and outside it.
   And `d3d12_vertex_draw_test` draws from vertex buffers there: a vertex and a pixel
   shader translated from programs of the IR, three attributes as a fetch shader names
   them (a position and a colour in one buffer, an offset an instance in another), the
   key's inputs, the stretches and the views from `d3d12_draw_state.c`, the memory copied
   into the upload buffer once a stretch, two instances drawn and every pixel compared.

   **Decided, for what comes next** (three ways were weighed, each read against the code):
   - *The shader front is shared through a seam in the class that has it.* Finding a
     game's shaders, telling permutations apart, the snapshot of what a shader reads and
     the compiler thread's jobs stay in `PipelineCache`, once. What is Vulkan's in it goes
     behind three things, in this order, each a patch that leaves the Vulkan renderer
     doing exactly what it does: the module becomes a handle the front does not look
     into; what the front asks the device (geometry and tessellation stages, mixed sample
     counts, the sample grid, depth clip control) becomes a struct filled once; making
     and freeing a module, then making a pipeline, become calls the renderer in use
     supplies. The Direct3D 12 renderer's are the translator and `d3d12_pipeline.c`.
     A second front for Direct3D 12 was the other way: no risk to Vulkan at all, but the
     rules for permutations, the resource walkers and tessellation, which took long to
     get right, would then be kept twice.
   - *Buffers are the Direct3D 12 renderer's own.* The buffer cache's arenas, staging and
     copies are Vulkan in every line; what is not (the tracker of what the game wrote, the
     region manager, the write snapshots) is used as it is. First every draw's vertex,
     index and constant data is copied into the upload buffer as the draw is recorded;
     then a cache of arenas over the same tracker, so that what the game has not written
     is not copied again.
   - *Textures are decided when geometry draws.* Targets come first, made from the
     registers.

   **In the tree, the seam's first part.** `ShaderFrontDevice` (`vk_pipeline_cache.h`) is
   what of the shader front is the renderer's: the device's answers to what the front asks
   while a game draws (geometry and tessellation stages, mixed sample counts, the sample
   grid, depth clip control, whether vertex formats are set with the draw), taken once
   when the cache is made, and the two calls that make a module of a shader's binary and
   let go of one. The front names a module only as a `ShaderModuleHandle`. The Vulkan
   renderer fills the struct with the answers it gave and the calls it made, so it does
   what it did. Still the Vulkan renderer's in that class: the binary itself (SPIR-V; the
   Direct3D 12 renderer's is the translator's container), the pipelines, the driver's
   cache, and the constructor's device.

   **In the tree, the seam's second part: a front without a Vulkan device.** The cache has
   a second constructor, taking a `ShaderFrontDevice` and a profile: it starts the tables
   and the compiler thread and nothing of Vulkan's (no warm-up from the cache's file, no
   driver's cache, no descriptor heap). `module_from_program` in the struct is the whole
   of making a module for a renderer whose binary is not SPIR-V; with it set the front
   emits no SPIR-V. It keeps that renderer's shaders if it is told how (`pack_module`), in
   a file of the cache other than the Vulkan renderer's. Such a renderer asks for a draw's stages with
   `RefreshStages` and reads what it left (`StageInfo`, `StageModule`, `StageHash`,
   `StageRuntimeInfo`, `FetchShader`). The Vulkan device and scheduler are pointers in
   the class now, null in a front alone; the Vulkan constructor does what it did, in the
   order it did it.

   `d3d12_shader.c` is what such a module is for this renderer: the container and what the
   translator said of the shader (resources, inputs, outputs), copied into one block where
   the shader is translated. The vertex buffer draw test makes its pipeline from two of
   them after writing over the translator's own memory.

   **In the tree, a draw made whole.** `d3d12_draws.c` takes a description of a draw in plain
   C (`d3d12_draw_t`: the pipeline key's registers, each stage's shader and the memory its
   buffers are in, the attributes, the targets' places, the viewports, the indices) and does
   all of it. Its targets are found by the game's address or made; what is not drawn into for
   600 frames is let go. Its pipeline is found, or asked of a thread of its own
   (`d3d12_pipeline_maker.c`) and the draw left out until it is there. Its vertices, indices
   and constants are copied into the upload buffer, of the vertices only those its indices
   reach. When a batch has filled a ring it is given to the GPU and the draw begun again.
   The drawing thread has a view of the device of its own (`d3d12_device_share`): the same
   queue, a fence of its own. `d3d12_draws_show` lays a target over another of a format to
   show. The test (`d3d12_draws_test.c`, drawn on the wine rig) describes draws and compares
   every pixel.

   What cannot be drawn is left out and counted by reason. Two targets of different sizes or formats at one address are two images with nothing shared.

   **In the tree, a game's draws described.** The front is made for this renderer when its
   device is (`D3D12DrawsStart`, `liverpool.cpp`): its modules are the translated program as
   `d3d12_shader.c` keeps it, its profile what the device says it has. At each draw
   (`D3D12DescribeDraw`) the front is asked for the stages, and the description is filled in
   from the registers with the arithmetic the Vulkan renderer has (`Regs::DescribeViewports`,
   the pipeline key's targets and blending). The core's C++ is reached through the functions
   in `gpu_d3d12_host_t`, as the rest is. The game's memory is read through its page table,
   so an address with nothing behind it reads as nought. With shaders waited for, a draw
   waits for its shaders and its pipeline; else it is left out until they are made.

   A target the console clears by its tile metadata (HTILE, CMASK) is cleared at the next draw
   into it: when the GPU fills that memory, or a dispatch does that only fills
   (`D3D12DescribeFill`, the Vulkan renderer's rule). No other dispatch is done.

   The picture shown is what was drawn into the buffer the game shows: copied into an image
   of the frame's own on the drawing thread, and from there into the frontend's on the
   presenting one. The presenter's test draws, clears and shows through all of it on the wine
   rig, with a stand-in for the description; the C++ that makes the description is built and
   has not been run.

   **In the tree, what Direct3D has not.** A rectangle is drawn from its three vertices by a
   geometry shader (`dxil_rect.c`) made with the pipeline, on the thread that makes it: the
   corner is found among the three and the fourth vertex worked out across from it, as the
   Vulkan renderer's tessellation stage does. The same shader, handing its triangle on,
   stands in where a pixel shader reads a parameter the vertex shader does not write, of which
   Direct3D makes no pipeline. The position is changed as the vertex shader writes it
   (`DXIL_IR_POSITION_*`): pixels to clip space with clipping off, depth from -w to w, y
   turned over for a viewport that has it running down. Which are made is part of the
   shader's permutation (`gcn_hw_vertex_info_t`), so a shader that needs none has nothing
   added. A point's size is not written: Direct3D's points are a pixel.

   **In the tree, textures that were drawn into.** A texture is known by its address
   (`d3d12_draw_image_t`): when a target was drawn there, the target is what is sampled, its
   depth or its stencil when that is the address given. Of several at one address it is one
   of the texture's size, and of those the last drawn into. A target cleared by its metadata
   and not drawn into since is cleared before it is read. A depth target that is only tested
   against can be sampled by the same draw (a second, read-only view of it). The eight-bit
   colour formats and `R32` can be read under another number format of their family; others
   are read as they were drawn. The samplers are the game's, with their border colours.

   Reads as nought: a target the draw itself writes, and of one that was drawn into more than
   the first slice of an array or a cube.

   **In the tree, textures of the game's memory** (`d3d12_textures.c`, C89). Where nothing was
   drawn, or a target of another size not drawn into for two frames, the texture is what the
   memory there holds. It is known by its descriptor's words; the core's C++ says what image
   they describe, laid out as `VideoCore::ImageInfo` has it. Its levels, layers or slices are
   untiled by the CPU (`amdgpu/detile.c`, the addressing of `host_spirv.c`; the test compares
   the two over random tilings) from the backing memory straight into the upload buffer, which
   the GPU copies from: nothing is put together in between. Where that takes more than the
   upload buffer has, it goes on in the next batch.

   The pages a texture lies in are watched from before it is read. A write to one stops the
   game's thread once: the page is let go of, the write told through a lock-free ring, and the
   thread goes on. The drawing thread looks in the ring before each draw; a texture written is
   read again when it is next drawn with, and its other pages are let go of at once, so that a
   game that writes all of it is not stopped at each. A page at either end can be shared: a
   write there that is not in the texture has the few bytes it has in that page compared with
   what they were. The images are kept while the memory is under half of what the system leaves
   the program (`QueryVideoMemoryInfo`), the ones not drawn with for longest let go first.

   Not read: images of more than one sample, and formats Direct3D 12 has no equal of.

   **In the tree, more samples than one.** The console's own passes over its targets are asked
   for as draws. They are described as what they are (`D3D12_DRAW_PASS_*`), take none of the
   game's shaders, and are done as Direct3D does them best: a resolve with `ResolveSubresource`,
   or the first sample where the target holds whole numbers, which have no mean; a clear by
   metadata written into the target; depth with its stencil copied from one target to another;
   one sample of depth or stencil put into a colour target. Those of them that take a shader
   have it from `d3d12_passes.c` (C89, made at the start as DXIL) and are draws like the game's
   from there on, their pipelines made ahead and kept with the others. A colour target of
   several samples that something reads as if it had one (a texture, the picture shown) is
   resolved into an image beside it when it is, and again only after more was drawn. A game is
   given the most samples the device has that are no more than it asks for. Not taken over: the
   places a game sets for its samples, and its sample mask.

   **In the tree, dispatches, and what shaders write.** A dispatch is described
   (`d3d12_dispatch_t`) and made as a draw is, of the same tables; its size can be what a
   shader wrote. It waits for its pipeline, as what it makes is often made once.

   *Buffers* (`d3d12_buffers.c`, C89). What a shader writes gets a buffer of the GPU's own the
   first time, a page's multiple; stretches that overlap become one. From then on whatever
   reads any of it reads that: shaders, vertices, indices, a dispatch's size, the emulated
   GPU's copies. Beside each is what the game's memory held when last looked at. A page the
   game writes (they are watched, as textures' are) is compared with that, and only the words
   that changed go to the GPU, so what shaders wrote beside them stays. A value written over
   with the one the game had there before is not seen; the emulated GPU's own fills, which is
   how games mostly do that, are made on the GPU as well. The global data store is such a
   buffer too. A draw that reads and writes one buffer reads a copy of it.

   *Images.* One of a single picture is a target (made so that shaders can write it, the first
   time they do), so it can be drawn into and sampled as before. One with levels, layers or
   depth is a texture; a level can be made from the one before in one dispatch. Neither is
   written through the sRGB curve.

   Not done: a buffer written from an address that is not a multiple of 16 is not written; of a
   texture with levels whose first was drawn into, only that one is sampled.

   **In the tree, indirect draws.** The game's arguments are laid out as Direct3D's own. Where
   the CPU wrote them, one draw is made as if it never was indirect, so only the vertices it
   reads are sent, and several are read by the GPU in one go. Where a shader wrote them, or how
   many there are, the GPU reads them where they are. Which vertices those will want is not
   known here, so the vertices' and indices' memory is given buffers of the GPU's own, sent once
   and then only where the game changes it.

   A vertex's and an instance's number count from the draw's own first on Direct3D 12, and
   before shader model 6.8 a shader cannot ask what that is. A shader that needs it is given a
   small buffer (`BufferType::DrawStart`), which is the draw's own arguments; its draws are then
   made one by one.

   **In the tree, draws made anew by the GPU** (`d3d12_remake.c`, C89), where the CPU does not
   know what it would have to make anew. A shader makes the arguments: of quads, fans and closed
   lines the counts are those of the indices Direct3D 12 is given for them, those of a draw past
   the number a shader wrote say no instances (several draws made one by one), and those further
   apart than they are long come to lie end to end. Another makes the indices, of the game's or
   of none, where a shader wrote the arguments or the indices themselves; the offset of the
   vertex' number is added there too. Quads without indices all have the same ones, made once (6 MB, the
   first time there is such a draw). All goes into the scratch buffer and is made for all of a
   draw at once. Limits: 4096 draws of one, 3 million indices, and without indices a million
   vertices of quads and 65536 of fans and lines; past those a draw is left out, or cut there.
   The compute shaders of the renderer's own are put together by `d3d12_kernel.c`.

   **In the tree, textures of memory a shader wrote** (`d3d12_untile.c`, C89). Such a texture is
   filled by the GPU, from the buffer. The shader does not work out where the console has a
   tile: the CPU writes it a table of that (`detile_table_pieces`), a word for each 256 bytes
   or so, from the same code its own untiler uses, and the shader looks each texel up and
   writes rows, which are copied into the image. It is done again only when a shader wrote the
   texture's pages since; and where a target was drawn at the address, whichever is later is
   what is sampled. A level of more than 32 MiB is read as the CPU has it.

   **In the tree, readbacks** (`d3d12_landing.c`, C89), where the GPU Readbacks option asks for
   them. A page shaders write is marked, and the game's threads are stopped where they write
   to it, and with Precise where they read it. The page is then copied out with the 64 KiB
   around it, and the words the GPU changed are written to the game's memory, no others, so
   what the game wrote beside them stays. Places the game has come for before are copied out
   with every batch that writes them, and land when the GPU is done, so the game mostly finds
   them there; if it comes too soon it waits for that batch, not for all that is recorded. The
   global data store is read back when the emulated GPU reads it, whatever the option says.
   Images are not brought back so.

   **In the tree, one picture under two formats.** Games draw into one piece of memory as more
   than one thing. Two number formats of the same texels (RGBA8 through the sRGB curve and as it
   is stored, 32 bits as a fraction or whole) are one image, looked at both ways, with nothing
   copied. Any other two formats of as many bits, of which one can be depth, are two images, and
   what was drawn last is copied into the other on the GPU before that is drawn into or read
   (`d3d12_draws_target_from_twin`, `d3d12_planes.c`): only when something was drawn between, and
   not when it is cleared first. What a shader wrote there as an image goes the same way. Depth
   also has what the game's memory has under it, as colour does, at first and after the game or
   a shader wrote it. Layers are matched by where
   memory has them, as depth's are numbered and colour's are not, and copied one by one; when the
   scratch buffer is full the draw is tried again in the next batch and goes on from there
   (`resume_layer`). Colour and depth of as many samples a pixel are copied as they are. A colour
   of one sample with the bits of several becomes depth of those (`d3d12_draws_spread`): its rows
   are copied into the scratch buffer, a band at a time, and a pixel shader run for each sample
   takes its bits from there. Left out: that the other way, two sizes, the stencil,
   and from memory depth of 16 bits beside a stencil; depth that is drawn smaller is not read
   from memory. With a hierarchical depth buffer it starts cleared, as before.

   **In the tree, results the game reads** (`d3d12_results.c`, C89), by the Vulkan renderer's
   rules. A target of 64 texels at most that was not drawn into for 60 frames is a result the
   game computes and reads with the CPU (Unreal Engine's sky light is one), and is brought back
   whatever the options say. With Readback Linear Images so is all that is in rows in memory or
   at most 8 wide, each time it is drawn into or written by a shader. It is copied out when the
   game is about to be told that the GPU is done, the drawing thread waits for that, and each
   texel goes where memory has it, in rows or in tiles, past the pages' watch: it is not taken
   for a write of the game's. What the game wrote there after the draw stays. Not brought back:
   what is drawn smaller, depth, samples, layers, blocks, and textures with levels or layers
   that shaders write.

   **In the tree, the warm-up** (`d3d12_kept.c`, C89). The pipelines of the runs before are made
   as the game starts, from what the driver had made of them, so that a draw finds its pipeline
   there. The front keeps this renderer's shaders as it keeps the Vulkan renderer's: a shader is
   packed (`d3d12_shader_pack`: no pointers, the same bytes for the same shader) and checked
   against a new translation the first time a draw uses it. They and the pipelines' records are
   in a file of their own (`blobs_d3d12.pack`), so either renderer's cache outlives a session
   with the other. The thread that makes a pipeline writes its record, but not for one the
   driver took back whole.

   **In the tree, what stands still** (`d3d12_still.c`, C89), in place of arenas over the page
   tracker. A stretch of memory that draws read in four frames, nearly in a row, is given a place
   in one buffer of the GPU's own (a sixteenth of the memory there is, 64 to 512 MiB, made once),
   its pages are watched, and draws read it there with nothing copied until the game writes it.
   What was written is left alone for eight frames, twice as long each time, so that what
   changes with every frame is not watched for long. The vertices its indices name are kept with
   it. The copies are recorded in a list that runs before the batch
   (`d3d12_commands_before`): no pass is broken into, and the buffer needs no barrier among the
   draws. A place changes hands when it was not read for eight frames and the GPU is done with
   it; where there is none the draw copies as before. Nothing waits. At most 128 copies and
   16 MiB a frame. By exact stretch, so two draws that read parts of one buffer have a place
   each.

   **In the tree, textures read before the batch.** What a texture is read with (copies, its
   change of state) is recorded in the list that runs before the batch, as long as no draw of
   the batch has used it yet, which is nearly always: a pass is not broken into when a texture
   comes in. The game's own tiled textures are put in rows by the GPU there, by the same
   shaders as the ones shaders wrote (`d3d12_untile.c`): the CPU copies the texture as it is
   and writes the table of its tiles. Those under 32 KiB or over 24 MiB (a layer, of one with several), and those that come
   when the two buffers for it (32 MiB each) are in use, the CPU untiles as before: neither
   waits for the other.

   **In the tree, geometry shaders and what else stages hand on.** The front gives the console's
   geometry shaders to the pipeline as a stage of their own, the export stage before it being the
   vertex shader. Direct3D makes a pipeline only where each stage's inputs are among the outputs
   of the one before. So a geometry shader's permutation has in it (`gcn_runtime_meet`) the
   parameters it reads that are not written before it, which are 0, and those the pixel shader
   reads that it does not write, which it gives as 0; only those that change its code count, so
   it has few permutations more. It is the last before the rasterizer, and has the position's
   changes. What had the translator refuse a shader before is there: depth, stencil value (where
   the device takes one from a shader) and samples given by a pixel shader; the sample's number,
   the samples covered, whether a pixel is only a helper, and the weights divided by w read by
   one; clip and cull distances, the layer and the viewport given by a vertex or geometry shader.
   The distances are packed into registers 29 and 30, whatever their numbers, as Direct3D has two
   registers for both kinds; layer and viewport share register 31. The shader that stands in for
   rectangles and parameters that are missing hands all of these on, and there is one for lines
   and points. Of the weights at the pixel, its centroid and its sample Direct3D has a shader
   read one of each kind: the first stands for the others. A texture of whole numbers cannot be
   sampled in Direct3D: the texel is read. The tests before the shader (`pixel_ways`) are as the
   SPIR-V backend has them. A register no code sets is 0.

   **In the tree, tessellation.** The console runs a hull shader once for each control point it
   gives on, and any run may also say what is for the whole patch, from the points the others
   gave. Direct3D has two functions: one for each point, and one for the patch, which alone can
   read them all. The program is translated twice into one module (`dxil_hull.c` says what each
   function takes, `emit_patch_function` writes the second). An instruction is taken by a
   function if what that is for depends on it, with the branches and loops around it; what
   neither needs, the barriers and the addresses in the console's memory among them, is not
   written. Which runs write for the patch is found by going through the program once for each
   with the point's number known: nearly always the first alone does, and its number is then a
   constant; where several do, they are run one after another in a loop, the last to write being
   the one that counts. Refused: a point that depends on the others' (Direct3D has no such
   function), a hull shader that reads the patch's numbers back, and atomics in one.
   Every parameter of a control point has a value: the vertex shader before a hull shader and
   the hull shader itself give 0 for what the size of a point says there is and they do not
   write, so each finds what it reads without its neighbour being part of its permutation. A
   parameter whose number is worked out as the shader runs is a row of one element that has them
   all. The levels are the patch signature's (PSG1) first rows, then the fours of numbers for the
   domain shader. What is divided, how and into what is said by the hull shader in Direct3D and
   by the domain shader in Vulkan: the front puts it in the first one's permutation here
   (`stages_meet`), with the number of points, the parameters the pixel shader reads and the
   fours the hull shader has not in the second one's. The domain shader's output is the position
   as the vertex shader's otherwise is, changes and all. Powers of two are divided as whole
   numbers, as the Vulkan renderer does.

   **In the tree, the memory under targets.** A colour target is over memory the game has, and
   starts as what is there, as the Vulkan renderer's do; so does a single picture that a shader
   writes, of which it may write a part. How the memory has it is asked of the core's C++ once
   (`describe_target`, `d3d12_texture_desc_t` as for a texture), its pages are watched, and it is
   read by the texture cache's own code, or untiled by the GPU where a shader wrote it as a
   buffer (`d3d12_draws_target_refresh`). That is done again when the game writes there, or a
   shader writes a buffer that begins there: before the target is drawn into, written, sampled
   by a texture of its size, or shown. A buffer that begins elsewhere and only reaches over it is
   not taken for that, as games bind a whole heap to write a little of it. Where shaders wrote a
   texture with levels there last, its first level is what the target starts as.
   A target with its tiles described elsewhere starts cleared, as before. One of
   several layers has each of them from there; it can begin at any (`first_layer`: the tiles of
   each layer lie in an order of its own). What was drawn into a layer as another target is newer
   than what memory had, and copied over it (`carry_content`), and where a shader wrote a buffer
   only the layers it reaches are read again. Not read: more samples
   than one, and formats that have their components elsewhere in
   memory (`4_4_4_4`).

   **In the tree, textures drawn into a part at a time** (`d3d12_layers.c`, C89): a shadow
   map's cascades, a cube's faces, a picture made smaller level by level. Each level of each
   layer a game draws into is a target of its own. When the whole is sampled, it is worked out
   from the texture's layout which targets are parts of it, once for as long as the targets stay
   the same, and what was drawn since the last time is copied on the GPU into the texture's
   image, which has the parts that were not drawn from memory (it is not read where all of them
   were). Where only one part is looked at, that target itself is sampled and nothing is copied.
   Which level a shader wrote is remembered, so that a first level that was drawn and the others
   made of it by dispatches are both there. Levels nothing was made of are left out of the view.
   Where the last shader before the rasterizer says which layer it draws into, all the layers the
   view has are one target, an array of the same number for each target of the draw; else the
   first is drawn into alone, as on the console. The same memory drawn into both ways is two
   targets: what is newer in the other is copied across, by layer, before one is drawn into, and
   a texture that begins at any of the layers finds it. An array starts as nought, not as what
   memory has.
   Depth that has a stencil beside it is one of two planes of its image, and is sampled as a
   texture of depth, or of stencil, alone: each is copied by way of a buffer
   (`d3d12_planes.c`, C89), and depth of 16 bits, which is of 24 there, is made 16 again by a
   shader in between. A part of more samples than one is copied as their mean.
   What has several layers is not made smaller with the frame for an upscaler, as with Vulkan.
   Not done: the console's own passes over more than the first layer; a texture with levels
   whose first is drawn smaller (that level alone is seen then); a plane of more than 32 MiB; and
   a part past the first layer that the game writes again after it was drawn.

   *The picture shown* where nothing was drawn is made of the memory too (`describe_shown`): a
   game's own picture, from the CPU or a shader's buffer. The formats with blue first are shown
   with red and blue changed over, for targets are drawn as memory has them.

   **In the tree, occlusion queries** (`d3d12_counting.c`, C89). Which draws lie in which of the
   game's queries is kept by `amdgpu/occlusion_book.h`, which the Vulkan renderer has too; each
   such draw is counted by a query of the GPU's, and a batch's counts are copied out with it. A
   game waits for the last frame's results, and may give the GPU nothing until it has them, so
   the next batch is too late to write them: a thread that sleeps on the fence's event does it
   when the batch is done. A query in which a draw was left out says that much was seen.

8. The host passes in DXIL.

## What can be checked where

On the build machine (Linux, no GPU): the bitcode by LLVM's own disassembler (`llvm-dis` gives
back the functions, instructions and metadata that were built), the container's layout byte for
byte, the digest's rounds against MD5. The signature and validation parts are checked against
their layout as the published headers give it, read by hand: nothing on the build machine
makes those parts to compare with. A current LLVM refuses DXIL's data layout (`i8` aligned to
32 bits), so the copies it is given have that one entry changed; the module the core writes has
DXIL's.

Also there, where it is installed (`dxil-spirv` on the path, or named by `DXIL_SPIRV`): the
whole container through a second implementation. dxil-spirv is the DXIL reader of vkd3d-proton,
which is what runs Direct3D 12 games on Linux; it reads the container's parts, the signatures,
the metadata and the code, and gives SPIR-V, which it validates. The suite has it turn each
shader into GLSL and looks for what the shader was written to do. It is built from its source
(github.com/HansKristian-Work/dxil-spirv, CMake); the build machines do without it and skip the
step. It does not check the digest or the validation data. When the IR is translated (step 6),
its SPIR-V is also what a game's shader as DXIL can be drawn with on lavapipe, beside the same
shader from the SPIR-V backend.

And where vkd3d's headers and libraries are (Ubuntu's `libvkd3d-dev`): the renderer's own
Direct3D 12 code, run. vkd3d makes Direct3D 12 of Vulkan as a plain library, so
`d3d12_device_test` makes a device over the software Vulkan driver, draws frames into the
output images and reads them back, changes their size under work, and submits more batches
than there is memory for, under the address and thread sanitizers. `d3d12_presenter_test`
runs the renderer through the seam's tables with a stand-in for the core: frames presented
and looked at where the frontend gets them, the picture following the game's size, and the
emulated GPU's own writes done by the rasterizer that draws nothing; `liverpool_to_d3d12_test`
walks every table and builds each state from register words made bit by bit (it needs the
headers alone, and is also compiled against Windows' own); `d3d12_pipeline_test` lays out
two stages' resources, has vkd3d make the root signature, and reads the state a key comes
to (no pipeline is made there: vkd3d takes no DXIL; the Windows check program makes one
from a key with the renderer's own two shaders, and again from the driver's blob, and
`d3d12_draw_test` draws with a translated one: both on the wine rig);
`d3d12_pipeline_cache_test` fills the table to its last entry and reads records back whole,
cut short, and on another adapter; `d3d12_ring_test` hands out a circle 200000 times at
random against a record of who holds every unit of it; `d3d12_resources_test` writes into
the upload buffer, has the GPU copy it and reads it back, round the buffer's end eleven
times, and takes tables and sampler tables from real heaps; `d3d12_image_test` uploads
levels and layers, clears a level and a depth image through views, copies all of it out
and compares, and makes views of every shape; and the emulator's side
of the hand-over (images made when the game's size is known, handles sent once, frames drawn
into the image said and published with no copy, read back again when the other side gives
up, each reason not to share said once). The distribution's vkd3d is old: it has no shared
handles and takes no DXIL, so there the shared images are plain ones with numbers for
handles, and the frontend's side of the hand-over and every pipeline are still for Windows
to show.

And where `DXIL_VALIDATOR` names its library: Microsoft's own validator, `libdxil.so` built
from github.com/microsoft/DirectXShaderCompiler (the `dxildll` target; about 600 files, no
compiler front end). `tools/dxil_validate.c` loads it and gives it each shader. The validator
checks the module against DXIL's rules, makes every part of the container again from the
module and compares it with the one in the container byte for byte, and signs what it accepts:
the suite fails unless each shader is accepted and already carries the validator's digest.
This is the check that found the first parts wrong (written to validator 1.2's name but in
1.7's form, the never-written mask, the dependency table against a module that stated none).
Every new kind of shader goes through it before it is called written.

Not there: the Direct3D 12 runtime itself making a pipeline, whether two stages link, what a
vendor's DXIL compiler makes of the code. Those take Windows and step 3's program.

## What Windows does not forgive

vkd3d takes many calls the system's Direct3D 12 does not: there, a view that is not as it has to be,
or a list given to the queue that could not be closed, loses the device, and each call after that
fails. So:

- The tests on the wine rig go by way of `libretro/tests/d3d12_strict.c`, included before all else
  into each of the renderer's files. It knows the rules for resources, views, samplers, copies,
  targets and tables, follows each part of each resource through its states in the order the queue
  is given the lists, and says when something is let go of or written over that the GPU may be
  using. One word from it fails the rig.
- `d3d12_commands_submit` leaves out a list that could not be closed. `d3d12_draws.c` then gives each
  draw a batch of its own for two frames, so that the one refused is found, named in the log and all
  that is lost; a pipeline whose draws were refused three times is left out.
- A lost device shows in its fence, which is read for the upload buffer anyway. It is told of once,
  with the reason and the draw at which it was found. It is not made again.
