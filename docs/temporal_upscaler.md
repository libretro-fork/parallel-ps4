# The frontend's temporal upscaler

`RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE`: the frontend runs a temporal upscaler
(DLSS; the same contract serves FSR and XeSS) on the core's frames. The core is told the size
to render at, and hands over, beside each frame's picture, its depth and its motion vectors.
The same interface is in beetle-psx, parallel-dc and parallel-n64; this is how it is done
here, and how far it has got.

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
  each vertex's clip position in a buffer by its index, and reads back where the matched
  draw of the frame before put the same vertex; a second draw in the same pass, with a pixel
  shader of the core's own, writes the difference into a two-channel image. What the game's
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
   context made again). Its test plays the frontend. **Nothing reads the request yet and no
   inputs are handed over: every frame is shown as it was, at the size it was.**
2. The emulator takes the request: the output and the game's targets at the render size,
   changed while the game runs (targets of the old size let go).
3. Two more shared images a frame slot, depth and motion vectors, and what a frame says of
   itself (flags, frame time) beside its size; the core hands them over. Motion vectors
   nought and the upscaler told to start over at every frame, until they are real.
4. The frame's main depth target chosen and copied.
5. The matching of draws (`amdgpu/draw_match.c`, C89, with its test).
6. The vertex shader variant in the SPIR-V backend, the motion image as one more attachment
   of the pass, the second draw.
7. The same on the Direct3D 12 renderer, once it draws.

## What can be checked where

On the build machine: the core's side against a frontend made by the test; the matching of
draws on made-up frames; that the vertex shader variant is valid SPIR-V. There is no game
there and no frontend with an upscaler, so nothing of the picture: whether the vectors are
right in a game, and what DLSS or FSR makes of them, is seen only on a machine with both.
