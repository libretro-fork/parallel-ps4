# The frontend's temporal upscaler

`RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE`: the frontend runs a temporal upscaler
(DLSS; the same contract serves FSR and XeSS) on the core's frames. The core is told the size
to render at, and hands over, beside each frame's picture, its depth and its motion vectors.
The same interface is in beetle-psx, parallel-dc and parallel-n64; this is how it is done
here, and how far it has got.

## Both renderers

It is for the Vulkan renderer and the Direct3D 12 renderer alike. The interface names a
frame's images in the context's own terms (a `VkImage` with a view and a layout; an
`ID3D12Resource` with its state), and the core asks for it beside either context. What is
not the device's is written once, in C89, and used by both: the core's side
(`libretro/gpu_upscaler.c`), the matching of draws (`amdgpu/draw_match.c`), the choice of
the frame's depth target. What is the device's (the image of motion vectors, the copy of
the depth, the second draw, the vertex shader variant in SPIR-V and in DXIL) is made for
the Vulkan renderer first, because it draws; the Direct3D 12 renderer gets each piece as
its draw path gets there, and a step below is not done until both have it.

## What is different here

- **Two processes.** The libretro core talks to the frontend; the emulator, in its own process,
  draws. What the upscaler asks goes from the core to the emulator through the shared memory,
  and a frame's depth and motion vectors come back as its picture does: as images of the
  emulator's device opened in the frontend's.
- **The game draws with its own shaders and its own camera.** The other three cores are given
  screen-space primitives, keep them, and match each with the one of the frame before. A
  PS4 game sends vertex buffers, vertex shaders and constants; where a vertex lands is known
  only once its shader has run.
- **The game has its own temporal anti-aliasing**, as most PS4 games do, with a jitter of its
  own that is not known and is resolved before the frame is shown. The interface would have
  the core render without it and under the upscaler's jitter; neither can be done to a game
  in general. So the jitter handed over is nought: the upscaler steadies and sharpens the
  picture it scales, and does not rebuild detail from sub-pixel offsets.

## Decided

Three ways of getting motion vectors were weighed, each read against the code.

- **Motion vectors come from the geometry, draw by draw**, as in the other three cores. Each
  draw that writes depth into the frame's main depth target is matched with the draw of the
  frame before that had the same signature (vertex shader, pixel shader, vertex buffer,
  counts) and the same ordinal among those. A variant of the game's vertex shader stores
  each vertex's clip position in a buffer by its index. When the game's frame is
  done, a pass of the core's own draws the same triangles again from the two runs of
  stored positions, this frame's and the one before's, where the depth is equal, and writes
  the difference into a two-channel image. (First planned as a second draw in the game's own
  pass. This way the game's vertex shader is not run twice, its pipelines need no attachment
  more, one or two pipelines do for every draw, and the positions being the same to the bit,
  the equal depth finds just the pixels that are seen, holes in foliage too.) What the game's
  shader does to a vertex (skinning, morphing, anything its constants drive) is in the
  position it stored, so it is in the vector. A draw without a match stands still, as do
  translucent draws; a vector longer than anything moves in a frame is taken for a cut.
- **Not** motion estimated from the finished pictures (block matching): it needs nothing of
  the game, but its vectors are a block's, wrong at every edge something moves behind, under
  the HUD and on anything thin, and an upscaler smears where they are wrong.
- **Not** the game's own velocity image: it is another thing in every engine, and in the
  commonest (Unreal Engine 4) holds only what moves by itself, not what the camera moves.
- **The depth handed over is a copy** of the frame's main depth target, into an image shared
  as the frame images are. The game's own depth image is the texture cache's and can go at
  any time. The main depth target is the one, of the frame's size, that most depth-writing
  draws went into.
- **The picture handed over is the render size.** While an upscaler takes the frames the
  emulator's output is the size it asks to be fed, and the game's targets are scaled to it
  the way the Resolution option scales them.

## Order of work

1. **In the tree: the core's side** (`libretro/gpu_upscaler.c`, C89). The frontend is asked
   in `retro_load_game` beside the context's request, and again when the context is reset;
   the request is read once a frame and passed to the emulator when it changes
   (`SharedState::upscaler`, written under a serial the emulator reads without waiting); a
   frame's inputs are handed over before its picture, with the upscaler told to start over
   whenever frames do not follow one another (a new size, a frame shown without inputs, a
   context made again). Its test plays the frontend.
2. **In the tree: the emulator takes the request** (`libretro/host.cpp`, for both
   renderers; `TextureCache::RescaleTargets` for the Vulkan one). Once a frame, on the
   presenter's thread, the request is read from the shared memory without waiting; when it
   or the game's size is other than it was, the size to draw at is worked out
   (`gpu_upscaler_size`: the width the upscaler wants, no more than the game's own, within
   what it takes, at the game's shape). While frames are made for the upscaler the picture
   is that size and the game's frame-sized targets are scaled to it the way the Resolution
   option scales them; targets made at another scale are made again at the next frame's end
   with what they held, and those still at the game's size when it next draws or writes into
   them, so the scale changes while the game runs.
   Shaders that count in the game's pixels (`gl_FragCoord`, texels by their numbers, an
   image's size) are compiled to know of it (`gcn_stage_props_t::knows_scale`,
   `backend/spirv/spirv_scale.c`): the game's pixel p is the smaller frame's
   floor((p + 1/2) * scale), and of those that fall into one the one a pixel shader there
   would stand for is written. How much, and which images are smaller, is told at each draw
   in push constants. The suite runs both kinds of shader on the software driver.
   **In the tree: the smaller frame with Direct3D 12** (`d3d12_draws_render_size`). Targets
   of the frame's size are made that much smaller, and drawn into with their viewports
   scaled; shaders that count in pixels are the same ones, with the scale and the smaller
   images told in a buffer behind the shader's own (`dxil_ir_program_t::scale_buffer`). A
   target the game writes in its memory is made as large as the game has it for as long as
   that goes on. The Resolution option below the game's own works by it. **Not done:** what
   a target holds is lost when the size changes; a pass into a target kept large and a
   smaller one is drawn at one size; a copy between two such has a corner of it.
   When the upscaler stops, both go back to what the options say.
   The images the picture is handed over in are made again for the new size (step 3).
   The core passes a request on only when the emulator says its renderer feeds an upscaler
   (`SharedState::upscaler_ready`, step 6): a smaller picture with nothing to upscale it by
   would only be worse. The size rule has its test; the rest is **not run**.
3. The shared images made again, and two more of them a frame.
   - **In the tree: a set of images replaces the one before** (Vulkan). When the picture's
     size changes for the upscaler while the images are shared, the emulator makes a new
     set and sends it as it sent the first (`GpuFramesRestart`, once the core has taken
     the set before). The frame slots go on as they are, and each frame says which set its
     image is of (`SharedState::frame_size`), so that a frame the GPU was still drawing
     into the old set is shown from the old set, and none is shown from a set the core has
     not opened. The core opens the new set and keeps the old one until a frame of the new
     one has been shown and the frontend has since gone round the frames it has in
     flight, by its own count of them (`libretro/set_retire.c`, C89: pictures it leaves
     out, as when fast-forwarding, do not count), then lets it go: nothing waits for the
     GPU. A third set is taken once the first is gone. A game that changes its own size
     is scaled into the images it has, as before; only the upscaler's sizes make new ones.
     **Not run:** the build machine's software Vulkan driver has no memory another device
     can open, so there frames go through system memory and none of this is reached.
     The Direct3D 12 renderer's images are made again the same way, and the core keeps two
     sets of them the same way (`gpu_frames_d3d12.c`). They are made again too when the
     upscaler asks for the size there is, to have depth and motion beside them.
   - **In the tree: a set is three images a slot** (Vulkan). A set made while frames are
     drawn for the upscaler has, for each picture, a depth image (one float a pixel) and
     an image of motion vectors (two half floats) of the picture's size, made shareable
     and sent with the pictures; a device that will not make them shares the pictures
     alone. A frame says what was written of them (`SharedState::frame_size`). The core
     opens them in the frontend's device and, while an upscaler takes the frames, hands
     them over before the picture (`gpu_upscaler_submit`), each named as the interface
     names a Vulkan image.
     Where how a frame moved is not known it says so, and the upscaler is told to start over
     there. The depth is step 4, the motion step 6.
     **Not run**, for the reason above. The Direct3D 12 renderer's are step 7.
4. The frame's main depth target chosen and copied.
   - **In the tree: the choice** (`amdgpu/depth_pick.c`, C89, for both renderers). The
     depth-writing draws of a frame are counted by the target they go into; the picture's
     is the one of the picture's size with the most. Another has to be the best two
     frames running before it is taken, and two frames with nothing of the picture's size
     before there is none, so that one odd frame does not start the upscaler over.
   - **In the tree: the Vulkan renderer counts with it.** While frames are made for the
     upscaler, each draw that writes depth is counted by the depth target of its pass (the
     target's address and its size as the game has it), on the thread that records the
     draws; when the game finishes a frame the picture's is chosen, against the size of
     the game's video out buffers (`Rasterizer::FrameDepthAddress`). Which way its depth
     runs is told by its draws' depth tests: most of a game's pass with a greater depth
     when the near plane is at 1. A draw costs one untaken branch
     while no upscaler takes the frames. Not run.
   - **In the tree: the copy** (Vulkan). As the game's frame is prepared, the depth buffer
     the game has at the chosen address is looked up and drawn into a float image that
     goes with the frame (`Presenter::PrepareFrameDepth`, with the depth-to-colour shader
     the renderer had: 16 or 32 bits, its first sample when it has more). When the frame
     is presented it is copied into the shared depth image where the picture is, each pixel
     the nearest of the game's; around the picture, and with no depth buffer or a splash
     screen, the far plane. The frame says when depth is 1 at the near plane.
     The shader is run by the suite on the software driver for these formats; the rest is
     **not run**. Known limit: what is copied is what the depth buffer holds when the frame
     is finished. A game that clears it or draws something else into it after the scene
     (a weapon or interface pass) hands over that.
5. **In the tree: the matching of draws** (`amdgpu/draw_match.c`, C89, for both renderers).
   A draw is given a run of places in a buffer of positions, and the run the draw of the
   frame before with the same signature and ordinal stored its own in, when there is one of
   the same size. The buffer is two frames' halves; a cut (`draw_match_reset`) leaves
   nothing matched until a whole frame is in. Made once at full size, nothing allocated as
   draws are made, a draw matched in a step or two of a table.
6. The motion vectors.
   - **In the tree: the vertex shader variant** (`gcn_hw_vertex_info_t::store_positions`, a
     permutation of the shader as any other: compiled beside the game and kept in the
     cache; `backend/spirv/spv_positions.c`, C89). The buffer is reached by its address, in
     push constants behind the game's, so no descriptor moves. A vertex past the run's count
     goes into a spare place: no branch, and no store into another draw's run.
   - **In the tree: the motion pass's shaders** (`host_spirv_motion_vert`, `_frag`). Pixels,
     right and down, the way back: from where a surface is to where it was the frame before,
     which is what DLSS, FSR and XeSS take. (They went the other way until the interface's
     description of it was put right on 24 December 2026: every surface that moved was looked
     for on its wrong side in the frame before.) Nought for a draw without a match, for what
     was behind the eye, and for more than a screen.
   - The two are run together by the suite on the software driver: two frames of a tilted
     quad, two instances, a base vertex, a part covered, a cut, an index past the count.
   - **In the tree: the renderer's side** (Vulkan). A draw straight from a vertex shader, of
     triangles, that writes depth into the picture's target, is given the variant
     (`PipelineCache::WantsPositions`); while that is being compiled it is drawn without. Its
     run in the buffer (two frames of 2M positions, 64 MiB, made when an upscaler first takes
     the frames) is as long as the vertices its indices reach, which are read off the indices
     and kept some frames (`amdgpu/index_range.c`, C89; through the memory behind the game's
     address, as the game may have let go of it by then); `draw_match` gives it the run and
     its match by its shaders, buffers and counts. The draws are noted
     (`Rasterizer::StorePositions`), and when the game's frame is done drawn again over its
     depth buffer into the frame's motion image (`renderer_vulkan/vk_motion.c`, C89: the
     suite runs it on the software driver). When the frame is presented the image is copied
     to where the picture is, as the depth is.
   - A frame says whether its motion is known (`SharedState::frame_size`): not in the first
     frame, nor when the picture's depth target has changed; the upscaler starts over at
     those. Its number tells the core when a frame is shown again (no motion then) and when
     some between were not (as many times as far).
   - `upscaler_ready` is set, by the Vulkan renderer on a device whose vertex shaders can
     store by address: **what a frontend's upscaler asks for is now met.** It is taken back
     when the images cannot be shared with their depth and motion.
   - **Not run**: all of the renderer's side in a game, and any of it with an upscaler.
   - Stand still for now: indirect draws, quads and rectangles, tessellated and geometry
     shader draws, multisampled depth, meshes whose vertex buffer moves from frame to frame
     (skinned on the CPU), whatever is past the buffer's room, and everything that writes no
     depth. Known limit, as the depth's: a target reused after the scene.
   - **In the tree: the textures' detail** (`gpu_upscaler_lod_bias`). The picture is made
     smaller than it is shown, so the hardware would pick a coarser mip than the shown size
     has: log2 of how much smaller is added to the level. Only where a pixel shader leaves the
     level to the hardware: a level the shader names (a reflection's, by its roughness) is
     what it wants, and Vulkan would add a sampler's bias to that too. So the recompiler
     gives a sampler used both ways two bindings (`SamplerLod`). The interface's figure is
     one less again, which is not added: it is for a picture whose pixels are moved about from
     frame to frame, and this one's are not. Not run in a game.
7. Each of 2, 3, 4 and 6 on the Direct3D 12 renderer.
   - **In the tree: the smaller frame** (step 2).
   - **In the tree: the vertex shader variant** (`DXIL_IR_POSITION_STORED`). The run is a view
     of the buffer of positions, as large as the run, so nothing can land in another draw's.
     Where the vertex numbers start is in a buffer beside it. Direct3D counts both numbers from
     the draw's own first.
   - **In the tree: the motion pass** (`renderer_d3d12/d3d12_motion.c`,
     `d3d12_draws_motion_make`), run by the suite under wine. A noted draw is drawn again with
     the index buffer it had: indices that go through the upload buffer are put into one of the
     pass's own for that, which is let go of when the frame is done. Its pipelines are made on
     the pipeline thread and kept as the game's are; a draw whose is not there yet stands
     still. The vertices a draw reaches are known already, as it copies them. A depth buffer
     up to 63 lines higher than the frame, as the console rounds it up, is the frame's.
   - **In the tree: the hand-over.** The shader front is asked for the variant for the draws
     into the frame's depth target (`d3d12_draw_t::stores_positions`); while that or its
     pipeline is made the draw is made without. When the game's frame is done its motion and
     its depth are drawn into images of the frame's own, and when it is presented those are
     copied beside the picture, pixel for pixel, into images shared with the frontend's device
     (`d3d12_output_images_put_inputs`). The core opens them there and hands them over in the
     common state. Sampler levels get the bias of step 6. `upscaler_ready` is set when draws
     are made and the images are to be shared.
   - A frame is said to be one whose motion is known only when some draw of it was there the
     frame before: after a cut, or while the first pipelines are made, the upscaler starts over
     (with Vulkan too).
   - The suite runs all of the renderer's side under wine, with plain images in the place of
     shared ones, and the core's side against a frontend made by the test. **Not run:** both
     together, in a game or with an upscaler.

## What can be checked where

On the build machine: the core's side against a frontend made by the test; the matching of
draws on made-up frames; that the vertex shader variant is valid SPIR-V. There is no game
there and no frontend with an upscaler, so nothing of the picture: whether the vectors are
right in a game, and what DLSS or FSR makes of them, is seen only on a machine with both.
