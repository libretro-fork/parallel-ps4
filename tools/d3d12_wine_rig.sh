#!/bin/sh
# SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Runs the Direct3D 12 renderer's tests as Windows programs, on a Direct3D 12 that takes
# DXIL: vkd3d-proton under wine, over whatever Vulkan driver the machine has (the software
# one on a build machine). What the distribution's vkd3d cannot show is shown here: the
# Windows branches of the renderer's code (the libraries loaded, not linked; the system's
# own root signature serializer), pipelines made of the translated shaders, and a draw
# with one, read back. Each call goes by way of libretro/tests/d3d12_strict.c, which knows what
# the system's Direct3D 12 does not forgive and vkd3d does.
#
#   tools/d3d12_wine_rig.sh <folder to build and run in> [<folder of translated shaders>]
#
# With a folder of translated shaders (containers, each with its description beside it:
# x.dxil and x.dxil.txt, as tools/dxil_ir_text.c writes them), a pipeline is made of every
# one of them too (tools/dxil_d3d12_corpus.c). DXIL_CORPUS_DIR names another such folder:
# a game's dumped shaders, translated.
#
# It needs, and says which is missing:
#   VKD3D_PROTON_DIR  the x64 folder of a vkd3d-proton release (d3d12.dll, d3d12core.dll;
#                     github.com/HansKristian-Work/vkd3d-proton/releases)
#   SHAD_CROSS_TOOLS  the Windows sysroot .ci/build-windows-cross.sh builds with
#   wine64, xvfb-run and clang-19 (CC names another) installed
#
# wine is given an environment of its own (it does not start with some allocator settings
# in it) and a display that is none. vkd3d-proton is told to offer shader model 6.2
# whatever the driver has of the later models' optional features; the tests use none.
# Images shared between two devices are left out (D3D12_TEST_NO_SHARED_IMAGES): the
# software driver has no memory another device can open.
set -e

out=${1:?the folder to build and run in}
[ -n "$VKD3D_PROTON_DIR" ] && [ -f "$VKD3D_PROTON_DIR/d3d12core.dll" ] ||
    { echo "d3d12_wine_rig: VKD3D_PROTON_DIR is not a vkd3d-proton x64 folder"; exit 2; }
[ -n "$SHAD_CROSS_TOOLS" ] && [ -d "$SHAD_CROSS_TOOLS/ucrt64" ] ||
    { echo "d3d12_wine_rig: SHAD_CROSS_TOOLS is not the Windows sysroot"; exit 2; }
wine=$(command -v wine64 || true)
[ -n "$wine" ] || [ ! -x /usr/lib/wine/wine64 ] || wine=/usr/lib/wine/wine64
[ -n "$wine" ] || { echo "d3d12_wine_rig: no wine64"; exit 2; }
command -v xvfb-run >/dev/null || { echo "d3d12_wine_rig: no xvfb-run"; exit 2; }

CC=${CC:-clang-19}
CROSS="--target=x86_64-w64-mingw32 --sysroot=$SHAD_CROSS_TOOLS/ucrt64 -fuse-ld=lld"
R=src/video_core/renderer_d3d12
D=src/shader_recompiler/backend/dxil
L=libretro/libretro-common
renderer="$R/d3d12_image.c $R/d3d12_stream_buffer.c $R/d3d12_descriptors.c $R/d3d12_ring.c
    $R/d3d12_commands.c $R/d3d12_device.c $R/d3d12_output_images.c $R/d3d12_lent_images.c $R/d3d12_presenter.c
    $R/d3d12_pipeline.c $R/d3d12_pipeline_cache.c $R/d3d12_draw_state.c $R/d3d12_shader.c
    $R/liverpool_to_d3d12.c
    $R/d3d12_pipeline_maker.c $R/d3d12_draws.c $R/d3d12_buffers.c $R/d3d12_textures.c $R/d3d12_untile.c $R/d3d12_kernel.c $R/d3d12_remake.c $R/d3d12_layers.c $R/d3d12_stage_tables.c $R/d3d12_lookup.c $R/d3d12_planes.c $R/d3d12_results.c $R/d3d12_counting.c src/video_core/amdgpu/occlusion_book.c $R/d3d12_landing.c $R/d3d12_kept.c $R/d3d12_passes.c $R/d3d12_still.c
    src/video_core/amdgpu/detile.c src/video_core/buffer_cache/hot_windows.c src/common/mpsc_ring.c
    $R/d3d12_guids.c src/video_core/amdgpu/viewports.c src/video_core/amdgpu/known_dispatch.c src/video_core/amdgpu/copy_dispatch.c
    src/video_core/amdgpu/data_format.c src/video_core/amdgpu/index_range.c
    $R/d3d12_motion.c src/video_core/amdgpu/draw_match.c src/video_core/amdgpu/depth_pick.c
    src/common/stop_thread.c $L/rthreads/rthreads.c $L/rthreads/retro_eventcount.c
    src/common/u64_map.c $L/encodings/encoding_xxh3.c $L/features/features_cpu.c $L/time/rtime.c"
translator="$D/dxil_emit.c $D/dxil_hull.c $D/dxil_ir_file.c $D/dxil_host.c $D/dxil_rect.c $D/dxil_shader.c $D/dxil_parts.c
    $D/dxil_module.c $D/dxil_container.c $D/dxil_bitstream.c"
tests="liverpool_to_d3d12_test d3d12_pipeline_cache_test d3d12_device_test d3d12_resources_test
    d3d12_image_test d3d12_pipeline_test d3d12_presenter_test d3d12_draw_state_test
    d3d12_draw_test d3d12_vertex_draw_test d3d12_draws_test d3d12_still_test d3d12_counting_test
    gpu_frames_d3d12_test dxil_compute_test"

mkdir -p "$out"
out=$(cd "$out" && pwd)
cp "$VKD3D_PROTON_DIR/d3d12.dll" "$VKD3D_PROTON_DIR/d3d12core.dll" "$out/"
# Between the renderer and vkd3d-proton: what the system's Direct3D 12 does not take
$CC $CROSS -std=gnu89 -O1 -g -w -Isrc -I$L/include -c libretro/tests/d3d12_strict.c \
    -o "$out/d3d12_strict.o"
for t in $tests; do
    # No warnings asked for: the suite builds the same files with them, for the machine
    # it runs on
    strict="-include libretro/tests/d3d12_strict.h"
    [ $t != gpu_frames_d3d12_test ] || strict= # its Direct3D 12 is made up, its images too
    $CC $CROSS -std=gnu89 -O1 -g -static -w $strict \
        -ffunction-sections -Wl,--gc-sections -Isrc -I$L/include libretro/tests/$t.c \
        $renderer $translator "$out/d3d12_strict.o" -o "$out/$t.exe" -ldxguid
done
$CC $CROSS -std=gnu89 -O1 -static -w \
    -Isrc -I$L/include tools/dxil_d3d12_check.c $translator $R/d3d12_pipeline.c \
    $R/liverpool_to_d3d12.c -o "$out/dxil_d3d12_check.exe" -ld3d12 -ldxgi -ldxguid

# Runs a program under wine for at most so many seconds, and prints what it wrote. That goes
# by way of a file: wine's own services can outlive the program with its output still open,
# and a pipe from them does not end (the rig once sat there until it was stopped by hand).
run_for() {
    seconds=$1
    shift
    ( cd "$out" && env -i HOME="$out/home" PATH=/usr/bin:/bin WINEPREFIX="$out/wineprefix" \
        WINEDEBUG=-all WINEDLLOVERRIDES="d3d12,d3d12core=n" \
        VK_ICD_FILENAMES="$VK_ICD_FILENAMES" VKD3D_DEBUG=none VKD3D_SHADER_MODEL=6_2 \
        D3D12_TEST_NO_SHARED_IMAGES=1 \
        timeout -k 10 "$seconds" xvfb-run -a "$wine" "$@" \
        > "$out/wine_output.txt" 2>/dev/null < /dev/null ) || true
    grep -v -e "^wine: " -e "^X connection" "$out/wine_output.txt" || true
}
run() {
    run_for 600 "$1"
}
mkdir -p "$out/home"
failed=0
for t in $tests; do
    result=$(run "$t.exe" | tr -d '\r') || true
    echo "$result" | sed 's/^/wine: /'
    case "$result" in
    *d3d12_strict:*) echo "d3d12_wine_rig: $t does what Direct3D 12 does not take"; failed=1 ;;
    *"$t: ok"*) ;;
    *) echo "d3d12_wine_rig: $t did not pass"; failed=1 ;;
    esac
done
# A pipeline of every translated shader given
$CC $CROSS -std=gnu89 -O1 -static -w -Isrc -I$L/include tools/dxil_d3d12_corpus.c \
    $R/d3d12_pipeline.c $R/d3d12_device.c $R/liverpool_to_d3d12.c $R/d3d12_guids.c \
    $translator -o "$out/dxil_d3d12_corpus.exe" -ldxguid
number=0
for folder in "$2" "$DXIL_CORPUS_DIR"; do
    [ -n "$folder" ] && [ -d "$folder" ] || continue
    number=$((number + 1))
    rm -rf "$out/corpus$number"
    mkdir -p "$out/corpus$number"
    : > "$out/corpus$number.txt"
    for description in "$folder"/*.dxil.txt; do
        [ -f "$description" ] || continue
        container=${description%.txt}
        cp "$container" "$description" "$out/corpus$number/"
        echo "corpus$number/$(basename "$container")" >> "$out/corpus$number.txt"
    done
    result=$(run_for 1800 dxil_d3d12_corpus.exe "corpus$number.txt" | tr -d '\r') || true
    echo "$result" | grep -e "^FAIL" -e "^unread" -e "^dxil_d3d12_corpus" | sed 's/^/wine: /'
    case "$result" in
    *FAIL*|*unread*) echo "d3d12_wine_rig: not every shader of $folder made a pipeline"; failed=1 ;;
    *"pipelines made"*) ;;
    *) echo "d3d12_wine_rig: dxil_d3d12_corpus did not run on $folder"; failed=1 ;;
    esac
done
result=$(run dxil_d3d12_check.exe | tr -d '\r') || true
echo "$result" | grep -E "^  (ok|FAIL|note)|adapters passed" | sed 's/^/wine: /'
case "$result" in
*"1 of 1 adapters passed"*) ;;
*) echo "d3d12_wine_rig: dxil_d3d12_check did not pass"; failed=1 ;;
esac
exit $failed
