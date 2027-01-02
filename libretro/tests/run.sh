#!/bin/sh
# SPDX-FileCopyrightText: 2026 shadPS4 Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The core's own tests, each built with AddressSanitizer and UndefinedBehaviorSanitizer and
# with ThreadSanitizer. Run from the repository's root: sh libretro/tests/run.sh
set -e
CC=${CC:-cc}
CXX=${CXX:-c++}
OUT=${OUT:-build-tests}
L=libretro/libretro-common
COMMON="$L/queues/retro_spsc.c $L/queues/retro_waitable_spsc.c $L/rthreads/retro_eventcount.c
        $L/rthreads/rthreads.c $L/features/features_cpu.c $L/compat/compat_strl.c"
mkdir -p "$OUT" "$OUT/.cache"
# A test's build is kept in $OUT/.cache under its command line, with the files it was made from
# (the compiler's -M): run again with the same command and none of them newer, it is taken from
# there instead of compiled again. NO_CACHE=1 compiles everything.
build() {
    out=
    prev=
    for a; do
        [ "$prev" = -o ] && out=$a
        prev=$a
    done
    if [ -z "$out" ]; then
        "$@"
        return
    fi
    key=$(printf '%s\n' "$*" | cksum | cut -d' ' -f1)
    cached="$OUT/.cache/${out##*/}.$key"
    if [ -z "$NO_CACHE" ] && [ -f "$cached" ] && [ -f "$cached.inputs" ] && built_after "$cached"; then
        ln -f "$cached" "$out"
        return 0
    fi
    rm -f "$out" "$cached" "$cached.inputs"
    "$@"
    ln -f "$out" "$cached"
    # The same command without its output, asked for the files it reads
    n=$#
    skip=0
    for a; do
        if [ $skip = 1 ]; then
            skip=0
        elif [ "$a" = -o ]; then
            skip=1
        else
            set -- "$@" "$a"
        fi
    done
    shift $n
    "$@" -M > "$cached.inputs" 2>/dev/null || rm -f "$cached.inputs"
}
# Whether every file in $1.inputs is older than $1
built_after() {
    for f in $(sed -e 's/^[^:]*://' -e 's/\\$//' "$1.inputs"); do
        [ "$f" -nt "$1" ] && return 1
    done
    return 0
}
# The sound's whole path on threads: a game's port writing into its input in the shared pool,
# retro_run mixing exactly a frame of it at 60 Hz with jitter, the frame thread telling the
# sources there is room: every sample once, in order, from the first run (three seconds of
# real time: it runs the frontend's cadence)
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -I$L/include \
        libretro/tests/audio_pipeline_test.c libretro/audio_mix.c $COMMON $L/time/rtime.c \
        -o "$OUT/audio_pipeline_test" -lpthread -lm
    "$OUT/audio_pipeline_test"
done
# A game's sound on the game's time against the frame-locked mix (the real game_clock and
# audio_mix), retro_run never waiting on the game: exactly 800 of the game's samples every run,
# in order (two seconds a case). Four cases that still crackle are reported, not counted.
# FMOD's two: no slot output before its mixer filled it, a frame starting while it mixes too.
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/audio_game_model_test.c libretro/audio_mix.c src/common/game_clock.c \
        $COMMON $L/time/rtime.c -o "$OUT/audio_game_model_test" -lpthread -lm
    "$OUT/audio_game_model_test"
done
# The frame-locked mix: exactly a frame of every source's sound a frame, in order, none
# queued past a frame and a buffer, a source that stops going silent
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -I$L/include libretro/tests/audio_frame_test.c libretro/audio_mix.c $COMMON \
    -o "$OUT/audio_frame_test" -lpthread -lm
"$OUT/audio_frame_test"
for san in address,undefined thread; do
    name=audio_mix_test-$(echo $san | tr , -)
    build $CC -std=gnu99 -O1 -g -Wall -fno-omit-frame-pointer -fsanitize=$san -I$L/include \
        libretro/tests/audio_mix_test.c libretro/audio_mix.c $COMMON \
        -o "$OUT/$name" -lpthread -lm
    "$OUT/$name"
    # The mix made for surround: 7.1 and stereo inputs, the result's width, both scales
    name=audio_mix_wide_test-$(echo $san | tr , -)
    build $CC -std=gnu99 -O1 -g -Wall -fno-omit-frame-pointer -fsanitize=$san -I$L/include \
        libretro/tests/audio_mix_wide_test.c libretro/audio_mix.c $COMMON \
        -o "$OUT/$name" -lpthread -lm
    "$OUT/$name"
    name=write_snapshots_test-$(echo $san | tr , -)
    build $CC -O1 -g -Wall -fno-omit-frame-pointer -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/write_snapshots_test.c src/video_core/buffer_cache/write_snapshots.c \
        $L/rthreads/rthreads.c -o "$OUT/$name" -lpthread
    "$OUT/$name"
    # libSceUlt's objects: C89, on libretro-common's lock-free primitives
    name=ult_sync_test-$(echo $san | tr , -)
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fno-omit-frame-pointer \
        -fsanitize=$san -Isrc -I$L/include libretro/tests/ult_sync_test.c \
        src/core/libraries/ult/ult_sync.c $L/rthreads/retro_eventcount.c $L/rthreads/rthreads.c \
        $L/features/features_cpu.c -o "$OUT/$name" -lpthread
    "$OUT/$name"
    # libSceNgs2's engine: C89, the grains it renders against what they have to be
    name=ngs2_core_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -fno-omit-frame-pointer \
        -fsanitize=$san -Isrc -Ilibretro/tests -I$L/include libretro/tests/ngs2_core_test.c \
        src/core/libraries/ngs2/ngs2_core.c $L/formats/atrac9/ratrac9.c -o "$OUT/$name" -lm
    "$OUT/$name"
    # libSceNgs2's waveform parsing, panning and geometry
    name=ngs2_util_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -fno-omit-frame-pointer \
        -fsanitize=$san -Isrc -I$L/include libretro/tests/ngs2_util_test.c \
        src/core/libraries/ngs2/ngs2_util.c src/core/libraries/ngs2/ngs2_core.c \
        $L/formats/atrac9/ratrac9.c -o "$OUT/$name" -lm
    "$OUT/$name"
    # libSceAudiodec, as a game calls it
    name=audiodec_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -fno-omit-frame-pointer \
        -fsanitize=$san -Isrc -Ilibretro/tests -I$L/include libretro/tests/audiodec_test.c \
        src/core/libraries/audiodec/audiodec.c $L/formats/atrac9/ratrac9.c \
        $L/formats/mp3/rmp3.c $L/formats/aac/raac.c -o "$OUT/$name" -lm
    "$OUT/$name"
    # What is said of a lost GPU device, against a driver made up for it
    name=vk_device_fault_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -isystem externals/vulkan-headers/include -Isrc \
        -I$L/include libretro/tests/vk_device_fault_test.c \
        src/video_core/renderer_vulkan/vk_device_fault.c -o "$OUT/$name"
    "$OUT/$name"
    # Which extensions and features a device is made with, against made-up devices
    name=vk_device_make_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -isystem externals/vulkan-headers/include -Isrc \
        libretro/tests/vk_device_make_test.c src/video_core/renderer_vulkan/vk_device_make.c \
        -o "$OUT/$name"
    "$OUT/$name"
    # Which physical device is run on, and a driver's version as text
    name=vk_device_pick_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -isystem externals/vulkan-headers/include -Isrc \
        libretro/tests/vk_device_pick_test.c src/video_core/renderer_vulkan/vk_device_pick.c \
        -o "$OUT/$name"
    "$OUT/$name"
    # Making the Vulkan instance, with a loader made up for it
    name=vk_instance_make_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -isystem externals/vulkan-headers/include -Isrc \
        libretro/tests/vk_instance_make_test.c \
        src/video_core/renderer_vulkan/vk_instance_make.c -o "$OUT/$name"
    "$OUT/$name"
    # The state a graphics pipeline is made with, from its key and what the device has
    name=vk_pipeline_state_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -isystem externals/vulkan-headers/include -Isrc \
        -I$L/include libretro/tests/vk_pipeline_state_test.c \
        src/video_core/renderer_vulkan/vk_pipeline_state.c \
        src/video_core/renderer_vulkan/liverpool_vk.c -lm -o "$OUT/$name"
    "$OUT/$name"
    # A pipeline's layouts, its stages, and the calls that make it, with a device made up
    name=vk_pipeline_make_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -isystem externals/vulkan-headers/include -Isrc \
        -I$L/include libretro/tests/vk_pipeline_make_test.c \
        src/video_core/renderer_vulkan/vk_pipeline_make.c \
        src/video_core/renderer_vulkan/vk_pipeline_state.c \
        src/video_core/renderer_vulkan/liverpool_vk.c -lm -o "$OUT/$name"
    "$OUT/$name"
    # The renderer's timeline, its command buffers and descriptor sets, with a device made up
    name=vk_pools_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -isystem externals/vulkan-headers/include -Isrc \
        -I$L/include libretro/tests/vk_pools_test.c src/video_core/renderer_vulkan/vk_pools.c \
        src/video_core/renderer_vulkan/vk_timeline.c src/common/u64_map.c -o "$OUT/$name"
    "$OUT/$name"
    # Images and buffers with the heap's memory bound, from four threads at once
    name=vk_allocator_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -DHAVE_THREADS \
        -isystem externals/vulkan-headers/include -Isrc -I$L/include \
        libretro/tests/vk_allocator_test.c src/video_core/renderer_vulkan/vk_allocator.c \
        src/video_core/renderer_vulkan/vk_heap.c src/common/combine.c $COMMON \
        -o "$OUT/$name" -lpthread
    "$OUT/$name"
    # Where the next bytes go in a stream buffer, and what of it the GPU may still read
    name=stream_ring_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc libretro/tests/stream_ring_test.c \
        src/video_core/buffer_cache/stream_ring.c -o "$OUT/$name"
    "$OUT/$name"
    # The sessions of a submission and the submission itself, with a queue made up
    name=vk_submit_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -isystem externals/vulkan-headers/include -Isrc \
        -I$L/include libretro/tests/vk_submit_test.c \
        src/video_core/renderer_vulkan/vk_submit.c -o "$OUT/$name"
    "$OUT/$name"
    # The formats that stand in for one a device is without
    name=vk_format_stand_ins_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -isystem externals/vulkan-headers/include -Isrc \
        libretro/tests/vk_format_stand_ins_test.c \
        src/video_core/renderer_vulkan/vk_format_traits.c -o "$OUT/$name"
    "$OUT/$name"
    name=vk_heap_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -isystem externals/vulkan-headers/include -Isrc \
        libretro/tests/vk_heap_test.c src/video_core/renderer_vulkan/vk_heap.c -o "$OUT/$name"
    "$OUT/$name"
    # The shader recompiler's SPIR-V module: types made once, the layout, the code moved once
    # when the gap before it is too small, debug names only when asked for, and spirv-val's
    # word where it is installed
    name=spv_module_test-$(echo $san | tr , -)
    build $CC -std=gnu89 -O1 -g -Wall -Wextra -Wdeclaration-after-statement -fno-omit-frame-pointer \
        -fsanitize=$san -Isrc -I$L/include -isystem externals/spirv-headers/include \
        libretro/tests/spv_module_test.c src/shader_recompiler/backend/spirv/spv_module.c \
        -o "$OUT/$name"
    "$OUT/$name" "$OUT"
    # The recompiler's instructions as SPIR-V, run by an interpreter, and whole programs of them
    # for spirv-val; and whole shaders of each stage, with those that stand in for rectangles,
    # quads and clip distances
    spirv_sources="$(echo src/shader_recompiler/backend/spirv/spirv_*.c) \
        src/shader_recompiler/backend/spirv/spv_module.c \
        src/shader_recompiler/backend/spirv/spv_positions.c src/shader_recompiler/ir/ir_inst.c \
        src/shader_recompiler/ir/ir_block.c src/shader_recompiler/ir/ir_make.c \
        src/shader_recompiler/ir/ir_names.c src/shader_recompiler/ir/passes/usage.c \
        src/common/enum_names.c $L/compat/compat_strl.c"
    for test in spirv_code_test spirv_shader_test; do
        name=$test-$(echo $san | tr , -)
        build $CC -std=gnu89 -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -fno-omit-frame-pointer -fsanitize=$san -Isrc -isystem $L/include \
            -isystem externals/spirv-headers/include libretro/tests/$test.c $spirv_sources \
            -o "$OUT/$name" -lm
        "$OUT/$name" "$OUT"
    done
    # DXIL: the bitstream writer and the container, its layout and its digest
    name=dxil_container_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/dxil_container_test.c src/shader_recompiler/backend/dxil/dxil_bitstream.c \
        src/shader_recompiler/backend/dxil/dxil_container.c -o "$OUT/$name"
    "$OUT/$name"
    # The seam between the emulated GPU and its renderer: every entry reached with its
    # arguments in order, called by name (one renderer) and through the table (Windows)
    for how in "" -DGPU_BACKEND_DISPATCH; do
        name=gpu_backend_test$how-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -fno-omit-frame-pointer -fsanitize=$san $how -Isrc -I$L/include \
            libretro/tests/gpu_backend_test.c -o "$OUT/$name"
        "$OUT/$name"
    done
    # DXIL: the signature and validation parts of the container, byte for byte
    name=dxil_parts_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/dxil_parts_test.c src/shader_recompiler/backend/dxil/dxil_parts.c \
        -o "$OUT/$name"
    "$OUT/$name"
    # DXIL: the module builder, and its bitcode as LLVM's own disassembler reads it, where
    # that is installed
    name=dxil_module_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/dxil_module_test.c src/shader_recompiler/backend/dxil/dxil_module.c \
        src/shader_recompiler/backend/dxil/dxil_bitstream.c -o "$OUT/$name"
    rm -rf "$OUT/dxil_module" && mkdir -p "$OUT/dxil_module"
    "$OUT/$name" "$OUT/dxil_module"
    llvm_dis=$(command -v llvm-dis-19 || command -v llvm-dis || true)
    if [ -n "$llvm_dis" ]; then
        "$llvm_dis" -o "$OUT/dxil_module/vs.ll" "$OUT/dxil_module/vs.bc"
        "$llvm_dis" -o "$OUT/dxil_module/flow.ll" "$OUT/dxil_module/flow.bc"
        for line in \
            'target triple = "dxil-ms-dx"' \
            'declare void @dx.op.storeOutput.f32(i32, i32, i32, i8, float)' \
            'call void @dx.op.storeOutput.f32(i32 5, i32 0, i32 0, i8 3, float 1.000000e+00)' \
            '!dx.shaderModel = !{!1}' \
            '!1 = !{!"vs", i32 6, i32 2}' \
            '!2 = !{ptr @main, !"main", null, null, null}'; do
            grep -qF -- "$line" "$OUT/dxil_module/vs.ll" ||
                { echo "dxil_module_test: llvm-dis does not give: $line"; exit 1; }
        done
        for line in \
            '%pair = type { i32, float }' \
            '%7 = sub i32 %2, -7' \
            '%9 = phi i32 [ %5, %4 ], [ %7, %6 ]' \
            '%12 = fptosi float %11 to i32' \
            '%13 = select i1 %3, i32 %9, i32 %12' \
            '%15 = extractvalue %pair %14, 0' \
            '%2 = phi i32 [ 0, %0 ], [ %3, %1 ]' \
            'br i1 %4, label %1, label %5'; do
            grep -qF -- "$line" "$OUT/dxil_module/flow.ll" ||
                { echo "dxil_module_test: llvm-dis does not give: $line"; exit 1; }
        done
        echo "dxil_module_test: llvm-dis reads both modules as written"
    fi
    # DXIL: whole shaders in their containers (the renderer's own vertex and pixel shader),
    # and their modules as llvm-dis reads them
    name=dxil_shader_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/dxil_shader_test.c \
        $(printf 'src/shader_recompiler/backend/dxil/%s ' dxil_host.c dxil_shader.c \
            dxil_parts.c dxil_module.c dxil_container.c dxil_bitstream.c) -o "$OUT/$name"
    rm -rf "$OUT/dxil_shader" && mkdir -p "$OUT/dxil_shader"
    "$OUT/$name" "$OUT/dxil_shader"
    if [ -n "$llvm_dis" ]; then
        "$llvm_dis" -o "$OUT/dxil_shader/vs.ll" "$OUT/dxil_shader/fullscreen_vs.bc"
        "$llvm_dis" -o "$OUT/dxil_shader/ps.ll" "$OUT/dxil_shader/colour_ps.bc"
        for line in \
            '%1 = call i32 @dx.op.loadInput.i32(i32 4, i32 0, i32 0, i8 0, i32 undef)' \
            '%4 = select i1 %2, float 3.000000e+00, float -1.000000e+00' \
            'call void @dx.op.storeOutput.f32(i32 5, i32 1, i32 0, i8 1, float %7)' \
            'declare i32 @dx.op.loadInput.i32(i32, i32, i32, i8, i32) #0' \
            'declare void @dx.op.storeOutput.f32(i32, i32, i32, i8, float) #1' \
            'attributes #1 = { nounwind }' \
            '!dx.valver = !{!1}' \
            '!1 = !{i32 1, i32 7}' \
            '!2 = !{!"vs", i32 6, i32 2}' \
            '!5 = !{i32 0, !6, !6}' \
            '!8 = !{!9, !13, null}' \
            '!10 = !{i32 0, !"SV_VertexID", i8 5, i8 1, !11, i8 0, i32 1, i8 1, i32 0, i8 0, !12}' \
            '!12 = !{i32 3, i32 1}' \
            '!14 = !{i32 0, !"SV_Position", i8 9, i8 3, !11, i8 4, i32 1, i8 4, i32 0, i8 0, !15}' \
            '!16 = !{i32 1, !"TEXCOORD", i8 9, i8 0, !11, i8 2, i32 1, i8 4, i32 1, i8 0, !15}' \
            '!15 = !{i32 3, i32 15}' \
            '!17 = !{[6 x i32] [i32 4, i32 8, i32 51, i32 0, i32 0, i32 0]}'; do
            grep -qF -- "$line" "$OUT/dxil_shader/vs.ll" ||
                { echo "dxil_shader_test: llvm-dis does not give: $line"; exit 1; }
        done
        for line in \
            'call void @dx.op.storeOutput.f32(i32 5, i32 0, i32 0, i8 2, float 7.500000e-01)' \
            '!2 = !{!"ps", i32 6, i32 2}' \
            '!8 = !{null, !9, null}' \
            '!10 = !{i32 0, !"SV_Target", i8 9, i8 16, !11, i8 0, i32 1, i8 4, i32 0, i8 0, !12}' \
            '!13 = !{[2 x i32] [i32 0, i32 4]}'; do
            grep -qF -- "$line" "$OUT/dxil_shader/ps.ll" ||
                { echo "dxil_shader_test: llvm-dis does not give: $line"; exit 1; }
        done
        echo "dxil_shader_test: llvm-dis reads both shaders as written"
    fi
    # The containers whole, through a second implementation: dxil-spirv turns each into
    # SPIR-V, has it validated, and shows it as GLSL
    dxil_spirv=${DXIL_SPIRV:-$(command -v dxil-spirv || true)}
    if [ -n "$dxil_spirv" ]; then
        "$dxil_spirv" "$OUT/dxil_shader/fullscreen_vs.dxil" --glsl --validate \
            > "$OUT/dxil_shader/vs.glsl"
        "$dxil_spirv" "$OUT/dxil_shader/colour_ps.dxil" --glsl --validate \
            > "$OUT/dxil_shader/ps.glsl"
        for line in \
            'layout(location = 1) out vec4 TEXCOORD;' \
            'uint(gl_VertexIndex)' \
            '? 3.0 : (-1.0);' \
            'gl_Position.z = 0.0;' \
            'gl_Position.w = 1.0;' \
            '? 2.0 : 0.0;' \
            '? (-1.0) : 1.0;'; do
            grep -qF -- "$line" "$OUT/dxil_shader/vs.glsl" ||
                { echo "dxil_shader_test: dxil-spirv does not give: $line"; exit 1; }
        done
        for line in \
            'layout(location = 0) out vec4 SV_Target;' \
            'SV_Target.x = 0.25;' \
            'SV_Target.y = 0.5;' \
            'SV_Target.z = 0.75;' \
            'SV_Target.w = 1.0;'; do
            grep -qF -- "$line" "$OUT/dxil_shader/ps.glsl" ||
                { echo "dxil_shader_test: dxil-spirv does not give: $line"; exit 1; }
        done
        echo "dxil_shader_test: dxil-spirv takes both containers and gives the shaders written"
    fi
    # DXIL: the IR translated (dxil_emit.c), on programs laid flat by hand; its shaders go
    # the same two ways as the renderer's own
    name=dxil_emit_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/dxil_emit_test.c \
        $(printf 'src/shader_recompiler/backend/dxil/%s ' dxil_emit.c dxil_hull.c dxil_ir_file.c \
            dxil_shader.c dxil_parts.c dxil_module.c dxil_container.c dxil_bitstream.c) \
        -o "$OUT/$name"
    rm -rf "$OUT/dxil_emit" && mkdir -p "$OUT/dxil_emit"
    "$OUT/$name" "$OUT/dxil_emit"
    # What stands between the console's drawing and Direct3D's: rectangles, positions
    name=dxil_rect_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/dxil_rect_test.c \
        $(printf 'src/shader_recompiler/backend/dxil/%s ' dxil_emit.c dxil_hull.c dxil_ir_file.c dxil_rect.c \
            dxil_shader.c dxil_parts.c dxil_module.c dxil_container.c dxil_bitstream.c) \
        -o "$OUT/$name"
    rm -rf "$OUT/dxil_rect" && mkdir -p "$OUT/dxil_rect"
    "$OUT/$name" "$OUT/dxil_rect"
    if [ -n "$dxil_spirv" ]; then
        "$dxil_spirv" "$OUT/dxil_emit/branch_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/branch_ps.glsl"
        "$dxil_spirv" "$OUT/dxil_emit/loop_vs.dxil" --glsl --validate \
            > "$OUT/dxil_emit/loop_vs.glsl"
        for line in \
            'layout(location = 3) in vec4 TEXCOORD_2;' \
            'TEXCOORD_2.x + TEXCOORD_2.y;' \
            '* 0.5;' \
            '> 0.25)' \
            '= sqrt(' \
            'SV_Target.y = abs(TEXCOORD_2.x);' \
            'isnan(TEXCOORD_2.y)' \
            'SV_Target.w = 1.0;'; do
            grep -qF -- "$line" "$OUT/dxil_emit/branch_ps.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        for line in \
            'layout(location = 3) out vec4 TEXCOORD_2;' \
            'for (;;)' \
            '* 3u);' \
            '>= 4u;' \
            '!= 0u)) ? (' \
            '+ 7u) :' \
            '= (-0.0) - ' \
            'gl_Position.z = 0.5;' \
            'TEXCOORD_2.x = uintBitsToFloat(~'; do
            grep -qF -- "$line" "$OUT/dxil_emit/loop_vs.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/buffers_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/buffers_ps.glsl"
        "$dxil_spirv" "$OUT/dxil_emit/weights_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/weights_ps.glsl"
        for line in \
            'layout(set = 0, binding = 1) uniform usamplerBuffer' \
            'layout(set = 0, binding = 4) uniform usamplerBuffer' \
            'layout(location = 1) out vec4 SV_Target_1;' \
            'SV_Target_1.x = fma(' \
            'umulExtended(3435973837u,' \
            'bitfieldExtract(' \
            '(isnan(1.0) || (isnan(' \
            '= 1.0 / '; do
            grep -qF -- "$line" "$OUT/dxil_emit/buffers_ps.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        for line in \
            'layout(location = 2) pervertexEXT in vec4 TEXCOORD_1[3];' \
            'TEXCOORD_1[1u].z - TEXCOORD_1[0u].z;' \
            'TEXCOORD_1[2u].z - TEXCOORD_1[0u].z;' \
            'gl_BaryCoordEXT.z, fma(' \
            'gl_BaryCoordEXT.y, TEXCOORD_1[0u].z));' \
            'SV_Target.y = gl_BaryCoordNoPerspEXT.z;'; do
            grep -qF -- "$line" "$OUT/dxil_emit/weights_ps.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/samples_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/samples_ps.glsl"
        for line in \
            'layout(set = 1, binding = 1) uniform texture2DArray' \
            'layout(set = 1, binding = 2) uniform textureCube' \
            'layout(set = 0, binding = 1) uniform sampler' \
            'vec2(TEXCOORD.x, TEXCOORD.y)).x;' \
            'vec2(TEXCOORD.x, TEXCOORD.y), 0.5).y;' \
            'vec3(0.5, 0.25, 2.0), 2.0, ivec2(1, -1)).z;' \
            'vec3(0.0, 1.0, 0.0), 0.0).w;'; do
            grep -qF -- "$line" "$OUT/dxil_emit/samples_ps.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/reads_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/reads_ps.glsl"
        for line in \
            'layout(set = 1, binding = 1) uniform utexture2DArray' \
            'layout(set = 1, binding = 2) uniform texture2DMS' \
            'texelFetch(_12, ivec3(uvec3(5u, 6u, 2u)), int(0u));' \
            '(gl_FrontFacing ? 4294967295u : 0u) != 0u) ? texelFetch(_8, ivec2(uvec2(5u, 6u)), int(3u)).y : texelFetch(_15, ivec2(uvec2(5u, 6u)), int(1u)).z;' \
            'SV_Target.y = unpackHalf2x16(' \
            '>> int(16u)))) / 32767.0;' \
            '>> 24u) & 255u) / 255.0;' \
            '? ((TEXCOORD_3.z < 0.0) ? 5.0 : 4.0) : (' \
            'SV_Target_2.x = uintBitsToFloat(uint(max(int(uint(min(int('; do
            grep -qF -- "$line" "$OUT/dxil_emit/reads_ps.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/lowered_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/lowered_ps.glsl"
        for line in \
            'vec2(TEXCOORD.x, 0.0), 0.0).x;' \
            'vec3(TEXCOORD.x, 0.0, 3.0), 0.0).y;' \
            '= TEXCOORD.x - 1.0;' \
            'fma(floor(' \
            ', -2.0, 10.0)), 0.0).z;' \
            'texelFetch(_16, ivec3(uvec3(7u, 8u, 4u)), int(0u));'; do
            grep -qF -- "$line" "$OUT/dxil_emit/lowered_ps.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/asked_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/asked_ps.glsl"
        for line in \
            'layout(set = 1, binding = 1) uniform samplerShadow' \
            'texture(sampler2DShadow(_8, _20), vec3(vec2(TEXCOORD.x, TEXCOORD.y), 0.5))' \
            'textureLodOffset(sampler2DShadow(_8, _20), vec3(vec2(TEXCOORD.x, TEXCOORD.y), 0.25), 0.0, ivec2(2, 0))' \
            'textureGather(sampler2DShadow(_8, _20), ' \
            'textureGradClampARB(sampler2D(_8, _19), vec2(TEXCOORD.x, TEXCOORD.y), vec2(0.0078125, 0.015625), vec2(0.0078125, 0.015625), 1.0).y;' \
            'textureGatherOffset(usampler2DArray(_12, _18), vec3(0.5, 0.25, 2.0), ivec2(int(' \
            'int(1u)), int(2u));' \
            'textureQueryLod(sampler2D(_8, _18), vec2(TEXCOORD.x, TEXCOORD.y)).x + textureQueryLod(' \
            'SV_Target_1.x = float(uvec2(textureSize(_8, int(0u))).y);'; do
            grep -qF -- "$line" "$OUT/dxil_emit/asked_ps.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/written_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/written_ps.glsl"
        for line in \
            'uniform writeonly uimage2DArray' \
            '= imageLoad(_8, ivec2(uvec2(3u, 4u)));' \
            'imageStore(_8, ivec2(uvec2(3u, 4u)), vec4(' \
            'imageStore(_12, ivec3(uvec3(5u, 6u, 1u)), uvec4(floatBitsToUint('; do
            grep -qF -- "$line" "$OUT/dxil_emit/written_ps.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/written_vs.dxil" --glsl --validate |
            grep -qF 'imageStore(_8, ivec2(uvec2(3u, 4u)), vec4(1.0, 0.5, 0.0, 1.0));' ||
            { echo "dxil_emit_test: dxil-spirv does not give the vertex shader's write"; exit 1; }
        "$dxil_spirv" "$OUT/dxil_emit/widths_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/widths_ps.glsl"
        for line in \
            '& 4294967292u) >> 2u)).x >> ((' \
            '& 3u) << 3u)) & 255u) << 24u) >> int(24u))));' \
            '& 3u) << 3u)) & 65535u;' \
            'SV_Target.y = float(' \
            '= uint64_t(' \
            'demote_cond(isnan(uintBitsToFloat((' \
            'SV_Target.z = float(uint(' \
            'SV_Target.w = unpackHalf2x16(packHalf2x16(vec2(0.5, 0.0)) & 65535u).x;'; do
            grep -qF -- "$line" "$OUT/dxil_emit/widths_ps.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/lanes_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/lanes_ps.glsl"
        for line in \
            'SV_Target.x = uintBitsToFloat(subgroupQuadSwapHorizontal(' \
            'SV_Target.y = uintBitsToFloat(subgroupQuadSwapVertical(' \
            'SV_Target.z = uintBitsToFloat(WaveReadFirstLane(' \
            'SV_Target.w = uintBitsToFloat(subgroupQuadBroadcast(' \
            ', 3u) + uint(gl_Layer));'; do
            grep -qF -- "$line" "$OUT/dxil_emit/lanes_ps.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/stores_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/stores_ps.glsl"
        for line in \
            'layout(set = 0, binding = 3) uniform usamplerBuffer' \
            'layout(set = 0, binding = 1, r32ui) uniform uimageBuffer' \
            '= imageLoad(_11, int(ByteAddressMask(6u, 4u)));' \
            ' + 1u), uvec4(9u));' \
            ', 4u)), uvec4(floatBitsToUint(0.5)));' \
            ' >> 32ul)));'; do
            grep -qF -- "$line" "$OUT/dxil_emit/stores_ps.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/threads_cs.dxil" --glsl --validate \
            > "$OUT/dxil_emit/threads_cs.glsl"
        for line in \
            'layout(local_size_x = 8, local_size_y = 4, local_size_z = 1) in;' \
            'ivec2(uvec2(gl_GlobalInvocationID.x, gl_GlobalInvocationID.y)), vec4(1.0, 0.5, 0.0, 1.0));' \
            'int(ByteAddressMask(gl_LocalInvocationIndex, 4u)), uvec4(gl_WorkGroupID.z + gl_LocalInvocationID.y));'; do
            grep -qF -- "$line" "$OUT/dxil_emit/threads_cs.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/strip_gs.dxil" --glsl --validate \
            > "$OUT/dxil_emit/strip_gs.glsl"
        for line in \
            'layout(invocations = 2, triangles) in;' \
            'layout(max_vertices = 3, triangle_strip) out;' \
            'gl_Position.w = 1.0;' \
            'gl_Position.x = gl_in[1u].gl_Position.y;' \
            'gl_Position.y = TEXCOORD[2u].z;' \
            'gl_Layer = int(floatBitsToUint(TEXCOORD_1[0u].x));' \
            'EmitVertex();' \
            'EndPrimitive();'; do
            grep -qF -- "$line" "$OUT/dxil_emit/strip_gs.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/atomics_cs.dxil" --glsl --validate \
            > "$OUT/dxil_emit/atomics_cs.glsl"
        for line in \
            '= texelFetch(_8, int(3u));' \
            ', 4u)), texelFetch(_8, int(9u)).x);' \
            '= imageAtomicAdd(_11, int(ByteAddressMask(1u, 4u)), -' \
            '= imageAtomicMax(_11, int(ByteAddressMask(1u, 4u)), ' \
            '= imageAtomicCompSwap(_11, int(ByteAddressMask(3u, 4u)), 7u, ' \
            ', 4u)), 1u);' \
            '= imageAtomicOr(_14, ivec2(uvec2(1u, 2u)), ' \
            '= imageAtomicExchange(_14, ivec2(uvec2(1u, 2u)), '; do
            grep -qF -- "$line" "$OUT/dxil_emit/atomics_cs.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/every_hs.dxil" --glsl --validate \
            > "$OUT/dxil_emit/every_hs.glsl"
        for line in \
            'layout(vertices = 4) out;' \
            'layout(location = 9) patch out vec4 PATCH_1;' \
            '= bitfieldExtract(gl_InvocationID << 8u, ' \
            '    TEXCOORD_1_1[gl_InvocationID].w = 0.0;' \
            '    TEXCOORD_2[gl_InvocationID].y = 0.5;' \
            '    if (false)' \
            '            gl_TessLevelInner[0u] = 1.0;' \
            '            PATCH_1.z = float(uint(gl_PrimitiveID));' \
            ' < 4u;'; do
            grep -qF -- "$line" "$OUT/dxil_emit/every_hs.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        "$dxil_spirv" "$OUT/dxil_emit/line_ds.dxil" --glsl --validate \
            > "$OUT/dxil_emit/line_ds.glsl"
        for line in \
            'layout(isolines) in;' \
            '= TEXCOORD[0u].w * gl_TessCoord.x;' \
            '= TEXCOORD[uint(gl_PrimitiveID) & 1u].w * gl_TessCoord.y;' \
            '= gl_TessLevelOuter[1u] + 0.0;' \
            'TEXCOORD_1.y = PATCH.z;'; do
            grep -qF -- "$line" "$OUT/dxil_emit/line_ds.glsl" ||
                { echo "dxil_emit_test: dxil-spirv does not give: $line"; exit 1; }
        done
        echo "dxil_emit_test: dxil-spirv gives the translated shaders as written"
    fi
    # Room handed out in a circle, the bookkeeping of the Direct3D 12 renderer's upload
    # buffer and descriptor heap: by hand and at random against a record of who holds what
    name=d3d12_ring_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
        -Wno-long-long -fno-omit-frame-pointer -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/d3d12_ring_test.c src/video_core/renderer_d3d12/d3d12_ring.c \
        -o "$OUT/$name"
    "$OUT/$name"
    # The Direct3D 12 renderer's device, command batches and output images, run for real:
    # through vkd3d (Direct3D 12 made of Vulkan) where its headers and libraries are, over
    # the software Vulkan driver the suite is given. A machine without them skips it.
    if [ -f /usr/include/vkd3d/vkd3d_d3d12.h ] && [ -f /usr/include/vkd3d/vkd3d_utils.h ]; then
        name=d3d12_device_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -I$L/include libretro/tests/d3d12_device_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_device.c d3d12_commands.c \
                d3d12_output_images.c d3d12_lent_images.c d3d12_guids.c) \
            -o "$OUT/$name" -lvkd3d-utils -lvkd3d
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name"
        # And the renderer behind the seam: frames presented and looked at where the
        # frontend gets them, and the rasterizer that draws nothing
        name=d3d12_presenter_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -isystem $L/include libretro/tests/d3d12_presenter_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_presenter.c d3d12_output_images.c \
                d3d12_image.c d3d12_stream_buffer.c d3d12_descriptors.c d3d12_ring.c \
                d3d12_commands.c d3d12_device.c d3d12_pipeline.c d3d12_pipeline_cache.c \
                d3d12_pipeline_maker.c d3d12_draw_state.c d3d12_draws.c d3d12_buffers.c d3d12_textures.c d3d12_untile.c d3d12_kernel.c d3d12_remake.c d3d12_layers.c d3d12_stage_tables.c d3d12_lookup.c d3d12_planes.c d3d12_results.c d3d12_counting.c d3d12_landing.c d3d12_motion.c d3d12_kept.c d3d12_passes.c d3d12_still.c d3d12_shader.c \
                liverpool_to_d3d12.c d3d12_guids.c) \
            $(printf 'src/shader_recompiler/backend/dxil/%s ' dxil_emit.c dxil_hull.c dxil_ir_file.c \
                dxil_host.c dxil_rect.c dxil_shader.c dxil_parts.c dxil_module.c dxil_container.c \
                dxil_bitstream.c) \
            src/video_core/amdgpu/index_range.c src/video_core/amdgpu/detile.c \
            src/video_core/amdgpu/viewports.c src/video_core/amdgpu/known_dispatch.c src/video_core/amdgpu/copy_dispatch.c src/video_core/amdgpu/data_format.c src/video_core/amdgpu/draw_match.c \
            src/video_core/amdgpu/depth_pick.c src/video_core/amdgpu/occlusion_book.c src/video_core/buffer_cache/hot_windows.c \
            src/common/mpsc_ring.c src/common/u64_map.c src/common/stop_thread.c \
            $L/rthreads/rthreads.c $L/rthreads/retro_eventcount.c \
            $L/encodings/encoding_xxh3.c $L/features/features_cpu.c \
            -o "$OUT/$name" -lvkd3d-utils -lvkd3d -lpthread -lm
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" 2>/dev/null
        # A draw with a translated shader, end to end. This vkd3d takes no DXIL, so here it
        # is built, gets as far as the pipeline and says so; the wine rig below draws it.
        name=d3d12_draw_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -I$L/include libretro/tests/d3d12_draw_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_image.c d3d12_stream_buffer.c \
                d3d12_descriptors.c d3d12_ring.c d3d12_commands.c d3d12_device.c \
                d3d12_pipeline.c d3d12_draw_state.c liverpool_to_d3d12.c d3d12_guids.c) \
            src/video_core/amdgpu/viewports.c \
            $(printf 'src/shader_recompiler/backend/dxil/%s ' dxil_emit.c dxil_hull.c dxil_ir_file.c \
                dxil_host.c dxil_shader.c dxil_parts.c dxil_module.c dxil_container.c \
                dxil_bitstream.c) $L/encodings/encoding_xxh3.c $L/features/features_cpu.c \
            -o "$OUT/$name" -lvkd3d-utils -lvkd3d
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" 2>/dev/null
        # What a draw sets beside its pipeline: the registers' viewports as Direct3D 12 has
        # them, set on a command list only where they are other than it has, and vertex
        # inputs from the fetch shader's attributes
        name=d3d12_draw_state_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -I$L/include libretro/tests/d3d12_draw_state_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_draw_state.c d3d12_commands.c \
                d3d12_device.c liverpool_to_d3d12.c d3d12_guids.c) -o "$OUT/$name" \
            -lvkd3d-utils -lvkd3d
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" 2>/dev/null
        # A draw from vertex buffers, with translated vertex and pixel shaders: built here,
        # drawn on the wine rig (this vkd3d takes no DXIL)
        name=d3d12_vertex_draw_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -I$L/include libretro/tests/d3d12_vertex_draw_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_image.c d3d12_stream_buffer.c \
                d3d12_descriptors.c d3d12_ring.c d3d12_commands.c d3d12_device.c \
                d3d12_pipeline.c d3d12_draw_state.c d3d12_shader.c liverpool_to_d3d12.c \
                d3d12_guids.c) \
            $(printf 'src/shader_recompiler/backend/dxil/%s ' dxil_emit.c dxil_hull.c dxil_ir_file.c \
                dxil_shader.c dxil_parts.c dxil_module.c dxil_container.c dxil_bitstream.c) \
            $L/encodings/encoding_xxh3.c $L/features/features_cpu.c \
            -o "$OUT/$name" -lvkd3d-utils -lvkd3d
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" 2>/dev/null
        # The shaders of the renderer's own passes, the motion pass's among them
        name=d3d12_passes_test-$(echo $san | tr , -)
        mkdir -p "$OUT/d3d12_passes"
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -I$L/include libretro/tests/d3d12_passes_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_passes.c d3d12_shader.c) \
            $(printf 'src/shader_recompiler/backend/dxil/%s ' dxil_emit.c dxil_hull.c dxil_ir_file.c \
                dxil_shader.c dxil_parts.c dxil_module.c dxil_container.c dxil_bitstream.c) \
            $L/encodings/encoding_xxh3.c $L/features/features_cpu.c -o "$OUT/$name"
        "$OUT/$name" "$OUT/d3d12_passes"
        # Occlusion queries between the drawing thread and the one that waits for the GPU
        name=d3d12_counting_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -isystem $L/include libretro/tests/d3d12_counting_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_counting.c d3d12_commands.c \
                d3d12_device.c d3d12_guids.c) \
            src/video_core/amdgpu/occlusion_book.c src/common/mpsc_ring.c src/common/stop_thread.c \
            $L/rthreads/rthreads.c $L/rthreads/retro_eventcount.c $L/features/features_cpu.c \
            -o "$OUT/$name" -lvkd3d-utils -lvkd3d -lpthread
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" 2>/dev/null
        # The shaders of its own compute passes, which the test includes
        name=d3d12_kernels_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -isystem $L/include libretro/tests/d3d12_kernels_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_image.c d3d12_stream_buffer.c \
                d3d12_descriptors.c d3d12_ring.c d3d12_commands.c d3d12_device.c \
                d3d12_pipeline.c \
                d3d12_buffers.c d3d12_textures.c d3d12_lookup.c d3d12_kernel.c d3d12_shader.c liverpool_to_d3d12.c \
                d3d12_guids.c) \
            $(printf 'src/shader_recompiler/backend/dxil/%s ' dxil_emit.c dxil_hull.c dxil_ir_file.c \
                dxil_host.c dxil_rect.c dxil_shader.c dxil_parts.c dxil_module.c dxil_container.c \
                dxil_bitstream.c) \
            src/video_core/amdgpu/index_range.c src/video_core/amdgpu/detile.c \
            src/video_core/amdgpu/viewports.c src/video_core/amdgpu/draw_match.c \
            src/video_core/amdgpu/depth_pick.c src/video_core/buffer_cache/hot_windows.c \
            src/common/mpsc_ring.c src/common/u64_map.c src/common/stop_thread.c \
            $L/rthreads/rthreads.c $L/rthreads/retro_eventcount.c \
            $L/encodings/encoding_xxh3.c $L/features/features_cpu.c \
            -o "$OUT/$name" -lvkd3d-utils -lvkd3d -lpthread
        "$OUT/$name" "$OUT/d3d12_passes"
        # The game's draws, each described and made whole: targets, pipeline, buffers, tables.
        # Built here, drawn on the wine rig (this vkd3d takes no DXIL)
        name=d3d12_draws_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -isystem $L/include libretro/tests/d3d12_draws_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_image.c d3d12_stream_buffer.c \
                d3d12_descriptors.c d3d12_ring.c d3d12_commands.c d3d12_device.c \
                d3d12_pipeline.c d3d12_pipeline_cache.c d3d12_pipeline_maker.c \
                d3d12_draw_state.c d3d12_draws.c d3d12_buffers.c d3d12_textures.c d3d12_untile.c d3d12_kernel.c d3d12_remake.c d3d12_layers.c d3d12_stage_tables.c d3d12_lookup.c d3d12_planes.c d3d12_results.c d3d12_counting.c d3d12_landing.c d3d12_motion.c d3d12_kept.c d3d12_passes.c d3d12_still.c d3d12_shader.c liverpool_to_d3d12.c \
                d3d12_guids.c) \
            $(printf 'src/shader_recompiler/backend/dxil/%s ' dxil_emit.c dxil_hull.c dxil_ir_file.c \
                dxil_host.c dxil_rect.c dxil_shader.c dxil_parts.c dxil_module.c dxil_container.c \
                dxil_bitstream.c) \
            src/video_core/amdgpu/index_range.c src/video_core/amdgpu/detile.c \
            src/video_core/amdgpu/viewports.c src/video_core/amdgpu/draw_match.c \
            src/video_core/amdgpu/depth_pick.c src/video_core/amdgpu/occlusion_book.c src/video_core/buffer_cache/hot_windows.c \
            src/common/mpsc_ring.c src/common/u64_map.c src/common/stop_thread.c \
            $L/rthreads/rthreads.c $L/rthreads/retro_eventcount.c \
            $L/encodings/encoding_xxh3.c $L/features/features_cpu.c \
            -o "$OUT/$name" -lvkd3d-utils -lvkd3d -lpthread
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" 2>/dev/null
        # A pipeline: its layout, its root signature made by vkd3d, its state described
        name=d3d12_pipeline_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -I$L/include libretro/tests/d3d12_pipeline_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_pipeline.c liverpool_to_d3d12.c \
                d3d12_device.c d3d12_guids.c) -o "$OUT/$name" -lvkd3d-utils -lvkd3d
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" 2>/dev/null
        # The upload buffer and the descriptors, on the device: data copied by the GPU and
        # read back round the buffer's end, tables taken, sampler tables found again
        name=d3d12_resources_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -I$L/include libretro/tests/d3d12_resources_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_stream_buffer.c d3d12_stage_tables.c \
                d3d12_descriptors.c d3d12_ring.c d3d12_commands.c d3d12_device.c \
                liverpool_to_d3d12.c d3d12_guids.c) $L/encodings/encoding_xxh3.c \
            $L/features/features_cpu.c -o "$OUT/$name" -lvkd3d-utils -lvkd3d
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name"
        # An image: texels written into the upload buffer, copied in and out by the GPU and
        # compared; a level and depth cleared through views and read back
        name=d3d12_image_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -I$L/include libretro/tests/d3d12_image_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_image.c d3d12_stream_buffer.c \
                d3d12_descriptors.c d3d12_ring.c d3d12_commands.c d3d12_device.c \
                liverpool_to_d3d12.c d3d12_guids.c) $L/encodings/encoding_xxh3.c \
            $L/features/features_cpu.c -o "$OUT/$name" -lvkd3d-utils -lvkd3d
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" 2>/dev/null
        # What draws read that stands still, with a game writing beside it: every byte handed
        # out as unchanged copied back and compared
        name=d3d12_still_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -isystem $L/include libretro/tests/d3d12_still_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_still.c d3d12_commands.c \
                d3d12_device.c d3d12_stream_buffer.c d3d12_ring.c d3d12_guids.c) \
            -o "$OUT/$name" -lvkd3d-utils -lvkd3d
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" 2>/dev/null
        # The table of pipelines and the record one is kept in between runs: no device
        name=d3d12_pipeline_cache_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -I$L/include libretro/tests/d3d12_pipeline_cache_test.c \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_pipeline_cache.c \
                d3d12_pipeline.c liverpool_to_d3d12.c d3d12_guids.c) src/common/u64_map.c \
            $L/encodings/encoding_xxh3.c $L/features/features_cpu.c -o "$OUT/$name" \
            -lvkd3d-utils -lvkd3d
        "$OUT/$name"
        # And the emulated GPU's registers as Direct3D 12 says them: tables and whole
        # states, no device (the headers are what it needs)
        name=liverpool_to_d3d12_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -I$L/include libretro/tests/liverpool_to_d3d12_test.c \
            src/video_core/renderer_d3d12/liverpool_to_d3d12.c -o "$OUT/$name"
        "$OUT/$name"
        # A draw as that renderer takes it, from the registers and descriptors: no device
        name=d3d12_describe_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -isystem externals/spirv-headers/include \
            -Isrc -isystem $L/include libretro/tests/d3d12_describe_test.c \
            src/video_core/renderer_d3d12/d3d12_describe.c \
            src/video_core/renderer_d3d12/liverpool_to_d3d12.c \
            $(printf 'src/video_core/amdgpu/%s ' viewports.c targets.c data_format.c tiling.c \
                image_layout.c depth_stencil.c graphics_key.c blend.c sample_locs.c \
                known_dispatch.c draw_packets.c reg_blocks.c) \
            src/video_core/texture_cache/image_shape.c \
            src/video_core/texture_cache/host_compatibility.c \
            src/video_core/renderer_vulkan/liverpool_vk.c -lm -o "$OUT/$name"
        "$OUT/$name"
        # Compute shaders with every operation that is more than one of DXIL's, and memory
        # their threads share: translated here for the validator below, and run by the
        # wine rig, where what they give is checked
        name=dxil_compute_test-$(echo $san | tr , -)
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san \
            -isystem /usr/include/vkd3d -isystem externals/vulkan-headers/include \
            -Isrc -I$L/include libretro/tests/dxil_compute_test.c \
            $(printf 'src/shader_recompiler/backend/dxil/%s ' dxil_emit.c dxil_hull.c \
                dxil_ir_file.c dxil_shader.c dxil_parts.c dxil_module.c dxil_container.c dxil_bitstream.c) \
            $(printf 'src/video_core/renderer_d3d12/%s ' d3d12_pipeline.c liverpool_to_d3d12.c \
                d3d12_device.c d3d12_guids.c) -o "$OUT/$name" -lvkd3d-utils -lvkd3d -lm
        mkdir -p "$OUT/dxil_compute"
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" "$OUT/dxil_compute"
    else
        echo "d3d12_device_test: skipped, no vkd3d headers on this machine"
    fi
    # DXIL: the core's text dump of a program read back and translated (tools/dxil_ir_text.c,
    # the tool a game's dumped shaders are run through), on a sample in the dump's form
    name=dxil_ir_text-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -I$L/include tools/dxil_ir_text.c \
        $(printf 'src/shader_recompiler/backend/dxil/%s ' dxil_emit.c dxil_hull.c dxil_ir_file.c \
            dxil_shader.c dxil_parts.c dxil_module.c dxil_container.c dxil_bitstream.c) \
        -o "$OUT/$name"
    ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" fs libretro/tests/dxil_ir_text_sample.irprogram.txt \
        libretro/tests/dxil_ir_text_sample.asl.txt "$OUT/dxil_emit/text_sample_ps.dxil" |
        grep -q '^ok ' || { echo "dxil_ir_text: the sample is not translated"; exit 1; }
    if [ -n "$dxil_spirv" ]; then
        "$dxil_spirv" "$OUT/dxil_emit/text_sample_ps.dxil" --glsl --validate \
            > "$OUT/dxil_emit/text_sample_ps.glsl"
        for line in \
            'TEXCOORD_1.x * 0.015625;' \
            '< gl_FragCoord.y)' \
            ') << 1u);' \
            '= 2.0;' \
            'SV_Target.y = TEXCOORD_1.x;'; do
            grep -qF -- "$line" "$OUT/dxil_emit/text_sample_ps.glsl" ||
                { echo "dxil_ir_text: dxil-spirv does not give: $line"; exit 1; }
        done
    fi
    # And the program itself as the core writes it (dxil_ir_file.c): the tool makes of the
    # file the shader the test made of the program
    for shader in reads_ps lowered_ps asked_ps written_ps written_vs widths_ps lanes_ps \
        stores_ps threads_cs strip_gs atomics_cs loop_vs first_hs every_hs worked_out_hs line_ds; do
        ASAN_OPTIONS=detect_leaks=0 "$OUT/$name" flat "$OUT/dxil_emit/$shader.irflat.bin" \
            "$OUT/dxil_emit/$shader.flat.dxil" | grep -q '^ok ' ||
            { echo "dxil_ir_text: $shader.irflat.bin is not translated"; exit 1; }
        cmp -s "$OUT/dxil_emit/$shader.dxil" "$OUT/dxil_emit/$shader.flat.dxil" ||
            { echo "dxil_ir_text: $shader.irflat.bin does not make the test's shader"; exit 1; }
    done
    echo "dxil_ir_text: the sample is read and translated, and flat programs make the same shaders"
    # And through Microsoft's validator, where DXIL_VALIDATOR names its library (libdxil.so
    # of DirectXShaderCompiler): the module by DXIL's rules, every part of the container
    # against the one the validator makes from the module, and the digest against its own
    if [ -n "${DXIL_VALIDATOR:-}" ]; then
        build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
            -Wno-long-long tools/dxil_validate.c -o "$OUT/dxil_validate" -ldl
        "$OUT/dxil_validate" "$DXIL_VALIDATOR" "$OUT/dxil_shader/fullscreen_vs.dxil" \
            "$OUT/dxil_rect/rect_gs.dxil" "$OUT/dxil_rect/missing_gs.dxil" \
            "$OUT/dxil_rect/position_gs.dxil" "$OUT/dxil_rect/changed_vs.dxil" \
            "$OUT/dxil_rect/changed_part_vs.dxil" \
            "$OUT/dxil_shader/colour_ps.dxil" "$OUT/dxil_emit/branch_ps.dxil" \
            "$OUT/dxil_emit/loop_vs.dxil" "$OUT/dxil_emit/buffers_ps.dxil" \
            "$OUT/dxil_emit/weights_ps.dxil" "$OUT/dxil_emit/samples_ps.dxil" \
            "$OUT/dxil_emit/reads_ps.dxil" "$OUT/dxil_emit/lowered_ps.dxil" \
            "$OUT/dxil_emit/asked_ps.dxil" "$OUT/dxil_emit/written_ps.dxil" \
            "$OUT/dxil_emit/written_vs.dxil" "$OUT/dxil_emit/widths_ps.dxil" \
            "$OUT/dxil_emit/lanes_ps.dxil" "$OUT/dxil_emit/stores_ps.dxil" \
            "$OUT/dxil_emit/threads_cs.dxil" "$OUT/dxil_emit/strip_gs.dxil" \
            "$OUT/dxil_emit/atomics_cs.dxil" "$OUT/dxil_emit/first_hs.dxil" \
            "$OUT/dxil_emit/every_hs.dxil" "$OUT/dxil_emit/worked_out_hs.dxil" \
            "$OUT/dxil_emit/line_ds.dxil" \
            "$OUT/dxil_emit/extras_ps.dxil" "$OUT/dxil_emit/extras_no_stencil_ps.dxil" \
            "$OUT/dxil_emit/rasterizer_vs.dxil" "$OUT/dxil_emit/rasterizer_gs.dxil" \
            "$OUT/dxil_emit/stored_vs.dxil" \
            "$OUT/dxil_rect/missing_line_gs.dxil" "$OUT/dxil_rect/missing_point_gs.dxil" \
            "$OUT/dxil_rect/distances_gs.dxil" \
            "$OUT/dxil_emit/text_sample_ps.dxil"
        [ ! -d "$OUT/d3d12_passes" ] ||
            "$OUT/dxil_validate" "$DXIL_VALIDATOR" "$OUT"/d3d12_passes/*.dxil
        for shader in operations shared ballot doubles; do
            [ ! -f "$OUT/dxil_compute/${shader}_cs.dxil" ] ||
                "$OUT/dxil_validate" "$DXIL_VALIDATOR" "$OUT/dxil_compute/${shader}_cs.dxil"
        done
    fi
    # The driver's kept pipeline cache: whose it is, read from its header
    name=pipeline_cache_blob_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc libretro/tests/pipeline_cache_blob_test.c \
        src/video_core/renderer_vulkan/pipeline_cache_blob.c -o "$OUT/$name"
    "$OUT/$name"
    # The x86-64 encoder: each form the core writes, against the bytes Xbyak wrote for it; guest
    # instructions relocated as Zydis's encoder relocated them
    name=x64_emit_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc libretro/tests/x64_emit_test.c \
        src/common/x64_emit.c src/common/x64_decode.c -o "$OUT/$name"
    "$OUT/$name"
    # The x86-64 decoder: lengths, displacements and immediates as Zydis decoded them
    name=x64_decode_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc libretro/tests/x64_decode_test.c \
        src/common/x64_decode.c -o "$OUT/$name"
    "$OUT/$name"
    # The console's shader code decoded, and its control flow graph: as the C++ before had them
    name=gcn_decode_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -Wframe-larger-than=4096 -fno-omit-frame-pointer -fsanitize=$san -Isrc \
        -isystem libretro/libretro-common/include libretro/tests/gcn_decode_test.c \
        src/shader_recompiler/frontend/gcn_cfg.c src/shader_recompiler/frontend/gcn_decode.c \
        src/shader_recompiler/frontend/gcn_format.c src/common/enum_names.c -o "$OUT/$name"
    "$OUT/$name"
    # The walker of a shader's tables, run on made-up ones
    name=srt_program_test-$(echo $san | tr , -)
    build $CC -std=gnu89 -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc \
        -isystem libretro/libretro-common/include libretro/tests/srt_program_test.c \
        src/shader_recompiler/ir/passes/srt_program.c src/shader_recompiler/ir/passes/srt_walkers.c \
        src/common/x64_emit.c src/common/x64_decode.c $L/encodings/encoding_xxh3.c $L/rthreads/rthreads.c \
        $L/features/features_cpu.c -o "$OUT/$name" -lpthread
    "$OUT/$name"
    # The pass around it, on a small program, with the walkers all shaders share
    name=flatten_user_data_test-$(echo $san | tr , -)
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc \
        -isystem libretro/libretro-common/include libretro/tests/flatten_user_data_test.c \
        src/shader_recompiler/ir/passes/flatten_user_data.c \
        src/shader_recompiler/ir/passes/user_data.c src/shader_recompiler/ir/passes/srt_program.c \
        src/shader_recompiler/ir/passes/srt_walkers.c src/shader_recompiler/ir/ir_inst.c \
        src/shader_recompiler/ir/ir_block.c src/shader_recompiler/ir/ir_make.c \
        src/shader_recompiler/ir/ir_names.c \
        src/common/run_once.c src/common/x64_emit.c src/common/x64_decode.c \
        $L/encodings/encoding_xxh3.c $L/encodings/encoding_utf.c $L/rthreads/rthreads.c \
        $L/rthreads/retro_eventcount.c $L/features/features_cpu.c $L/streams/file_stream.c \
        $L/vfs/vfs_implementation.c $L/file/file_path.c $L/file/file_path_io.c \
        $L/string/stdstring.c $L/string/rstrtod.c $L/time/rtime.c $L/compat/compat_strl.c \
        $L/compat/compat_strcasestr.c $L/compat/fopen_utf8.c -o "$OUT/$name" -lpthread -lm
    "$OUT/$name" "$OUT/walker.txt"
    # All of it: shaders from their words to SPIR-V, what is said of them, and those the compiler
    # thread makes from what a draw saw. In low memory, as a buffer's address has 40 bits
    name=recompiler_test-$(echo $san | tr , -)
    rm -rf "$OUT/recompiler" && mkdir -p "$OUT/recompiler"
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -no-pie -Isrc \
        -isystem libretro/libretro-common/include -isystem externals/spirv-headers/include \
        libretro/tests/recompiler_test.c $(find src/shader_recompiler -name '*.c' | sort) \
        src/common/enum_names.c src/common/run_once.c src/common/x64_emit.c \
        src/common/x64_decode.c \
        $L/encodings/encoding_xxh3.c $L/encodings/encoding_utf.c $L/rthreads/rthreads.c \
        $L/rthreads/retro_eventcount.c $L/features/features_cpu.c $L/streams/file_stream.c \
        $L/vfs/vfs_implementation.c $L/file/file_path.c $L/file/file_path_io.c \
        $L/string/stdstring.c $L/string/rstrtod.c $L/time/rtime.c $L/compat/compat_strl.c \
        $L/compat/compat_strcasestr.c $L/compat/fopen_utf8.c -o "$OUT/$name" -lpthread -lm
    "$OUT/$name" "$OUT/recompiler"
    # The structurizer: shaders run as their graph and as the ifs and loops made of it
    name=gcn_structure_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -Wframe-larger-than=4096 -fno-omit-frame-pointer -fsanitize=$san -Isrc \
        -isystem libretro/libretro-common/include libretro/tests/gcn_structure_test.c \
        src/shader_recompiler/frontend/gcn_structure.c src/shader_recompiler/frontend/gcn_cfg.c \
        src/shader_recompiler/frontend/gcn_decode.c src/shader_recompiler/frontend/gcn_format.c \
        src/shader_recompiler/frontend/gcn_syntax.c src/shader_recompiler/ir/ir_inst.c \
        src/shader_recompiler/ir/ir_block.c src/common/enum_names.c -o "$OUT/$name"
    "$OUT/$name"
    # Fetch shaders: attributes written as code and found again
    name=gcn_fetch_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -Wframe-larger-than=4096 -fno-omit-frame-pointer -fsanitize=$san -Isrc \
        -isystem libretro/libretro-common/include libretro/tests/gcn_fetch_test.c \
        src/shader_recompiler/frontend/gcn_fetch.c src/shader_recompiler/frontend/gcn_decode.c \
        src/shader_recompiler/frontend/gcn_format.c src/common/enum_names.c -o "$OUT/$name"
    "$OUT/$name"
    # The scalar unit's instructions and all operands, run next to a plain console
    name=gcn_scalar_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -isystem libretro/libretro-common/include \
        libretro/tests/gcn_scalar_test.c src/shader_recompiler/frontend/translate/gcn_operands.c \
        src/shader_recompiler/frontend/translate/gcn_scalar.c \
        src/shader_recompiler/frontend/gcn_decode.c src/shader_recompiler/frontend/gcn_format.c \
        src/shader_recompiler/ir/ir_inst.c src/shader_recompiler/ir/ir_block.c \
        src/shader_recompiler/ir/ir_make.c src/shader_recompiler/ir/ir_names.c \
        src/common/enum_names.c $L/compat/compat_strl.c -o "$OUT/$name" -lm
    "$OUT/$name"
    # The vector unit's arithmetic, the same way
    name=gcn_vector_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -Wno-unused-function -fno-omit-frame-pointer -fsanitize=$san -Isrc \
        -isystem libretro/libretro-common/include libretro/tests/gcn_vector_test.c \
        src/shader_recompiler/frontend/translate/gcn_operands.c \
        src/shader_recompiler/frontend/translate/gcn_data_share.c \
        src/shader_recompiler/frontend/translate/gcn_vector.c \
        src/shader_recompiler/frontend/gcn_decode.c src/shader_recompiler/frontend/gcn_format.c \
        src/shader_recompiler/ir/ir_inst.c src/shader_recompiler/ir/ir_block.c \
        src/shader_recompiler/ir/ir_make.c src/shader_recompiler/ir/ir_names.c \
        src/common/enum_names.c $L/compat/compat_strl.c -o "$OUT/$name" -lm
    "$OUT/$name"
    # What a program begins with at every stage, its fetch shader, and which unit does what
    name=gcn_program_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -Wno-unused-function -fno-omit-frame-pointer -fsanitize=$san -Isrc \
        -isystem libretro/libretro-common/include libretro/tests/gcn_program_test.c \
        src/shader_recompiler/frontend/translate/gcn_program.c \
        src/shader_recompiler/ir/ir_inst.c src/shader_recompiler/ir/ir_block.c \
        src/shader_recompiler/ir/ir_make.c src/shader_recompiler/ir/ir_names.c \
        src/common/enum_names.c $L/compat/compat_strl.c -o "$OUT/$name" -lm
    "$OUT/$name"
    # What shaders do with memory, images, exports and inputs, each access noted
    name=gcn_memory_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -Wno-unused-function -fno-omit-frame-pointer -fsanitize=$san -Isrc \
        -isystem libretro/libretro-common/include libretro/tests/gcn_memory_test.c \
        src/shader_recompiler/frontend/translate/gcn_operands.c \
        src/shader_recompiler/frontend/translate/gcn_data_share.c \
        src/shader_recompiler/frontend/translate/gcn_memory.c \
        src/shader_recompiler/frontend/translate/gcn_export.c \
        src/shader_recompiler/frontend/gcn_decode.c src/shader_recompiler/frontend/gcn_format.c \
        src/shader_recompiler/ir/ir_inst.c src/shader_recompiler/ir/ir_block.c \
        src/shader_recompiler/ir/ir_make.c src/shader_recompiler/ir/ir_names.c \
        src/common/enum_names.c $L/compat/compat_strl.c -o "$OUT/$name" -lm
    "$OUT/$name"
    # The recompiler's instructions with their uses, and the folding of constants
    name=ir_inst_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -isystem libretro/libretro-common/include \
        libretro/tests/ir_inst_test.c src/shader_recompiler/ir/ir_inst.c \
        src/shader_recompiler/ir/passes/fold_constants.c -o "$OUT/$name"
    "$OUT/$name"
    # The recompiler's passes around values made once: made-up programs run before and after each
    name=ir_passes_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -isystem libretro/libretro-common/include \
        libretro/tests/ir_passes_test.c src/shader_recompiler/ir/ir_inst.c \
        src/shader_recompiler/ir/ir_block.c src/shader_recompiler/ir/passes/dead_code.c \
        src/shader_recompiler/ir/passes/inverse_ballot.c \
        src/shader_recompiler/ir/passes/phi_simplification.c \
        src/shader_recompiler/ir/passes/ssa_registers.c \
        src/shader_recompiler/ir/passes/ssa_rewrite.c -o "$OUT/$name"
    "$OUT/$name"
    # Instructions made by what they are given, programs written out and laid flat
    name=ir_make_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -isystem libretro/libretro-common/include \
        libretro/tests/ir_make_test.c src/shader_recompiler/ir/ir_inst.c \
        src/shader_recompiler/ir/ir_block.c src/shader_recompiler/ir/ir_make.c \
        src/shader_recompiler/ir/ir_names.c src/shader_recompiler/ir/ir_text.c \
        src/shader_recompiler/backend/dxil/dxil_flatten.c \
        src/shader_recompiler/backend/dxil/dxil_emit.c src/shader_recompiler/backend/dxil/dxil_module.c \
        src/shader_recompiler/backend/dxil/dxil_hull.c src/shader_recompiler/backend/dxil/dxil_ir_file.c \
        src/shader_recompiler/backend/dxil/dxil_bitstream.c \
        src/shader_recompiler/backend/dxil/dxil_container.c \
        src/shader_recompiler/backend/dxil/dxil_parts.c src/shader_recompiler/backend/dxil/dxil_shader.c \
        $L/compat/compat_strl.c -o "$OUT/$name" -lm
    "$OUT/$name"
    # And those that make of its waves, shared memory and doubles what a host has: 64 threads in
    # step, before and after
    name=ir_lower_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -isystem libretro/libretro-common/include \
        libretro/tests/ir_lower_test.c src/shader_recompiler/ir/ir_inst.c \
        src/shader_recompiler/ir/ir_block.c src/shader_recompiler/ir/passes/lanes.c \
        src/shader_recompiler/ir/passes/lower_ops.c \
        src/shader_recompiler/ir/passes/shared_memory.c \
        src/shader_recompiler/ir/passes/ssa_rewrite.c -o "$OUT/$name"
    "$OUT/$name"
    # What it makes of buffers, images and samplers: formats and addresses against plain C, what
    # shaders do to descriptors, the operands of samples
    name=ir_resources_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -isystem libretro/libretro-common/include \
        libretro/tests/ir_resources_test.c src/shader_recompiler/ir/ir_inst.c \
        src/shader_recompiler/ir/ir_block.c src/shader_recompiler/ir/passes/formats.c \
        src/shader_recompiler/ir/passes/resource_args.c \
        src/shader_recompiler/ir/passes/resources.c src/shader_recompiler/ir/passes/usage.c -lm \
        -o "$OUT/$name"
    "$OUT/$name"
    # What of a draw's descriptors decides which code it gets, each bit by itself, and the
    # bindings a shader's resources are given
    name=stage_key_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -Wframe-larger-than=4096 -fno-omit-frame-pointer -fsanitize=$san -Isrc \
        -isystem libretro/libretro-common/include libretro/tests/stage_key_test.c \
        src/shader_recompiler/stage_key.c src/shader_recompiler/ir/ir_inst.c \
        src/shader_recompiler/ir/ir_block.c src/shader_recompiler/ir/ir_names.c \
        src/shader_recompiler/ir/passes/bind_resources.c \
        src/shader_recompiler/ir/passes/formats.c \
        src/shader_recompiler/ir/passes/resource_args.c \
        src/shader_recompiler/ir/passes/resources.c src/shader_recompiler/ir/passes/usage.c \
        libretro/libretro-common/compat/compat_strl.c -lm -o "$OUT/$name"
    "$OUT/$name"
    # What the stages of the pipeline hand on through memory: made-up accesses of a tessellation's
    # held against what they were made for, copy shaders and rings, clip planes
    name=ir_stages_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -fno-omit-frame-pointer -fsanitize=$san -Isrc -isystem libretro/libretro-common/include \
        libretro/tests/ir_stages_test.c src/shader_recompiler/ir/ir_inst.c \
        src/shader_recompiler/ir/ir_block.c src/shader_recompiler/ir/passes/clipping.c \
        src/shader_recompiler/ir/passes/fold_constants.c src/shader_recompiler/ir/passes/rings.c \
        src/shader_recompiler/ir/passes/tessellation.c \
        src/shader_recompiler/frontend/copy_shader.c src/shader_recompiler/frontend/gcn_decode.c \
        src/shader_recompiler/frontend/gcn_format.c src/common/enum_names.c -o "$OUT/$name"
    "$OUT/$name"
    # The pipeline cache's pack: records found again, the last of a name, data 8-aligned, a
    # record cut short or changed ending the pack there
    name=blob_pack_test-$(echo $san | tr , -)
    build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -Wno-c99-extensions -fno-omit-frame-pointer -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/blob_pack_test.c src/video_core/blob_pack.c $L/encodings/encoding_xxh3.c \
        $L/features/features_cpu.c -o "$OUT/$name"
    "$OUT/$name"
done
# The Direct3D 12 renderer's tests as Windows programs, on a Direct3D 12 that takes DXIL:
# vkd3d-proton under wine (tools/d3d12_wine_rig.sh). Where a vkd3d-proton release and the
# Windows sysroot are named; a machine without them skips it.
if [ -n "$VKD3D_PROTON_DIR" ] && [ -n "$SHAD_CROSS_TOOLS" ]; then
    # With the shaders the translator's tests made above: a pipeline of each
    tools/d3d12_wine_rig.sh "$OUT/d3d12_wine_rig" "$OUT/dxil_emit"
else
    echo "d3d12_wine_rig: skipped, VKD3D_PROTON_DIR and SHAD_CROSS_TOOLS are not both set"
fi
# The heap on a real device (lavapipe where there is no GPU), with the validation layer when
# it is installed; skipped with no Vulkan
build $CC -std=c89 -O1 -g -Wall -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -Isrc libretro/tests/vk_heap_device_test.c src/video_core/renderer_vulkan/vk_heap.c \
    -o "$OUT/vk_heap_device_test" -ldl
ASAN_OPTIONS=detect_leaks=0 "$OUT/vk_heap_device_test"
# Motion vectors for the frontend's temporal upscaler: which draw of the frame before a draw is
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -fsanitize=address,undefined -Isrc libretro/tests/draw_match_test.c \
    src/video_core/amdgpu/draw_match.c -o "$OUT/draw_match_test"
"$OUT/draw_match_test"
# And which of a frame's depth targets is the picture's
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -fsanitize=address,undefined -Isrc libretro/tests/depth_pick_test.c \
    src/video_core/amdgpu/depth_pick.c -o "$OUT/depth_pick_test"
"$OUT/depth_pick_test"
# The vertices a draw's indices reach, against a plain loop over them, and how long it is kept
build $CC -std=c89 -O2 -g -Wall -Wextra -Wdeclaration-after-statement \
    -fsanitize=address,undefined -Isrc libretro/tests/index_range_test.c \
    src/video_core/amdgpu/index_range.c -o "$OUT/index_range_test"
"$OUT/index_range_test"
# When a set of shared images may go, against a frontend that leaves frames out
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
    -fsanitize=address,undefined -Ilibretro libretro/tests/set_retire_test.c \
    libretro/set_retire.c -o "$OUT/set_retire_test"
"$OUT/set_retire_test"
# What is settled when a game is loaded: the renderer Auto takes, with driver switching off too,
# and the core's folder, one with the old name being renamed with all that is in it
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -c -o "$OUT/user_folder.o" -isystem $L/include libretro/user_folder.c
build $CC -O1 -g -Wall -fsanitize=address,undefined -Ilibretro -I$L/include \
    libretro/tests/start_choices_test.c libretro/user_folder.c libretro/renderer_choice.c \
    $L/streams/file_stream.c $L/vfs/vfs_implementation.c $L/file/file_path.c $L/file/file_path_io.c \
    $L/compat/compat_strl.c $L/compat/fopen_utf8.c $L/encodings/encoding_utf.c \
    $L/string/stdstring.c $L/string/rstrtod.c $L/time/rtime.c -o "$OUT/start_choices_test" -lpthread
rm -rf "$OUT/start_choices"
mkdir "$OUT/start_choices"
"$OUT/start_choices_test" "$OUT/start_choices"
# The core's side of the frontend's temporal upscaler, against a frontend made by the test
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined -Ilibretro -I$L/include \
    libretro/tests/gpu_upscaler_test.c libretro/gpu_upscaler.c -o "$OUT/gpu_upscaler_test" -lm
"$OUT/gpu_upscaler_test"
# The frames handed to the core in the shared memory (libretro/frame_slots.c): claimed slots
# never the newest or held one, the core seeing only whole frames that stay as they are
for san in address,undefined thread; do
    name=frame_slots_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -fsanitize=$san -I$L/include libretro/tests/frame_slots_test.c \
        libretro/frame_slots.c -o "$OUT/$name" -lpthread
    "$OUT/$name"
done
# The game's memory lent to the GPU (buffer_cache/guest_import.c) on a real device: copied
# from, written into where a scattered address space maps it, chunks imported once, as wanted
# or as mapped by threads racing
for san in address,undefined thread; do
    name=guest_import_device_test-$(echo $san | tr , -)
    build $CC -std=c89 -O1 -g -Wall -fsanitize=$san -isystem externals/vulkan-headers/include \
        -Isrc -I$L/include libretro/tests/guest_import_device_test.c \
        src/video_core/buffer_cache/guest_import.c -o "$OUT/$name" -ldl -lpthread
    ASAN_OPTIONS=detect_leaks=0 "$OUT/$name"
done
# The tiling shader on a real device: tiled and detiled texels are the texels they were, and a
# texel with no place in the image is neither read nor written
build $CC -std=c89 -O1 -g -Wall -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -isystem externals/spirv-headers/include -Isrc -I$L/include \
    libretro/tests/tiling_device_test.c src/video_core/amdgpu/detile.c \
    src/video_core/host_shaders/host_spirv.c \
    src/shader_recompiler/backend/spirv/spv_module.c \
    src/shader_recompiler/backend/spirv/spv_positions.c \
    -o "$OUT/tiling_device_test" -ldl
ASAN_OPTIONS=detect_leaks=0 "$OUT/tiling_device_test"
# Where images are in the game's memory, by tile mode, size and format: as the C++ had it
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -Isrc -I$L/include libretro/tests/image_layout_test.c src/video_core/amdgpu/tiling.c \
    src/video_core/amdgpu/image_layout.c src/video_core/amdgpu/data_format.c \
    src/video_core/texture_cache/host_compatibility.c -o "$OUT/image_layout_test"
"$OUT/image_layout_test"
# libretro's analog values to the pad's bytes, rounded, a stick at rest centred
build $CC -std=c89 -O1 -g -Wall -Wno-unused-function -fsanitize=address,undefined \
    libretro/tests/pad_scale_test.c -o "$OUT/pad_scale_test"
"$OUT/pad_scale_test"
# The touchpad's fingers into the pad's two slots
build $CC -std=c89 -pedantic -O1 -g -Wall -fsanitize=address,undefined \
    libretro/tests/touch_track_test.c -o "$OUT/touch_track_test"
# The lock-free pool of free nodes, on four threads
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/node_pool_test.c src/common/node_pool.c $L/rthreads/rthreads.c \
        $L/features/features_cpu.c -o "$OUT/node_pool_test" -lpthread
    "$OUT/node_pool_test"
done
# The recycled memory of the GPU's tasks, made on one thread and ended on another
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/block_pool_test.c src/common/block_pool.c src/common/node_pool.c \
        src/common/mpsc_ring.c $L/rthreads/rthreads.c $L/features/features_cpu.c \
        -o "$OUT/block_pool_test" -lpthread
    ASAN_OPTIONS=detect_leaks=0 "$OUT/block_pool_test"
done
# A game's read of a file into memory the GPU's tracker protects, with a thread that takes
# copies of the pages and protects them all the while: straight into place, nothing missed
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=undefined -Isrc \
    -I$L/include libretro/tests/guest_read_test.c src/common/guest_read.c \
    -o "$OUT/guest_read_test" -lpthread
"$OUT/guest_read_test"
# The game's memory lent to the compiler thread by the mapping that is never protected
build $CC -std=c89 -D_GNU_SOURCE -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc \
    libretro/tests/backing_lend_test.c src/common/backing_lend.c -o "$OUT/backing_lend_test"
ASAN_OPTIONS=handle_segv=0:handle_sigbus=0 "$OUT/backing_lend_test"
# AJM's jobs with their input in several buffers: joined in the instance's memory
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/ajm_batch_test.c src/core/libraries/ajm/ajm_batch.c \
    -o "$OUT/ajm_batch_test"
"$OUT/ajm_batch_test"
# The heap sceLibcMspaceCreate makes in a caller's memory: 200000 allocations, aligned
# allocations, resizes and frees, every block's bytes kept and the heap whole at the end. It has
# no threads of its own (its caller holds the game's mutex), so the address sanitizer only.
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/mspace_heap_test.c src/core/libraries/libc_internal/mspace_heap.c \
    -o "$OUT/mspace_heap_test"
"$OUT/mspace_heap_test"
# The core's own libSceLibcInternal: _Stoul and _Stoll against numbers with their answers, the
# character table and functions against the "C" locale, the string functions, qsort and bsearch
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/libc_internal_str_test.c src/core/libraries/libc_internal/libc_internal_str.c \
    src/core/libraries/libc_internal/libc_internal_math.c \
    src/core/libraries/libc_internal/libc_internal_sort.c \
    src/core/libraries/libc_internal/libc_internal_wchar.c $L/compat/compat_strl.c \
    -o "$OUT/libc_internal_str_test" -lm
"$OUT/libc_internal_str_test"
# Its sscanf (the scan engine on strings; on files in the test after) against strings with their answers, the 80-bit number of a long double, and the
# conversions between strings and wide strings
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/libc_internal_scan_test.c src/core/libraries/libc_internal/libc_internal_scan.c \
    src/core/libraries/libc_internal/libc_internal_wchar.c \
    src/core/libraries/libc_internal/libc_internal_str.c $L/compat/compat_strl.c \
    -o "$OUT/libc_internal_scan_test" -lm
"$OUT/libc_internal_scan_test"
# Its later additions: strftime over every day of 140 years against the host's, the strings
# the console's kernel's C library adds, more of the wide strings and of the math
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/libc_internal_ext_test.c src/core/libraries/libc_internal/libc_internal_str.c \
    src/core/libraries/libc_internal/libc_internal_wchar.c \
    src/core/libraries/libc_internal/libc_internal_time.c \
    src/core/libraries/libc_internal/libc_internal_math.c \
    src/core/libraries/libc_internal/libc_internal_sort.c $L/compat/compat_strl.c \
    -o "$OUT/libc_internal_ext_test" -lm
"$OUT/libc_internal_ext_test"
# Its files read by the character and the line over a file that is memory, asprintf and the
# bounds-checked forms
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -Wno-unused-function -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/libc_internal_io_test.c src/core/libraries/libc_internal/libc_internal_io.c \
    src/core/libraries/libc_internal/libc_internal_scan.c \
    src/core/libraries/libc_internal/libc_internal_printf.c \
    src/core/libraries/libc_internal/libc_internal_str.c \
    src/core/libraries/libc_internal/libc_internal_memory.c \
    src/core/libraries/libc_internal/mspace_heap.c src/common/slot_table.c src/common/pin_gate.c \
    src/common/run_once.c $L/rthreads/rthreads.c $L/rthreads/retro_eventcount.c \
    $L/features/features_cpu.c $L/compat/compat_strl.c -o "$OUT/libc_internal_io_test" -lm -lpthread
"$OUT/libc_internal_io_test"
# Its formatted output against the host's printf: numbers with a fraction, integers, strings
build $CC -std=gnu99 -O1 -g -Wall -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/libc_internal_printf_test.c \
    src/core/libraries/libc_internal/libc_internal_printf.c -o "$OUT/libc_internal_printf_test" -lm
"$OUT/libc_internal_printf_test"
# Its calendar: every day of 800 years both ways, and mktime bringing fields into range
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/libc_internal_time_test.c src/core/libraries/libc_internal/libc_internal_time.c \
    -o "$OUT/libc_internal_time_test"
"$OUT/libc_internal_time_test"
# Its heap and what __cxa_atexit registers: allocations, and each registered function called
# once, newest first, by its module
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/libc_internal_stdlib_test.c src/core/libraries/libc_internal/libc_internal_stdlib.c \
    src/core/libraries/libc_internal/mspace_heap.c src/common/run_once.c $L/rthreads/rthreads.c \
    $L/rthreads/retro_eventcount.c $L/features/features_cpu.c -o "$OUT/libc_internal_stdlib_test" \
    -lpthread
"$OUT/libc_internal_stdlib_test"
# What is done once, where the core had std::call_once: four threads at 2000 of them
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/run_once_test.c src/common/run_once.c $L/rthreads/rthreads.c \
        $L/rthreads/retro_eventcount.c $L/features/features_cpu.c -o "$OUT/run_once_test" \
        -lpthread
    "$OUT/run_once_test"
done
# The service thread that can be asked to stop, where the core had std::jthread: 5000 started,
# stopped as they work or go into their wait, and joined
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/stop_thread_test.c src/common/stop_thread.c $L/rthreads/rthreads.c \
        $L/rthreads/retro_eventcount.c $L/features/features_cpu.c -o "$OUT/stop_thread_test" \
        -lpthread
    "$OUT/stop_thread_test"
done
# The latch that stands where the core had semaphores: every wait woken by its set, four
# threads, 20000 sets each
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/event_latch_test.c src/common/event_latch.c $L/rthreads/rthreads.c \
        $L/rthreads/retro_eventcount.c $L/features/features_cpu.c -o "$OUT/event_latch_test" \
        -lpthread
    "$OUT/event_latch_test"
done
# What the on-screen keyboard stands on: the list of keyboards on screen, on five threads, and
# text between UTF-16 and UTF-8; the text edited where it is as the same edit made of copies
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/ime_support_test.c src/core/libraries/ime/ime_support.c \
        $L/rthreads/rthreads.c $L/rthreads/retro_eventcount.c $L/encodings/encoding_utf.c \
        $L/compat/compat_strl.c $L/features/features_cpu.c -o "$OUT/ime_support_test" -lpthread
    "$OUT/ime_support_test"
done
# What of a free region of the address space can be reserved on Windows's granularity
build $CC -std=c89 -pedantic -Wno-long-long -O1 -g -Wall -Wdeclaration-after-statement \
    -fsanitize=address,undefined -Isrc -I$L/include libretro/tests/reserve_span_test.c \
    src/common/reserve_span.c -o "$OUT/reserve_span_test"
"$OUT/reserve_span_test"
# The object table the network libraries keep their objects in: three threads holding and
# giving back objects while a fourth removes them and puts new ones in; none seen once freed,
# each freed exactly once
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/obj_table_test.c src/common/obj_table.c src/common/run_once.c \
        $L/rthreads/rthreads.c \
        $L/rthreads/retro_eventcount.c $L/features/features_cpu.c -o "$OUT/obj_table_test" -lpthread
    "$OUT/obj_table_test"
done
# The bounded many-to-one queue the keyboard's and the music player's events go through: four
# threads put into a queue too small for them, every item taken once, whole, in each one's order
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/mpsc_ring_test.c src/common/mpsc_ring.c $L/rthreads/rthreads.c \
        -o "$OUT/mpsc_ring_test" -lpthread
    "$OUT/mpsc_ring_test"
done
# A game thread's life: its record collected exactly once, however its end, its detach or join
# and other threads' holds fall; and its name read while another thread renames it
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/thread_life_test.c src/common/thread_life.c $L/rthreads/rthreads.c \
        -o "$OUT/thread_life_test" -lpthread
    "$OUT/thread_life_test"
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/word_name_test.c src/common/word_name.c $L/rthreads/rthreads.c \
        -o "$OUT/word_name_test" -lpthread
    "$OUT/word_name_test"
done
# The game's libc file table: four threads taking and giving back slots of a table too small
# for all, never two in one slot
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/slot_table_test.c src/common/slot_table.c $L/rthreads/rthreads.c \
        -o "$OUT/slot_table_test" -lpthread
    "$OUT/slot_table_test"
done
# The game's stdout and stderr cut into lines, each thread its own buffer
build $CC -std=c89 -pedantic -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/line_buffer_test.c src/common/line_buffer.c \
    -o "$OUT/line_buffer_test"
"$OUT/line_buffer_test"
# The guest rwlocks' word: four threads reading and writing a block through it, never a
# reader beside a writer nor two writers
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/rw_word_test.c src/common/rw_word.c $L/rthreads/rthreads.c \
        -o "$OUT/rw_word_test" -lpthread
    "$OUT/rw_word_test"
done
# libSceAudio3d's ports without a lock: a ring's blocks whole and in order while a third
# thread drops what is queued; objects reserved by four threads while a fifth mixes; the mix's
# sums, stereo and 7.1
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/audio3d_port_test.c src/core/libraries/audio3d/audio3d_port.c \
        $L/rthreads/rthreads.c -o "$OUT/audio3d_port_test" -lpthread
    "$OUT/audio3d_port_test"
done
# The video player's state machine and who starts and stops it, moved by four threads at once:
# its moves the ones it had under a lock, none lost, one thread starting or stopping at a time
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/avplayer_fsm_test.c src/core/libraries/avplayer/avplayer_fsm.c \
        $L/rthreads/rthreads.c -o "$OUT/avplayer_fsm_test" -lpthread
    "$OUT/avplayer_fsm_test"
done
# The gate readers pin the video player's source through while its owner changes it: a reader
# let in never finds it half changed
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/pin_gate_test.c src/common/pin_gate.c $L/rthreads/rthreads.c \
        $L/rthreads/retro_eventcount.c $L/features/features_cpu.c -o "$OUT/pin_gate_test" -lpthread
    "$OUT/pin_gate_test"
done
# The video player's clock: the time into a file from times of the game's, pauses not counted
build $CC -std=c89 -pedantic -Wno-long-long -O1 -g -Wall -Wdeclaration-after-statement \
    -fsanitize=address,undefined -Isrc libretro/tests/avplayer_clock_test.c \
    src/core/libraries/avplayer/avplayer_clock.c -o "$OUT/avplayer_clock_test"
"$OUT/avplayer_clock_test"
# A glyph into a game's surface straight from the face's bitmap, as it was written by way of a
# copy of the bitmap
build $CC -std=c89 -pedantic -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc libretro/tests/font_blit_test.c src/core/libraries/font/font_blit.c \
    -o "$OUT/font_blit_test"
"$OUT/font_blit_test"
# A patch line that halves a number a game carries as text
build $CC -std=c89 -pedantic -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/patch_halve_test.c src/common/patch_halve.c \
    -o "$OUT/patch_halve_test"
"$OUT/patch_halve_test"
# A patch line's value as a formula of the rate picked (common/patch_rate.h)
build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/patch_rate_test.c src/common/patch_rate.c -lm \
    -o "$OUT/patch_rate_test"
"$OUT/patch_rate_test"
# Frame notes: the frames written, a run when the game is first shown and after each of two
# loading screens (video_core/renderer_vulkan/frame_notes.h)
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -isystem externals/vulkan-headers/include -Isrc -I$L/include \
    libretro/tests/frame_notes_test.c src/video_core/renderer_vulkan/frame_notes.c \
    src/common/io_stats.c src/core/call_notes.c \
    $L/streams/file_stream.c $L/vfs/vfs_implementation.c $L/file/file_path.c $L/file/file_path_io.c \
    $L/compat/compat_strl.c $L/compat/compat_strcasestr.c $L/string/stdstring.c $L/string/rstrtod.c \
    $L/encodings/encoding_utf.c $L/time/rtime.c $L/file/retro_dirent.c $L/features/features_cpu.c \
    -o "$OUT/frame_notes_test" -lpthread -lm
rm -rf "$OUT/frame_notes_dir" && mkdir -p "$OUT/frame_notes_dir"
"$OUT/frame_notes_test" "$OUT/frame_notes_dir"
# The logs kept of earlier runs: the one before, and the last that ended badly
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/log_keep_test.c src/common/logging/log_keep.c \
    $L/streams/file_stream.c $L/vfs/vfs_implementation.c $L/file/file_path.c $L/file/file_path_io.c \
    $L/compat/compat_strl.c $L/compat/compat_strcasestr.c $L/string/stdstring.c $L/string/rstrtod.c \
    $L/encodings/encoding_utf.c $L/time/rtime.c $L/file/retro_dirent.c $L/features/features_cpu.c \
    -o "$OUT/log_keep_test" -lpthread -lm
rm -rf "$OUT/log_keep_dir" && mkdir -p "$OUT/log_keep_dir"
"$OUT/log_keep_test" "$OUT/log_keep_dir"
# A read at an offset of a stream, positional where the stream has it (common/stream_read_at.h)
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/stream_read_at_test.c \
    $L/streams/file_stream.c $L/vfs/vfs_implementation.c $L/file/file_path.c $L/file/file_path_io.c \
    $L/compat/compat_strl.c $L/compat/compat_strcasestr.c $L/string/stdstring.c $L/string/rstrtod.c \
    $L/encodings/encoding_utf.c $L/time/rtime.c $L/file/retro_dirent.c $L/features/features_cpu.c \
    -o "$OUT/stream_read_at_test" -lpthread -lm
rm -rf "$OUT/stream_read_at_dir" && mkdir -p "$OUT/stream_read_at_dir"
"$OUT/stream_read_at_test" "$OUT/stream_read_at_dir"
# Call notes: the code that counts calls to an imported function is run, and a frame's calls
# are written (core/call_notes.h)
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/call_notes_test.c src/core/call_notes.c \
    $L/streams/file_stream.c $L/vfs/vfs_implementation.c $L/file/file_path.c $L/file/file_path_io.c \
    $L/compat/compat_strl.c $L/compat/compat_strcasestr.c $L/string/stdstring.c $L/string/rstrtod.c \
    $L/encodings/encoding_utf.c $L/time/rtime.c $L/file/retro_dirent.c $L/features/features_cpu.c \
    -o "$OUT/call_notes_test" -lpthread -lm
"$OUT/call_notes_test" "$OUT/call_notes_test.txt"
# A game param's field changed in a BND4 of PARAM files, and Dark Souls III's regulation
# encryption (common/param_patch.h)
build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/param_patch_test.c src/common/param_patch.c \
    src/common/gparam_patch.c src/common/kraken_decode.c $L/encodings/encoding_deflate.c \
    $L/encodings/encoding_crc32.c $L/features/features_cpu.c $L/crypto/crypto.c -lm \
    -o "$OUT/param_patch_test"
"$OUT/param_patch_test"
# A graphics param file's values changed as the game reads it (common/gparam_patch.h)
build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/gparam_patch_test.c src/common/gparam_patch.c \
    src/common/kraken_decode.c $L/encodings/encoding_deflate.c $L/encodings/encoding_crc32.c $L/features/features_cpu.c -lm \
    -o "$OUT/gparam_patch_test"
"$OUT/gparam_patch_test"
# The part of Oodle Kraken FromSoftware's DCX files use, decoded (common/kraken_decode.h)
build $CC -std=c89 -pedantic -Wno-long-long -O1 -g -Wall -Wdeclaration-after-statement \
    -fsanitize=address,undefined -Isrc -I$L/include libretro/tests/kraken_decode_test.c \
    src/common/kraken_decode.c -o "$OUT/kraken_decode_test"
"$OUT/kraken_decode_test"
# An event script's frame waits made waits in seconds (common/emevd_patch.h)
build $CC -std=c89 -pedantic -Wno-long-long -O1 -g -Wall -Wdeclaration-after-statement \
    -fsanitize=address,undefined -Isrc -I$L/include libretro/tests/emevd_patch_test.c \
    src/common/emevd_patch.c -o "$OUT/emevd_patch_test"
"$OUT/emevd_patch_test"
# Asynchronous shader compilation: a draw is left out only of an image the game drew into the
# frame before
build $CC -std=c89 -pedantic -Wno-long-long -O1 -g -Wall -Wdeclaration-after-statement \
    -fsanitize=address,undefined -Isrc -I$L/include libretro/tests/target_frames_test.c \
    -o "$OUT/target_frames_test"
"$OUT/target_frames_test"
# A compute shader's fill of a depth buffer's stencil plane is a clear of the image's stencil
build $CC -std=c89 -pedantic -Wno-long-long -O1 -g -Wall -Wdeclaration-after-statement \
    -fsanitize=address,undefined -Isrc -I$L/include libretro/tests/stencil_fill_test.c \
    -o "$OUT/stencil_fill_test"
"$OUT/stencil_fill_test"
# A thread that sleeps for nothing over and over while the GPU works is parked on its progress
build $CC -std=c89 -pedantic -Wno-long-long -O1 -g -Wall -Wdeclaration-after-statement \
    -fsanitize=address,undefined -Isrc -I$L/include libretro/tests/spin_park_test.c \
    -o "$OUT/spin_park_test"
"$OUT/spin_park_test"
# A title with no chunk file is wholly installed
build $CC -std=c89 -pedantic -Wno-long-long -O1 -g -Wall -Wdeclaration-after-statement \
    -fsanitize=address,undefined -Isrc -I$L/include libretro/tests/playgo_absent_test.c \
    -o "$OUT/playgo_absent_test"
"$OUT/playgo_absent_test"
# The memory a crash report shows around an address
build $CC -std=c89 -pedantic -Wno-long-long -O1 -g -Wall -Wdeclaration-after-statement \
    -fsanitize=address,undefined -Isrc -I$L/include libretro/tests/hex_dump_test.c \
    src/common/hex_dump.c -o "$OUT/hex_dump_test"
"$OUT/hex_dump_test"
# The Patch Manager's catalog: a game's patches from two repositories
build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/patch_catalog_test.c src/common/patch_catalog.c \
    $L/formats/xml/rxml.c -o "$OUT/patch_catalog_test"
# The console's vblanks from the frontend's frames, at every rate, a stall, a rate change, the
# wrap
build $CC -std=c89 -pedantic -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -Isrc libretro/tests/vblank_clock_test.c src/common/vblank_clock.c -o "$OUT/vblank_clock_test"
"$OUT/vblank_clock_test"
# The runs of mapped memory the GPU thread looks up: lookups, overflow, and three readers
# against a writer republishing as fast as it can (a seqlock: not under ThreadSanitizer)
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined -Isrc \
    -I$L/include libretro/tests/range_runs_test.c src/common/range_runs.c $L/rthreads/rthreads.c \
    $L/features/features_cpu.c -o "$OUT/range_runs_test" -lpthread
"$OUT/range_runs_test"
# The game's time from the frontend's frames: exact over a minute (60 and 59.94), advances
# within a frame and never past it, four threads advancing while frames start
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/game_clock_test.c src/common/game_clock.c $L/rthreads/rthreads.c \
        $L/rthreads/retro_eventcount.c \
        $L/features/features_cpu.c -o "$OUT/game_clock_test" -lpthread
    "$OUT/game_clock_test"
done
# A thread ended from anywhere in it, as a guest thread by pthread_exit: 2000 of them,
# released while running
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/host_thread_test.c src/common/host_thread.c $L/rthreads/rthreads.c \
        $L/features/features_cpu.c -o "$OUT/host_thread_test" -lpthread
    "$OUT/host_thread_test"
done
# The same on aarch64, where the jump out is the C library's (clang has no __builtin_setjmp
# there), under qemu when it and an aarch64 compiler are installed
if command -v qemu-aarch64 >/dev/null 2>&1 && command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
    for cc in aarch64-linux-gnu-gcc "$CC --target=aarch64-linux-gnu"; do
        $cc -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -Isrc -I$L/include \
            libretro/tests/host_thread_test.c src/common/host_thread.c $L/rthreads/rthreads.c \
            $L/features/features_cpu.c $L/compat/compat_strl.c -static \
            -o "$OUT/host_thread_test-aarch64" -lpthread
        qemu-aarch64 "$OUT/host_thread_test-aarch64"
    done
    # Walkers run without x86-64, and their reads through bad pointers
    aarch64-linux-gnu-gcc -std=gnu89 -O2 -g -Wall -Wdeclaration-after-statement -Isrc -I$L/include \
        libretro/tests/srt_program_test.c src/shader_recompiler/ir/passes/srt_program.c \
        src/shader_recompiler/ir/passes/srt_walkers.c src/common/x64_emit.c src/common/x64_decode.c \
        $L/encodings/encoding_xxh3.c $L/rthreads/rthreads.c $L/features/features_cpu.c $L/compat/compat_strl.c -static \
        -o "$OUT/srt_program_test-aarch64" -lpthread
    qemu-aarch64 "$OUT/srt_program_test-aarch64"
fi
# A thread's name, its own, on four threads
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/thread_name_test.c src/common/thread_name.c $L/rthreads/rthreads.c \
        $L/features/features_cpu.c -o "$OUT/thread_name_test" -lpthread
    "$OUT/thread_name_test"
done
"$OUT/patch_catalog_test"
"$OUT/touch_track_test"
# The music player's block decoder, on a sine made by ffmpeg in each format it plays (an MP3
# with its tag frame and one without); skipped with no ffmpeg
build $CC -std=c89 -D_POSIX_C_SOURCE=200809L -DHAVE_RAAC -O1 -g -Wall -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/audio_stream_test.c src/common/audio_stream.c \
    $L/formats/mp3/rmp3.c $L/formats/flac/rflac.c $L/formats/aac/raac.c \
    $L/formats/mp4/rmp4_audio.c $L/formats/mp4/rmp4.c $L/features/features_cpu.c \
    -o "$OUT/audio_stream_test" -lm
if command -v ffmpeg >/dev/null 2>&1; then
    sine="sine=frequency=440:duration=7"
    ffmpeg -loglevel error -y -f lavfi -i "$sine:sample_rate=44100" -ac 2 -sample_fmt s32 \
        -c:a flac "$OUT/sine.flac"
    ffmpeg -loglevel error -y -f lavfi -i "$sine:sample_rate=44100" -ac 2 -c:a libmp3lame \
        -b:a 192k "$OUT/sine.mp3"
    ffmpeg -loglevel error -y -f lavfi -i "$sine:sample_rate=32000" -ac 1 -c:a libmp3lame \
        -write_xing 0 "$OUT/sine_notag.mp3"
    ffmpeg -loglevel error -y -f lavfi -i "$sine:sample_rate=48000" -ac 2 -c:a aac -b:a 160k \
        -f adts "$OUT/sine.aac"
    ffmpeg -loglevel error -y -f lavfi -i "$sine:sample_rate=48000" -ac 1 -c:a aac \
        "$OUT/sine.m4a"
    # 22.05 kHz AAC: decoded at twice the rate, as HE-AAC (SBR)
    ffmpeg -loglevel error -y -f lavfi -i "$sine:sample_rate=22050" -ac 2 -c:a aac \
        -f adts "$OUT/sine_sbr.aac"
    ffmpeg -loglevel error -y -f lavfi -i "$sine:sample_rate=22050" -ac 2 -c:a aac \
        "$OUT/sine_sbr.m4a"
    files="$OUT/sine.flac $OUT/sine.mp3 $OUT/sine_notag.mp3 $OUT/sine.aac $OUT/sine.m4a"
    files="$files $OUT/sine_sbr.aac $OUT/sine_sbr.m4a"
    # A FLAC with a seek table, which seeks take a shortcut through (ffmpeg writes none)
    if command -v flac >/dev/null 2>&1 && command -v metaflac >/dev/null 2>&1; then
        ffmpeg -loglevel error -y -f lavfi -i "$sine:sample_rate=48000" -ac 2 -c:a pcm_s24le \
            -fflags +bitexact "$OUT/sine24.wav"
        flac --silent --force -S- -o "$OUT/sine_seektable.flac" "$OUT/sine24.wav"
        metaflac --add-seekpoint=20x "$OUT/sine_seektable.flac"
        files="$files $OUT/sine_seektable.flac"
    fi
    "$OUT/audio_stream_test" $files
else
    "$OUT/audio_stream_test"
fi
# Ten-bit frames read back, put in libretro's order for HDR10
build $CC -std=c89 -pedantic -O1 -g -Wall -fsanitize=address,undefined \
    libretro/tests/pixel_order_test.c -o "$OUT/pixel_order_test"
"$OUT/pixel_order_test"
"$OUT/pad_scale_test"
# Copy GPU Buffers' room: a frame's copies are kept until the GPU thread is done with them
build $CC -std=c89 -O1 -g -Wall -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/cmd_copy_ring_test.c src/video_core/amdgpu/cmd_copy_ring.c \
    -o "$OUT/cmd_copy_ring_test"
"$OUT/cmd_copy_ring_test"
# The game's sample position registers as positions
build $CC -std=c89 -O1 -g -Wall -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/sample_locs_test.c src/video_core/amdgpu/sample_locs.c -o "$OUT/sample_locs_test"
"$OUT/sample_locs_test"
# The viewports and scissors a draw has, from the registers: what both renderers set
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wno-long-long -fsanitize=address,undefined \
    -Isrc libretro/tests/viewports_test.c src/video_core/amdgpu/viewports.c \
    -o "$OUT/viewports_test"
"$OUT/viewports_test"
# The stretches of memory a draw's vertex attributes are in
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wno-long-long -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/vertex_ranges_test.c src/video_core/amdgpu/vertex_ranges.c \
    -o "$OUT/vertex_ranges_test"
"$OUT/vertex_ranges_test"
# Compute shaders that clear, fill or copy targets as memory
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined -isystem externals/spirv-headers/include \
    -Isrc -I$L/include libretro/tests/known_dispatch_test.c \
    src/video_core/amdgpu/known_dispatch.c src/video_core/amdgpu/data_format.c \
    -lm -o "$OUT/known_dispatch_test"
"$OUT/known_dispatch_test"
# The stencil test and the depth bias on a host, against the console's
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined \
    -Isrc -I$L/include libretro/tests/depth_stencil_test.c src/video_core/amdgpu/depth_stencil.c \
    -lm -o "$OUT/depth_stencil_test"
"$OUT/depth_stencil_test"
# What the registers say of a shader's stage: as the C++ had it
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined \
    -isystem externals/vulkan-headers/include -isystem externals/spirv-headers/include \
    -Isrc -I$L/include libretro/tests/stage_registers_test.c \
    src/video_core/amdgpu/stage_registers.c src/shader_recompiler/gcn_runtime_info.c \
    -lm -o "$OUT/stage_registers_test"
"$OUT/stage_registers_test"
# A graphics pipeline's key: as the C++ had it, and where the shader compiler looks for it
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined \
    -isystem externals/vulkan-headers/include -isystem externals/spirv-headers/include \
    -Isrc -I$L/include libretro/tests/graphics_key_test.c \
    src/video_core/amdgpu/graphics_key.c src/video_core/amdgpu/blend.c \
    src/video_core/amdgpu/targets.c src/video_core/amdgpu/sample_locs.c \
    src/video_core/amdgpu/data_format.c src/video_core/renderer_vulkan/liverpool_vk.c \
    -lm -o "$OUT/graphics_key_test"
"$OUT/graphics_key_test"
# A target's blend on a host, against the console's in numbers
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined \
    -isystem externals/vulkan-headers/include -Isrc -I$L/include libretro/tests/blend_test.c \
    src/video_core/amdgpu/blend.c src/video_core/renderer_vulkan/liverpool_vk.c \
    -lm -o "$OUT/blend_test"
"$OUT/blend_test"
# What is set for draws one after another: that the command buffer has it, and nothing twice
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined \
    -isystem externals/vulkan-headers/include -Isrc -isystem $L/include \
    libretro/tests/vk_draw_state_test.c src/video_core/renderer_vulkan/vk_draw_state.c \
    src/video_core/renderer_vulkan/liverpool_vk.c src/video_core/amdgpu/depth_stencil.c \
    -lm -o "$OUT/vk_draw_state_test"
"$OUT/vk_draw_state_test"
# A render pass as Vulkan is told it, and which draws go on in one
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined \
    -isystem externals/vulkan-headers/include -Isrc -I$L/include \
    libretro/tests/vk_pass_test.c src/video_core/renderer_vulkan/vk_pass.c \
    -o "$OUT/vk_pass_test"
"$OUT/vk_pass_test"
# The GPU's texture detail statistics, which a game streams its textures by
build $CC -std=c89 -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/lod_stats_test.c src/video_core/amdgpu/lod_stats.c -o "$OUT/lod_stats_test"
"$OUT/lod_stats_test"
# The windows a game has lately read back from the GPU, which one wait for it brings along
build $CC -std=c89 -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/hot_windows_test.c src/video_core/buffer_cache/hot_windows.c -o "$OUT/hot_windows_test"
"$OUT/hot_windows_test"
# The pages the CPU and the GPU have written, the bytes the GPU has, and the buffers over the game's
# memory, each against a model of it with an entry a page or a byte
build $CC -std=c89 -O2 -g -Wall -Wextra -Wno-long-long -fsanitize=address,undefined -Isrc \
    -DHAVE_THREADS -I$L/include libretro/tests/written_pages_test.c src/common/combine.c \
    src/video_core/buffer_cache/written_pages.c src/video_core/buffer_cache/address_set.c \
    src/video_core/buffer_cache/arena_table.c $COMMON -o "$OUT/written_pages_test" -lpthread
"$OUT/written_pages_test"
# The memory of those buffers, what is uploaded into them, and what of them is still to land in the
# game's memory while another thread looks and ends it
for san in address,undefined thread; do
    build $CC -std=c89 -O2 -g -Wall -Wextra -Wno-long-long -fsanitize=$san -Isrc -DHAVE_THREADS \
        -I$L/include -isystem externals/vulkan-headers/include \
        libretro/tests/arena_uploads_test.c src/common/combine.c \
        $(printf 'src/video_core/buffer_cache/%s.c ' written_pages address_set arena_blocks \
            copy_list landings uploads write_snapshots) \
        $COMMON -o "$OUT/arena_uploads_test_${san%,*}" -lpthread
    "$OUT/arena_uploads_test_${san%,*}"
done
# Images let go for want of video memory once the game's memory has them, waiting for nothing
build $CC -std=c89 -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/evictions_test.c src/video_core/texture_cache/evictions.c -o "$OUT/evictions_test"
"$OUT/evictions_test"
# Uploads put ahead of a submission's commands where none of them used the memory
build $CC -std=c89 -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/early_use_test.c src/video_core/renderer_vulkan/early_use.c -o "$OUT/early_use_test"
"$OUT/early_use_test"
# What the Direct3D 12 renderer has at an address, beside a look at every one of them
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -fsanitize=address,undefined -Isrc -I$L/include libretro/tests/d3d12_lookup_test.c \
    src/video_core/renderer_d3d12/d3d12_lookup.c -o "$OUT/d3d12_lookup_test"
"$OUT/d3d12_lookup_test"
# What two images in the same memory of the game are to each other: as the C++ had it
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -Isrc -I$L/include libretro/tests/image_shape_test.c \
    src/video_core/texture_cache/image_shape.c src/video_core/texture_cache/host_compatibility.c \
    src/video_core/amdgpu/tiling.c src/video_core/amdgpu/image_layout.c \
    src/video_core/amdgpu/data_format.c src/video_core/amdgpu/targets.c \
    src/video_core/renderer_vulkan/liverpool_vk.c -isystem externals/spirv-headers/include -lm \
    -o "$OUT/image_shape_test"
"$OUT/image_shape_test"
# What is done about the images in the memory of one that is asked for, and what is beside targets
build $CC -std=c89 -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -Isrc -I$L/include libretro/tests/image_find_test.c \
    src/video_core/texture_cache/image_find.c src/video_core/texture_cache/surface_metas.c \
    src/video_core/texture_cache/image_shape.c src/video_core/texture_cache/host_compatibility.c \
    src/video_core/amdgpu/tiling.c src/video_core/amdgpu/image_layout.c src/common/u64_map.c \
    src/video_core/amdgpu/data_format.c src/video_core/amdgpu/targets.c \
    src/video_core/renderer_vulkan/liverpool_vk.c -isystem externals/spirv-headers/include -lm \
    -o "$OUT/image_find_test"
"$OUT/image_find_test"
# What target registers and texture descriptors describe, fast clears, and Vulkan's values
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -isystem externals/spirv-headers/include -Isrc -I$L/include libretro/tests/targets_test.c \
    src/video_core/texture_cache/image_shape.c src/video_core/texture_cache/host_compatibility.c \
    src/video_core/amdgpu/tiling.c src/video_core/amdgpu/image_layout.c \
    src/video_core/amdgpu/data_format.c src/video_core/amdgpu/targets.c \
    src/video_core/renderer_vulkan/liverpool_vk.c -lm -o "$OUT/targets_test"
"$OUT/targets_test"
# How images are looked at, and samplers, for Vulkan
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -isystem externals/spirv-headers/include -Isrc -I$L/include libretro/tests/view_shape_test.c \
    src/video_core/texture_cache/view_shape.c src/video_core/amdgpu/data_format.c \
    src/video_core/amdgpu/targets.c src/video_core/renderer_vulkan/liverpool_vk.c -lm \
    -o "$OUT/view_shape_test"
"$OUT/view_shape_test"
# The barriers of images, against a plain model of them, and what Vulkan is asked for to hold one
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -isystem externals/spirv-headers/include -Isrc -I$L/include \
    libretro/tests/image_states_test.c src/video_core/texture_cache/image_states.c \
    src/video_core/texture_cache/image_ask.c -o "$OUT/image_states_test"
"$OUT/image_states_test"
# What an image is in for all that a draw has it for
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -isystem externals/spirv-headers/include -Isrc -I$L/include \
    libretro/tests/image_uses_test.c src/video_core/texture_cache/image_uses.c \
    src/video_core/texture_cache/image_states.c -o "$OUT/image_uses_test"
"$OUT/image_uses_test"
# Which images are where, with threads that look while they come and go, and what was asked for
# before; once more with the tool that finds races
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
        -DHAVE_THREADS -fsanitize=$san -isystem externals/vulkan-headers/include \
        -isystem externals/spirv-headers/include -Isrc -isystem $L/include \
        libretro/tests/image_places_test.c \
        src/video_core/texture_cache/image_asked.c $L/rthreads/rthreads.c -lpthread \
        -o "$OUT/image_places_test_${san%,*}"
    "$OUT/image_places_test_${san%,*}"
done
# What the CPU writes of an image is seen, by one thread and with one that writes while another
# uploads
for san in address,undefined thread; do
    build $CC -std=c89 -O2 -g -Wall -Wextra -Wno-long-long -fsanitize=$san -DHAVE_THREADS -Isrc \
        -I$L/include libretro/tests/image_watch_test.c src/common/combine.c \
        src/video_core/texture_cache/image_watch.c $COMMON \
        -o "$OUT/image_watch_test_${san%,*}" -lpthread
    "$OUT/image_watch_test_${san%,*}"
done
# When images that are not used are let go, and a game played with that
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -fsanitize=address,undefined -Isrc -I$L/include libretro/tests/image_budget_test.c \
    src/video_core/texture_cache/image_budget.c -o "$OUT/image_budget_test"
"$OUT/image_budget_test"
# The regions images are copied by, over random pairs of them
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -Wno-c99-extensions -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -isystem externals/spirv-headers/include -Isrc -I$L/include \
    libretro/tests/image_copies_test.c src/video_core/texture_cache/image_copies.c \
    src/video_core/renderer_vulkan/vk_format_traits.c -o "$OUT/image_copies_test"
"$OUT/image_copies_test"
# What was read and written since the last barrier, against a byte for every place
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -fsanitize=address,undefined -Isrc -I$L/include libretro/tests/buffer_uses_test.c \
    src/video_core/renderer_vulkan/buffer_uses.c -o "$OUT/buffer_uses_test"
"$OUT/buffer_uses_test"
# The descriptions worked out from textures' T#s, kept by the T#
build $CC -std=c89 -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/info_memo_test.c src/video_core/texture_cache/info_memo.c -o "$OUT/info_memo_test"
"$OUT/info_memo_test"
# The register blocks the draw pipe hands to its second thread
build $CC -std=c89 -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/reg_blocks_test.c src/video_core/amdgpu/reg_blocks.c -o "$OUT/reg_blocks_test"
"$OUT/reg_blocks_test"
# The registers a console starts with
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/registers_test.c src/video_core/amdgpu/registers.c -o "$OUT/registers_test"
"$OUT/registers_test"
# What the packets that draw write into the registers, and that it is marked
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/draw_packets_test.c src/video_core/amdgpu/draw_packets.c \
    src/video_core/amdgpu/reg_blocks.c -o "$OUT/draw_packets_test"
"$OUT/draw_packets_test"
# What the packets that copy memory, wait on it and count in it say
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -fsanitize=address,undefined -Isrc -I$L/include \
    -D_DEFAULT_SOURCE libretro/tests/memory_packets_test.c \
    src/video_core/amdgpu/memory_packets.c \
    -o "$OUT/memory_packets_test"
"$OUT/memory_packets_test"
# What the packets that tell the game how far the GPU has come say
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/event_packets_test.c src/video_core/amdgpu/event_packets.c \
    -o "$OUT/event_packets_test"
"$OUT/event_packets_test"
# The copies a game's copy shader does, in batches, and the ranges they write
build $CC -std=c89 -pedantic -O1 -g -Wall -Wextra -Wdeclaration-after-statement -Wno-long-long \
    -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/copy_dispatch_test.c src/video_core/amdgpu/copy_dispatch.c \
    -o "$OUT/copy_dispatch_test"
"$OUT/copy_dispatch_test"
# The frames drawn into, kept by the target's address, for the draw pipe's first thread
build $CC -std=c89 -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/target_addrs_test.c src/common/target_addrs.c -o "$OUT/target_addrs_test"
"$OUT/target_addrs_test"
# The draw pipe's room for small read-only buffers, and its table of the writes still to be done
build $CC -std=c89 -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/const_ring_test.c src/video_core/buffer_cache/const_ring.c \
    src/video_core/amdgpu/pending_writes.c -o "$OUT/const_ring_test"
"$OUT/const_ring_test"
# The labels the draw pipe's second thread has yet to write, with their values
build $CC -std=c89 -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/pending_labels_test.c src/video_core/amdgpu/pending_labels.c \
    -o "$OUT/pending_labels_test"
"$OUT/pending_labels_test"
# How far the game's submissions may run ahead of its GPU work
build $CC -std=c89 -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/gnm_pacing_test.c src/core/libraries/gnmdriver/gnm_pacing.c \
    -o "$OUT/gnm_pacing_test"
"$OUT/gnm_pacing_test"
# The game's occlusion queries kept as windows of host query slots
build $CC -std=c89 -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined -Isrc -I$L/include \
    libretro/tests/occlusion_book_test.c src/video_core/amdgpu/occlusion_book.c \
    -o "$OUT/occlusion_book_test"
"$OUT/occlusion_book_test"
# The draw pipe's ring between its two threads: packets whole and in order, the ring full, cancelled
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -Isrc -I$L/include \
        libretro/tests/draw_ring_test.c src/video_core/amdgpu/draw_ring.c $L/queues/retro_spsc.c \
        $L/rthreads/retro_eventcount.c $L/rthreads/rthreads.c $L/features/features_cpu.c \
        -o "$OUT/draw_ring_test" -lpthread
    "$OUT/draw_ring_test"
done
# The frames' ten-bit format on a device, and a readback's narrowing of it to XRGB8888
build $CC -std=c89 -O1 -g -Wall -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    libretro/tests/frame_narrow_device_test.c -o "$OUT/frame_narrow_device_test" -ldl
ASAN_OPTIONS=detect_leaks=0 "$OUT/frame_narrow_device_test"
# The depth-to-colour shader on a real device: each sample of a depth buffer's depth and stencil
# comes out as the colour it should
build $CC -std=c89 -O1 -g -Wall -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -isystem externals/spirv-headers/include -Isrc -I$L/include \
    libretro/tests/depth_to_color_device_test.c src/video_core/host_shaders/host_spirv.c \
    src/shader_recompiler/backend/spirv/spv_module.c \
    src/shader_recompiler/backend/spirv/spv_positions.c \
    -o "$OUT/depth_to_color_device_test" -ldl
ASAN_OPTIONS=detect_leaks=0 "$OUT/depth_to_color_device_test"
# The Vulkan renderer's own passes on a device, as it calls them: tiling against the CPU's, the draws
# between depth, colour and samples, the pipelines made ahead and the notes of others
build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -isystem externals/vulkan-headers/include -isystem externals/spirv-headers/include -Isrc \
    -isystem $L/include libretro/tests/vk_helpers_device_test.c \
    src/video_core/renderer_vulkan/vk_helpers.c src/video_core/renderer_vulkan/vk_format_traits.c \
    src/video_core/amdgpu/tiling.c src/video_core/amdgpu/image_layout.c \
    src/video_core/amdgpu/detile.c src/video_core/amdgpu/data_format.c \
    src/video_core/amdgpu/targets.c src/video_core/texture_cache/image_shape.c \
    src/video_core/texture_cache/host_compatibility.c src/video_core/texture_cache/image_copies.c \
    src/video_core/renderer_vulkan/liverpool_vk.c src/video_core/host_shaders/host_spirv.c \
    src/shader_recompiler/backend/spirv/spv_module.c \
    src/shader_recompiler/backend/spirv/spv_positions.c src/common/u64_map.c \
    $L/vulkan/vulkan_symbol_wrapper.c -lm -o "$OUT/vk_helpers_device_test" -ldl
ASAN_OPTIONS=detect_leaks=0 "$OUT/vk_helpers_device_test"
# Motion vectors on a device: a vertex shader that stores its positions as the recompiler's does,
# two frames of it, and the renderer's motion pass (vk_motion.c) over the second's depth; no store outside its run
build $CC -std=c89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -isystem externals/vulkan-headers/include -isystem externals/spirv-headers/include -Isrc \
    -isystem $L/include libretro/tests/motion_device_test.c \
    src/video_core/renderer_vulkan/vk_motion.c src/video_core/host_shaders/host_spirv.c \
    src/shader_recompiler/backend/spirv/spv_module.c \
    src/shader_recompiler/backend/spirv/spv_positions.c $L/vulkan/vulkan_symbol_wrapper.c \
    -o "$OUT/motion_device_test" -ldl
ASAN_OPTIONS=detect_leaks=0 "$OUT/motion_device_test"
# A game's passes over a frame drawn smaller than it takes it to be (spirv_scale.c): compute and
# pixel shaders that count in its pixels read and write the ones in their place
build $CC -std=gnu89 -O1 -g -Wall -Wextra -Wdeclaration-after-statement \
    -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -isystem externals/spirv-headers/include -Isrc -isystem $L/include \
    libretro/tests/scale_device_test.c src/video_core/host_shaders/host_spirv.c \
    $(echo src/shader_recompiler/backend/spirv/spirv_*.c) \
    src/shader_recompiler/backend/spirv/spv_module.c \
    src/shader_recompiler/backend/spirv/spv_positions.c src/shader_recompiler/ir/ir_inst.c \
    src/shader_recompiler/ir/ir_block.c src/shader_recompiler/ir/ir_make.c \
    src/shader_recompiler/ir/ir_names.c src/shader_recompiler/ir/passes/usage.c \
    src/common/enum_names.c $L/compat/compat_strl.c $L/vulkan/vulkan_symbol_wrapper.c \
    -o "$OUT/scale_device_test" -ldl -lm
ASAN_OPTIONS=detect_leaks=0 "$OUT/scale_device_test"
# The output pass on a device: SDR unchanged, PQ for an HDR frontend, a game's HDR passed through
build $CC -std=c89 -O1 -g -Wall -fsanitize=address,undefined -isystem externals/vulkan-headers/include \
    -isystem externals/spirv-headers/include -Isrc -I$L/include \
    libretro/tests/pq_output_device_test.c src/video_core/host_shaders/host_spirv.c \
    src/shader_recompiler/backend/spirv/spv_module.c \
    src/shader_recompiler/backend/spirv/spv_positions.c \
    -o "$OUT/pq_output_device_test" -ldl -lm
ASAN_OPTIONS=detect_leaks=0 "$OUT/pq_output_device_test"
# The vertex capture's report on a capture it makes itself, a mesh of each kind in it
build $CC -std=c89 -pedantic -O1 -g -Wall -Wno-long-long -fsanitize=address,undefined \
    tools/vertex_capture_report.c -o "$OUT/vertex_capture_report" -lm
ASAN_OPTIONS=detect_leaks=0 "$OUT/vertex_capture_report" --selftest
# The pack's measuring tool kept building, and run on a folder of loose blobs it makes into a
# pack: every file a record of it
build $CC -std=gnu89 -O1 -g -Wall -DHAVE_MMAP -fsanitize=address,undefined -Isrc -I$L/include \
    tools/blob_pack_bench.c src/video_core/blob_pack.c $L/encodings/encoding_xxh3.c \
    $L/encodings/encoding_utf.c $L/features/features_cpu.c $L/file/retro_dirent.c \
    $L/file/file_path.c $L/file/file_path_io.c $L/streams/file_stream.c \
    $L/vfs/vfs_implementation.c $L/compat/compat_strl.c $L/compat/compat_strcasestr.c \
    $L/string/stdstring.c $L/string/rstrtod.c $L/time/rtime.c -o "$OUT/blob_pack_bench" \
    -lpthread -lm
rm -rf "$OUT/blob_pack_bench_in" && mkdir -p "$OUT/blob_pack_bench_in"
for i in 1 2 3; do
    printf 'shader %s' $i > "$OUT/blob_pack_bench_in/0x$i.spv"
    printf 'meta %s' $i > "$OUT/blob_pack_bench_in/0x$i.meta"
done
printf 'stamp' > "$OUT/blob_pack_bench_in/build.bin"
ASAN_OPTIONS=detect_leaks=0 "$OUT/blob_pack_bench" "$OUT/blob_pack_bench_in" "$OUT/blob_pack_bench.pack"
# The PM4 parse's measuring tool kept building, and run on a few draws of each shape: it stops
# with 1 unless its parse steps over exactly the packets it wrote and lands their registers
build $CC -std=gnu89 -O1 -g -Wall -fsanitize=address,undefined -I$L/include \
    tools/pm4_parse_bench.c $L/features/features_cpu.c -o "$OUT/pm4_parse_bench"
ASAN_OPTIONS=detect_leaks=0 "$OUT/pm4_parse_bench" 200
# The overlays' library against ImGui: the FPS counter's window, layout and glyphs where ImGui
# put them, the atlas's white texel and baked lines, a notification and a trophy as ImGui drew
# them, their images' slots freed after; the splash decoded on its thread and fitted as the
# presenter's ImGui window fitted it
OVL="src/video_core/overlay/ovl_draw.c src/video_core/overlay/ovl_font.c \
     src/video_core/overlay/ovl_fps.c src/video_core/overlay/ovl_msgdialog.c \
     src/video_core/overlay/ovl_notify.c src/video_core/overlay/ovl_savedialog.c \
     src/video_core/overlay/ovl_profile.c src/video_core/overlay/ovl_commerce.c \
     src/video_core/overlay/ovl_invdialog.c \
     src/video_core/overlay/ovl_shadnet.c src/video_core/overlay/ovl_invite.c \
     src/video_core/overlay/ovl_splash.c src/video_core/overlay/ovl_tex.c \
     src/video_core/overlay/ovl_trophy.c \
     src/video_core/overlay/ovl_ttf.c src/video_core/overlay/ovl_ui.c \
     $L/formats/png/rpng.c $L/formats/image/image_cms.c $L/streams/trans_stream.c \
     $L/streams/trans_stream_deflate.c \
     $L/streams/trans_stream_pipe.c $L/encodings/encoding_deflate.c \
     $L/encodings/encoding_crc32.c $L/features/features_cpu.c $L/rthreads/rthreads.c \
     $L/rthreads/retro_eventcount.c"
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -ffp-contract=off \
    -fsanitize=address,undefined -I. -Isrc -I$L/include libretro/tests/ovl_test.c $OVL \
    -o "$OUT/ovl_test" -lm -lpthread
"$OUT/ovl_test" src/resources/fonts/NotoSans-Regular.ttf
# The overlays drawn on a device by the core's renderer (vk_overlay.c): the FPS counter, a
# notification and a trophy with their images, as the CPU model of them; the images' slots
# free again after
build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=address,undefined \
    -isystem externals/vulkan-headers/include -isystem externals/spirv-headers/include \
    -I. -Isrc -I$L/include libretro/tests/overlay_device_test.c src/video_core/overlay/vk_overlay.c \
    src/video_core/host_shaders/host_spirv.c src/shader_recompiler/backend/spirv/spv_module.c \
    src/shader_recompiler/backend/spirv/spv_positions.c \
    $OVL -o "$OUT/overlay_device_test" -ldl -lm -lpthread
ASAN_OPTIONS=detect_leaks=0 "$OUT/overlay_device_test"
# The overlays' queues from four threads at once while frames are drawn: every notification
# shown once, each thread's in order, every image slot free after
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -I. -Isrc \
        -I$L/include libretro/tests/ovl_queue_test.c $OVL \
        -o "$OUT/ovl_queue_test" -lm -lpthread
    "$OUT/ovl_queue_test"
done
# The message dialog across threads: a game thread opening, changing and closing dialogs, another
# waiting for the emulator's own, the overlay's thread drawing and pressing cross; each finished
# once by one side, every wait returned
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -I. -Isrc \
        -I$L/include libretro/tests/ovl_msgdialog_test.c $OVL \
        -o "$OUT/ovl_msgdialog_test" -lm -lpthread
    "$OUT/ovl_msgdialog_test"
done
# The save data dialog across threads: a game thread building lists of saves with icons where
# the dialog says to, opening them, changing a progress bar, closing some; the overlay's thread
# drawing, pressing, uploading the icons and retiring them; each finished once by one side, a
# save chosen one of its list, every icon cell free after
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -I. -Isrc \
        -I$L/include libretro/tests/ovl_savedialog_test.c $OVL \
        -o "$OUT/ovl_savedialog_test" -lm -lpthread
    "$OUT/ovl_savedialog_test"
done
# The profile dialog across threads: a game thread opening dialogs and closing some, the
# overlay's thread drawing and pressing cross; each finished once by one side
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -I. -Isrc \
        -I$L/include libretro/tests/ovl_profile_test.c $OVL \
        -o "$OUT/ovl_profile_test" -lm -lpthread
    "$OUT/ovl_profile_test"
done
# The store's dialog and icon across threads: a game thread opening dialogs in every mode,
# closing some, moving the icon; the overlay's thread drawing and pressing cross; each finished
# once by one side, a press never a purchase
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -I. -Isrc \
        -I$L/include libretro/tests/ovl_commerce_test.c $OVL \
        -o "$OUT/ovl_commerce_test" -lm -lpthread
    "$OUT/ovl_commerce_test"
done
# The invitation dialog across threads: a game thread opening dialogs to send and to receive,
# closing some; the overlay's thread drawing and pressing cross; a server thread answering the
# requests, some refused, some twice; each finished once, a late answer changing nothing
for san in address,undefined thread; do
    build $CC -std=gnu89 -O1 -g -Wall -Wdeclaration-after-statement -fsanitize=$san -I. -Isrc \
        -I$L/include libretro/tests/ovl_invdialog_test.c $OVL \
        -o "$OUT/ovl_invdialog_test" -lm -lpthread
    "$OUT/ovl_invdialog_test"
done
# The IR's opcodes as C has them are the IR's own list: the header kept in the tree is what
# its generator makes of opcodes.inc now
if ! sh tools/gen_dxil_ir_opcodes.sh |
    cmp -s - src/shader_recompiler/backend/dxil/dxil_ir_opcodes.h; then
    echo "dxil_ir_opcodes.h is not what tools/gen_dxil_ir_opcodes.sh makes of opcodes.inc"
    exit 1
fi
echo "dxil_ir_opcodes.h: as generated"
# The seam holds: outside its own folder nothing names the Vulkan rasterizer, presenter or
# frame, or takes their headers (video_core/gpu_backend.h is how they are reached)
if grep -rnE 'Vulkan::(Rasterizer|Presenter|Frame)|renderer_vulkan/vk_(rasterizer|presenter)\.h' \
    src libretro \
    --include='*.h' --include='*.c' --include='*.cpp' |
    grep -v '^src/video_core/renderer_vulkan/'; then
    echo "gpu_backend: the Vulkan rasterizer or presenter is named outside the Vulkan renderer"
    exit 1
fi
echo "gpu_backend: nothing outside the Vulkan renderer names its rasterizer or presenter"
