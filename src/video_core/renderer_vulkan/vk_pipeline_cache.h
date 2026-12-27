// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <unordered_map>
#include <variant>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include "common/io_file.h"
#include "common/ptr_table.h"
#include "common/stop_thread.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/specialization.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_helpers.h"
#include "video_core/renderer_vulkan/vk_resource_pool.h"

namespace AmdGpu {
union Regs;
class Liverpool;
}

namespace Serialization {
struct Archive;
}

namespace Shader {
struct Info;
}

namespace Vulkan {

class Instance;
class Scheduler;
class ShaderCache;

/// A shader as the renderer in use holds it. The shader front (PipelineCache: finding a game's
/// shaders, telling their permutations apart, the compiler thread's jobs) keeps the handle
/// and hands it on, and never looks into it. The Vulkan renderer's is a VkShaderModule.
using ShaderModuleHandle = VkShaderModule;

/// What of the shader front is the renderer's own: the device's answers to what the front
/// asks while a game draws, taken once, and how a module is made and let go of. The front
/// asks nothing else of a device as it finds a draw's shaders.
struct ShaderFrontDevice {
    bool geometry_stage;
    bool tessellation;
    bool mixed_any_samples;
    bool mixed_depth_samples;
    bool depth_clip_control;
    /// Viewports have y running up and no other way: the vertex shader turns it over for one
    /// that has not (gcn_hw_vertex_info_t::turn_y)
    bool viewport_y_up;
    /// What a stage reads the stage before it has to write, and what a geometry shader gives is
    /// the rasterizer's as the vertex shader's is (gcn_geometry_info_t)
    bool stages_meet;
    /// The vertex input's formats are set with the draw, not made part of the pipeline
    bool vertex_input_dynamic;
    /// So are the components of the targets that are written
    bool write_masks_dynamic;
    /// And their blends
    bool blends_dynamic;
    /// By the base 2 logarithm of the sample count (2, 4, 8): the side of the pixel block a
    /// pass can be given its own sample positions over, 0 for none
    u32 sample_location_grids[4];

    void* ctx;
    /// The module of a shader's binary (for the Vulkan renderer, SPIR-V)
    ShaderModuleHandle (*make_module)(void* ctx, const u32* code, size_t num_words);
    /// Lets go of one; of the shape the cache defers things in (PipelineCache::DeferFn)
    void (*free_module)(void* ctx, void* module);
    /// The same for a module nothing was given yet: from the thread that made it
    void (*drop_module)(void* ctx, ShaderModuleHandle module);
    /// Null for a renderer whose binary is SPIR-V, which the front then emits, dumps, keeps
    /// and gives to make_module. Otherwise the whole of it: the module of a translated
    /// program in the renderer's own binary, or none for a program it cannot take (the
    /// stage is then drawn without, as one whose module failed). Called on the compiler
    /// thread, and on the drawing thread when shaders are compiled as they are met.
    ShaderModuleHandle (*module_from_program)(void* ctx, const Shader::Info& info,
                                              const Shader::RuntimeInfo& runtime_info,
                                              const gcn_program_t& program, size_t perm_idx);
    /// With module_from_program, how a module is kept between runs; null where none are. The
    /// bytes at @out (null: only their number is asked), and the module of them again, or none
    /// of what is not one's. Equal modules have equal bytes: is_packed says whether @module's
    /// are those.
    size_t (*pack_module)(void* ctx, ShaderModuleHandle module, void* out);
    ShaderModuleHandle (*unpack_module)(void* ctx, const void* data, size_t size);
    bool (*is_packed)(void* ctx, ShaderModuleHandle module, const void* data, size_t size);
    /// The file of the cache they are kept in (Storage::DataBase::Open)
    const char* pack_name;

    u32 SampleLocationGrid(u32 num_samples) const {
        return num_samples == 2 || num_samples == 4 || num_samples == 8
                   ? sample_location_grids[__builtin_ctz(num_samples)]
                   : 0;
    }
};

/// The blend of colour target @cb (amdgpu_blend_of), whose draw has it as @target; 0 for none
u32 TargetBlend(const AmdGpu::Regs& regs, u32 cb, const Shader::PsColorBuffer& target);

struct Program {
    struct Module {
        ShaderModuleHandle module;
        Shader::StageSpecialization spec;
        /// Loaded from the pipeline cache, and not yet checked against a translation of the
        /// game's shader (a check job of the compiler thread)
        bool from_cache = false;
        /// Being compiled on the compiler thread: module is not made yet
        bool pending = false;
        /// Its compile found the game's code changed under it: compiled again at the next draw
        bool again = false;
    };
    static constexpr size_t MaxPermutations = 8;
    using ModuleList = Common::SmallVector<Module, MaxPermutations>;

    Shader::Info info;
    ModuleList modules{};
    /// Being translated on the compiler thread: info and modules are not there yet
    bool pending = false;
    /// While pending: the discovery is submitted, then filed (info holds its walker), then the
    /// translation, from a snapshot of the next draw's (gcn_snapshot_t), submitted. A
    /// job that found the game's code changed under it is submitted again at the next draw.
    bool discovery_submitted = false;
    bool discovered = false;
    /// A hull or domain shader's discovery found where its tessellation constants are (info)
    /// and stopped: the next is made with their values, read at the draw
    /// (gcn_snapshot_t::tess_wanted)
    bool tess_located = false;
    bool submitted = false;
    /// Its code stores to memory (a buffer or an image it writes, or an atomic): 1, or 0; -1
    /// not yet looked at. Known from the code itself, so before it is translated
    s8 writes_memory = -1;

    /// The fetch shaders it was drawn with, each with its code: one a draw has again is not
    /// parsed again. The oldest goes for one too many.
    struct FetchShader {
        Shader::Gcn::FetchShaderData data;
        std::vector<u32> code;
    };
    static constexpr u32 MaxFetchShaders = 16;
    std::vector<FetchShader> fetch_shaders;
    u32 next_fetch_shader = 0;

    /// What the fetch shader of the draw info is set up for does, or null if it has none
    const Shader::Gcn::FetchShaderData* FindFetchShader();

    Program() = default;
    Program(Shader::HwStage stage, Shader::SwStage l_stage, Shader::ShaderParams params)
        : info{stage, l_stage, params} {}

    void AddPermut(ShaderModuleHandle module, Shader::StageSpecialization&& spec) {
        modules.emplace_back(module, static_cast<Shader::StageSpecialization&&>(spec));
    }

    void InsertPermut(ShaderModuleHandle module, Shader::StageSpecialization&& spec,
                      size_t perm_idx, bool from_cache = false) {
        if (modules.size() < perm_idx + 1) {
            modules.resize(perm_idx + 1); // <-- beware of realloc
        }
        modules[perm_idx] = {module, static_cast<Shader::StageSpecialization&&>(spec), from_cache};
    }
};

struct DrawIndirectParams {
    u16 vertex_sgpr_offset;
    u32 instance_sgpr_offset;
    bool is_indirect;
};

class PipelineCache {
public:
    explicit PipelineCache(const Instance& instance, Scheduler& scheduler,
                           AmdGpu::Liverpool* liverpool, u32 sparse_page_shift);
    /// The shader front alone, for a renderer that is not Vulkan's: @device's answers and
    /// calls (module_from_program set), @profile as its device has it. Of what the class
    /// has, such a renderer uses RefreshStages and what it leaves (Stage*), DrainCompiled,
    /// WaitCompiled and SetDeferSink, which it must call: the pipelines, the driver's cache
    /// and the warm-up are the Vulkan renderer's.
    explicit PipelineCache(const ShaderFrontDevice& device, const Shader::Profile& profile,
                           AmdGpu::Liverpool* liverpool);
    ~PipelineCache();

    void WarmUp();
    /// The pipelines of the renderer's own a game is likely to use, and those it was found to:
    /// before the first frame, into the driver's cache. @helpers uses that until its owner
    /// takes it back.
    void WarmHelpers(vk_helpers_t* helpers);
    /// Opens the game's cache; false when it is off, or has nothing this build and device
    /// can use
    bool OpenKept();
    /// For the shader front of another renderer, before its first draw: the module kept under
    /// @perm_hash (StageHash), its program filed; none when it was not kept
    ShaderModuleHandle LoadKeptStage(u64 perm_hash);
    void Sync();
    /// The driver's pipeline cache, made from what was kept of it if it is this device's
    void CreateDriverCache(bool from_disk);
    /// The driver's pipeline cache handed to the disk cache, to be written as it is
    void SaveDriverCache();

    /// WarmUp's count of the pipelines in the cache, and of those loaded
    struct WarmUpCount {
        PipelineCache* cache;
        u32 total;
        u32 loaded;
    };
    /// Loads the pipeline of one key blob (Storage::DataBase::ForEachBlob)
    static void WarmUpBlob(void* user, Common::Span<const u8> data);
    bool LoadComputePipeline(Serialization::Archive& ar);
    bool LoadGraphicsPipeline(Serialization::Archive& ar);
    bool LoadPipelineStage(Serialization::Archive& ar, size_t stage);

    /// @may_skip(@ctx): with asynchronous compilation, whether the draw may be left out while
    /// its pipeline is being made (null is returned); otherwise it waits for it. Asked only
    /// when the pipeline is not made, and once.
    using MaySkip = bool (*)(void* ctx);
    const GraphicsPipeline* GetGraphicsPipeline(const DrawIndirectParams params = {},
                                                MaySkip may_skip = nullptr, void* ctx = nullptr);

    const ComputePipeline* GetComputePipeline();

    /// The draws into the depth target at @depth_address, whose vertex shaders are to keep
    /// where their vertices land for the motion vectors (docs/temporal_upscaler.md); 0 for
    /// none. A draw is made without while the variant that does is being compiled. From any
    /// thread.
    void StorePositionsFor(u64 depth_address) {
        retro_atomic_store_release_size(&positions_depth, static_cast<size_t>(depth_address));
    }

    /// The game's frame is drawn smaller than it takes it to be, or no longer is: from here on
    /// the shaders that count in its pixels are ones that know (spirv_scale.h)
    void SetDrawsSmaller(bool smaller) {
        retro_atomic_store_release_int(&draws_smaller, smaller ? 1 : 0);
    }

    /// For the shader front of another renderer: the stages of the draw the registers
    /// describe, found and translated, or sent to the compiler thread. What that thread
    /// has finished is filed first. False when the draw cannot be made now: because a
    /// stage is being compiled (StagePending; WaitForStages waits for the next to finish)
    /// or, if not, because it has stages the front does not draw with.
    /// @positions: with the vertex shader that stores its positions (WantsPositions)
    bool RefreshStages(const DrawIndirectParams params = {}, bool positions = false) {
        draw_indirect_params = params;
        store_positions = positions;
        DrainCompiled();
        stage_pending = false;
        return RefreshGraphicsKey();
    }
    /// The same for the dispatch's compute shader, which is stage 0
    bool RefreshComputeStage() {
        DrainCompiled();
        stage_pending = false;
        RefreshComputeKey();
        return !stage_pending && infos[0] != nullptr;
    }
    /// Whether the draw of the registers is one of StorePositionsFor's
    bool WantsPositions(const DrawIndirectParams params) {
        draw_indirect_params = params;
        return WantsPositions();
    }
    bool StagePending() const {
        return stage_pending;
    }
    void WaitForStages() {
        WaitCompiled();
    }
    /// What the refresh left for a stage (Shader::SwStage): its description (null for a
    /// stage the draw has not), its module (none for a shader the renderer could not
    /// take), the hash of its permutation, and what it was translated with
    const Shader::Info* StageInfo(u32 stage) const {
        return infos[stage];
    }
    ShaderModuleHandle StageModule(u32 stage) const {
        return modules[stage];
    }
    u64 StageHash(u32 stage) const {
        return graphics_key.stage_hashes[stage];
    }
    /// What the refresh worked out of the registers for a draw's pipeline: its targets, their
    /// blending, its samples
    const GraphicsPipelineKey& GraphicsKey() const {
        return graphics_key;
    }
    u64 ComputeStageHash() const {
        return compute_key.value;
    }
    const Shader::RuntimeInfo& StageRuntimeInfo(u32 stage) const {
        return runtime_infos[stage];
    }
    /// The vertex stage's fetch shader, or null
    const Shader::Gcn::FetchShaderData* FetchShader() const {
        return fetch_shader;
    }

    /// What the cache lets go of once the GPU is done with it (a pipeline, a shader module):
    /// @fn(@a, @b), deferred on the scheduler, or handed to @sink(@ctx, ...) when one is set
    /// (the draw pipe's: its second thread defers it after the draws picked before it)
    using DeferFn = void (*)(void* a, void* b);
    using DeferSink = void (*)(void* ctx, DeferFn fn, void* a, void* b);
    void SetDeferSink(DeferSink sink, void* ctx) {
        defer_sink = sink;
        defer_ctx = ctx;
    }

    /// A stage's program: its description, the module of its permutation and the permutation's
    /// hash; all null while it is being compiled
    struct Result {
        const Shader::Info* info;
        ShaderModuleHandle module;
        u64 hash;
    };
    Result GetProgram(Shader::HwStage hw_stage, Shader::SwStage sw_stage,
                      const Shader::ShaderParams& params, gcn_bindings_t& binding);

    /// Room enough for GetShaderName
    static constexpr size_t ShaderNameSize = 48;
    /// A shader's name (its stage and hash, and the permutation where @perm is not negative)
    /// into @out
    static void GetShaderName(char* out, size_t size, Shader::HwStage stage, u64 hash,
                              int perm = -1);

    const Shader::Profile& GetProfile() const {
        return profile;
    }

private:
    bool RefreshGraphicsKey();
    [[nodiscard]] bool DrawsIntoSmallTargets() const;
    /// Whether a stage of the draw being set up writes to memory (Program::writes_memory)
    bool StagesWriteMemory();
    bool RefreshGraphicsStages();
    bool RefreshComputeKey();

    void DumpShader(Common::Span<const u32> code, u64 hash, Shader::HwStage stage, size_t perm_idx,
                    const char* ext);
    std::optional<Common::FS::FileView> GetShaderPatch(u64 hash, Shader::HwStage stage,
                                                       size_t perm_idx, const char* ext);

    /// Asynchronous compilation: whether a draw whose pipeline is not ready is left out;
    /// worked out once a draw (@skip starts at -1)
    bool SkipUnready(int& skip, MaySkip may_skip, void* ctx);
    /// For frame notes: the draw being set up is left out until its pipeline is made
    void NoteSkipped() const;
    /// Binds a stage's program for a graphics pipeline: false where the stage is off or its
    /// program is being compiled
    bool BindStage(gcn_bindings_t& binding, Shader::HwStage stage_in, Shader::SwStage stage_out);
    /// A stage's program being compiled
    Result PendingResult();
    /// The shader patch folder had files in it when the game started
    bool has_shader_patches = false;
    // ---- The compiler thread ----
    // Shaders are translated and pipelines made on a thread of their own, never on the thread
    // that draws. What a draw needs and does not have is handed over as a job; the draw is
    // skipped (Shader Compilation: Asynchronous) or waits for it (Wait), and a compute
    // dispatch always waits, as the game reads back what it writes. Finished jobs come back to
    // the drawing thread, which files them: the tables are only ever touched by that thread.
    struct CompileJob;
    /// What a CompileJob is for (defined with it in vk_pipeline_cache.cpp)
    enum class JobKind : u8;
    void CompilerThread();
    void Submit(CompileJob* job);
    /// Files what the compiler thread has finished; true when there was any
    bool DrainCompiled();
    /// Parks until the compiler thread finishes a job
    void WaitCompiled();
    void RunJob(CompileJob& job);
    void RunJobOn(CompileJob& job, const Shader::ShaderParams& params);
    /// Whether the game's code a job borrows is still what the draw saw: the binary info after
    /// it, read through the backing page table (CopySparseMemory: what is no longer mapped
    /// reads as zeros, nothing faults), its hash and CRC compared
    static bool CodeUnchanged(const CompileJob& job);
    /// At the draw: what a job's translation reads of the game's memory
    static void CaptureSnapshot(CompileJob& job, const Shader::Info& info);
    void FileJob(CompileJob& job);
    /// A pipeline the cache gave whose shader turned out to differ from its translation: the
    /// translation is used, the pipelines made with it go, the cache starts again
    void ReplaceCachedPermutation(CompileJob& job);
    /// A job for a stage's program, with the game's code and user data as the draw has them
    CompileJob* MakeJob(Shader::HwStage hw_stage, Shader::SwStage sw_stage,
                        const Shader::ShaderParams& params, const Shader::RuntimeInfo& runtime_info,
                        const gcn_bindings_t& binding, JobKind kind, size_t perm_idx,
                        Program* program);
    bool IsPipelinePending(u64 hash) const;

    mpsc_stack_t compile_jobs{};
    mpsc_stack_t compile_results{};
    retro_eventcount_t compile_jobs_ec{};
    retro_eventcount_t compile_results_ec{};
    stop_thread_t compiler = STOP_THREAD_INIT;
    /// StorePositionsFor's depth target, and whether the draw being picked is one of them
    retro_atomic_size_t positions_depth{};
    bool store_positions = false;
    retro_atomic_int_t draws_smaller{};
    bool WantsPositions() const;
    /// Set by GetProgram when the stage it was asked for is being compiled
    bool stage_pending = false;
    /// Asynchronous: a draw whose pipeline is being made is skipped rather than waited for
    bool async_compile = true;
    /// The graphics pipelines being made, by their hash
    static constexpr u32 MaxPendingPipelines = 256;
    u64 pending_pipelines[MaxPendingPipelines]{};
    u32 num_pending_pipelines = 0;
    ShaderModuleHandle CompileModule(Shader::Info& info, Shader::RuntimeInfo& runtime_info,
                                     const std::span<const u32>& code, size_t perm_idx,
                                     gcn_bindings_t& binding);
    /// The rest of CompileModule, from a program translated: its SPIR-V, dumped, kept and made
    /// into the renderer's module
    ShaderModuleHandle ModuleFromProgram(Shader::Info& info, Shader::RuntimeInfo& runtime_info,
                                         const gcn_program_t& program, size_t perm_idx,
                                         gcn_bindings_t& binding);
    const Shader::RuntimeInfo& BuildRuntimeInfo(Shader::HwStage stage, Shader::SwStage l_stage);

    [[nodiscard]] bool IsPipelineCacheDirty() const {
        return num_new_pipelines > 0;
    }

private:
    /// Null when the cache is the shader front of another renderer
    const Instance* instance{};
    Scheduler* scheduler{};
    /// Whether shaders are kept: always the Vulkan renderer's, another's when it says how
    bool KeepsShaders() const {
        return instance != nullptr || front.pack_module != nullptr;
    }
    /// What both constructors do: the tables, the shader patches, the compiler thread
    void StartFront();
    /// The device as the shader front knows it
    ShaderFrontDevice front{};
    DeferSink defer_sink{};
    void* defer_ctx{};
    void Defer(DeferFn fn, void* a, void* b = nullptr);
    AmdGpu::Liverpool* liverpool;
    DescriptorHeap* desc_heap{};
    VkPipelineCache pipeline_cache{VK_NULL_HANDLE};
    Shader::Profile profile{};
    gcn_pools_t pools; ///< the compiler thread's
    DrawIndirectParams draw_indirect_params{};
    // C89 tables of the objects, filed by hash; the cache owns what they point at
    ptr_table_t program_cache{};      // Program*, by the shader's hash
    ptr_table_t compute_pipelines{};  // ComputePipeline*, by its key's value
    ptr_table_t graphics_pipelines{}; // GraphicsPipeline*, by the key's xxh3; keys compared
    Program* FindProgram(u64 hash) const {
        return static_cast<Program*>(ptr_table_find(&program_cache, hash, nullptr, nullptr));
    }
    ComputePipeline* FindComputePipeline(const ComputePipelineKey& key) const {
        return static_cast<ComputePipeline*>(
            ptr_table_find(&compute_pipelines, key.value, nullptr, nullptr));
    }
    GraphicsPipeline* FindGraphicsPipeline(const GraphicsPipelineKey& key, u64 hash) const;
    gcn_stage_key_t stage_key; ///< of the draw at hand (GetProgram), and what its registers say
    Shader::RuntimeInfo tess_runtime_info{}; ///< with its tessellation constants
    Shader::RuntimeInfo runtime_infos[MaxShaderStages]{};
    const Shader::Info* infos[MaxShaderStages]{};
    ShaderModuleHandle modules[MaxShaderStages]{};
    Shader::Gcn::FetchShaderData* fetch_shader{};
    GraphicsPipelineKey graphics_key{};
    ComputePipelineKey compute_key{};
    u32 num_new_pipelines{}; // new pipelines added to the cache since the game start
    // The compiler thread's graphics pipelines since the driver's cache was last saved
    u32 driver_cache_unsaved{};
    // Saves the driver's cache as the disk cache closes
    Storage::CloseHook driver_cache_hook{};
};

} // namespace Vulkan
