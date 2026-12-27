// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/scm_rev.h"
#include "common/serdes.h"
#include "common/string_util.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

namespace Serialization {
/* You should increment versions below once corresponding serialization scheme is changed. */
static constexpr u32 ShaderBinaryVersion = 36u; // 36: where a stage's bindings begin
static constexpr u32 ShaderMetaVersion = 20u;   // 20: what of the registers a vertex shader is for
static constexpr u32 PipelineKeyVersion = 5u;   // 5: a class of primitives, blends set for a draw
} // namespace Serialization

namespace Vulkan {

void RegisterPipelineData(const ComputePipelineKey& key,
                          ComputePipeline::SerializationSupport& sdata) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar{};
    Serialization::Writer pldata{ar};

    pldata.Write(Serialization::PipelineKeyVersion);
    pldata.Write(u32{1}); // compute

    key.Serialize(ar);
    sdata.Serialize(ar);

    char name[32];
    snprintf(name, sizeof(name), "c_0x%016zx", key.value);
    size_t size = 0;
    u8* const bytes = ar.TakeOff(&size);
    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey, name, bytes, size);
}

void RegisterPipelineData(const GraphicsPipelineKey& key, u64 hash,
                          GraphicsPipeline::SerializationSupport& sdata) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar{};
    Serialization::Writer pldata{ar};

    pldata.Write(Serialization::PipelineKeyVersion);
    pldata.Write(u32{0}); // graphics

    key.Serialize(ar);
    sdata.Serialize(ar);

    char name[32];
    snprintf(name, sizeof(name), "g_0x%016" PRIx64, hash);
    size_t size = 0;
    u8* const bytes = ar.TakeOff(&size);
    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey, name, bytes, size);
}

void RegisterShaderMeta(const Shader::Info& info,
                        const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                        const Shader::StageSpecialization& spec, size_t perm_hash,
                        size_t perm_idx) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar;
    Serialization::Writer meta{ar};

    meta.Write(Serialization::ShaderMetaVersion);
    meta.Write(Serialization::ShaderBinaryVersion);

    meta.Write(perm_hash);
    meta.Write(perm_idx);

    spec.Serialize(ar);
    info.Serialize(ar);

    char name[32];
    snprintf(name, sizeof(name), "0x%016zx", perm_hash);
    size_t size = 0;
    u8* const bytes = ar.TakeOff(&size);
    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderMeta, name, bytes, size);
}

void RegisterShaderBinary(Common::Span<const u32> spv, u64 pgm_hash, size_t perm_idx) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    // The one copy, for the writer that saves it later: the words lie in the recompiler's
    // module, which the next shader is written into
    char name[48];
    snprintf(name, sizeof(name), "0x%016" PRIx64 "_%zu", pgm_hash, perm_idx);
    Storage::DataBase::Instance().SaveCopy(Storage::BlobType::ShaderBinary, name, spv.data(),
                                           spv.size_bytes());
}

void RegisterShaderBinary(void* data, size_t size, u64 pgm_hash, size_t perm_idx) {
    char name[48];
    snprintf(name, sizeof(name), "0x%016" PRIx64 "_%zu", pgm_hash, perm_idx);
    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderBinary, name, data, size);
}

bool LoadShaderMeta(Serialization::Archive& ar, Shader::Info& info,
                    Shader::StageSpecialization& spec, size_t& perm_idx) {
    Serialization::Reader meta{ar};

    u32 meta_version{};
    meta.Read(meta_version);
    if (meta_version != Serialization::ShaderMetaVersion) {
        return false;
    }

    u32 binary_version{};
    meta.Read(binary_version);
    if (binary_version != Serialization::ShaderBinaryVersion) {
        return false;
    }

    u64 perm_hash_ar{};
    meta.Read(perm_hash_ar);
    meta.Read(perm_idx);

    return spec.Deserialize(ar) && info.Deserialize(ar);
}

void ComputePipelineKey::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer key{ar};
    key.Write(value);
}

bool ComputePipelineKey::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader key{ar};
    key.Read(value);
    return true;
}

void ComputePipeline::SerializationSupport::Serialize(Serialization::Archive& ar) const {
    // Nothing here yet
    return;
}

bool ComputePipeline::SerializationSupport::Deserialize(Serialization::Archive& ar) {
    // Nothing here yet
    return true;
}

bool PipelineCache::LoadComputePipeline(Serialization::Archive& ar) {
    compute_key.Deserialize(ar);

    ComputePipeline::SerializationSupport sdata{};
    sdata.Deserialize(ar);

    char meta_name[32];
    snprintf(meta_name, sizeof(meta_name), "0x%016zx", compute_key.value);
    const Common::Span<const u8> meta_blob =
        Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta, meta_name);
    if (meta_blob.empty()) {
        return false;
    }

    Serialization::Archive meta_ar{meta_blob};

    if (!LoadPipelineStage(meta_ar, 0)) {
        return false;
    }

    ASSERT(!FindComputePipeline(compute_key));
    ptr_table_insert(&compute_pipelines, compute_key.value,
                     new ComputePipeline(*instance, *scheduler, *desc_heap, profile,
                                         static_cast<VkPipelineCache>(pipeline_cache), compute_key,
                                         *infos[0], runtime_infos[0],
                                         static_cast<VkShaderModule>(modules[0]), sdata, true));

    for (u32 i = 0; i < MaxShaderStages; ++i) {
        infos[i] = nullptr;
        modules[i] = VkShaderModule{};
    }

    return true;
}

void GraphicsPipelineKey::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer key{ar};

    key.Write(this, sizeof(*this));
}

bool GraphicsPipelineKey::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader key{ar};

    key.Read(this, sizeof(*this));
    return true;
}

void GraphicsPipeline::SerializationSupport::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer sdata{ar};

    sdata.Write(&vertex_attributes, sizeof(vertex_attributes));
    sdata.Write(&vertex_bindings, sizeof(vertex_bindings));
    sdata.Write(&divisors, sizeof(divisors));
    sdata.Write(multisampling);
    // Each as its count and then its words, as when they were vectors
    sdata.Write(tcs.size());
    sdata.Write(tcs.data(), tcs.size_bytes());
    sdata.Write(tes.size());
    sdata.Write(tes.data(), tes.size_bytes());
}

bool GraphicsPipeline::SerializationSupport::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader sdata{ar};

    sdata.Read(&vertex_attributes, sizeof(vertex_attributes));
    sdata.Read(&vertex_bindings, sizeof(vertex_bindings));
    sdata.Read(&divisors, sizeof(divisors));
    sdata.Read(multisampling);
    Common::HeapArray<u32>* const words[2] = {&tcs, &tes};
    for (Common::HeapArray<u32>* aux : words) {
        size_t count{};
        sdata.Read(count);
        if (count > ar.SizeBytes() / sizeof(u32)) {
            return false;
        }
        aux->Resize(count);
        sdata.Read(aux->data(), aux->size_bytes());
    }
    return true;
}

bool PipelineCache::LoadGraphicsPipeline(Serialization::Archive& ar) {
    graphics_key.Deserialize(ar);

    GraphicsPipeline::SerializationSupport sdata{};
    sdata.Deserialize(ar);

    // Nothing of a pipeline before this one that could not be loaded to its end
    for (u32 i = 0; i < MaxShaderStages; ++i) {
        infos[i] = nullptr;
        modules[i] = VkShaderModule{};
    }
    fetch_shader = nullptr;

    for (int stage_idx = 0; stage_idx < MaxShaderStages; ++stage_idx) {
        const size_t& hash = graphics_key.stage_hashes[stage_idx];
        if (!hash) {
            continue;
        }

        char meta_name[32];
        snprintf(meta_name, sizeof(meta_name), "0x%016" PRIx64, static_cast<u64>(hash));
        const Common::Span<const u8> meta_blob =
            Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta, meta_name);
        if (meta_blob.empty()) {
            return false;
        }

        Serialization::Archive meta_ar{meta_blob};

        if (!LoadPipelineStage(meta_ar, stage_idx)) {
            return false;
        }
    }

    const u64 pipeline_hash = graphics_key.Hash();
    ASSERT(!FindGraphicsPipeline(graphics_key, pipeline_hash));
    ptr_table_insert(&graphics_pipelines, pipeline_hash,
                     new GraphicsPipeline(*instance, *scheduler, *desc_heap, profile, graphics_key,
                                          static_cast<VkPipelineCache>(pipeline_cache), infos,
                                          runtime_infos, fetch_shader, modules, sdata, true));

    for (u32 i = 0; i < MaxShaderStages; ++i) {
        infos[i] = nullptr;
        modules[i] = VkShaderModule{};
    }
    fetch_shader = nullptr;

    return true;
}

bool PipelineCache::LoadPipelineStage(Serialization::Archive& ar, size_t stage) {
    std::unique_ptr<Program> program = std::make_unique<Program>();
    Shader::StageSpecialization spec{};
    size_t perm_idx{};
    if (!LoadShaderMeta(ar, program->info, spec, perm_idx)) {
        return false;
    }

    // Mapped where it lies: a mapping starts on a page, so the words are aligned
    char spv_name[48];
    snprintf(spv_name, sizeof(spv_name), "0x%016" PRIx64 "_%zu", program->info.pgm_hash, perm_idx);
    const Common::Span<const u8> spv_blob =
        Storage::DataBase::Instance().Load(Storage::BlobType::ShaderBinary, spv_name);
    if (spv_blob.size() < sizeof(u32)) {
        return false;
    }
    const Common::Span<const u32> spv{reinterpret_cast<const u32*>(spv_blob.data()),
                                      spv_blob.size() / sizeof(u32)};

    const auto make_module = [&]() -> ShaderModuleHandle {
        return front.unpack_module
                   ? front.unpack_module(front.ctx, spv_blob.data(), spv_blob.size())
                   : static_cast<ShaderModuleHandle>(CompileSPV(spv, instance->GetDevice()));
    };

    // Permutation hash depends on shader variation index. To prevent collisions, we need insert it
    // at the exact position rather than append

    ShaderModuleHandle module{};

    Program* cached = FindProgram(program->info.pgm_hash);
    if (!cached) {
        module = make_module();
        if (!module) {
            return false;
        }
        cached = program.release();
        ptr_table_insert(&program_cache, cached->info.pgm_hash, cached);
    } else {
        u32 idx = 0;
        while (idx < cached->modules.size() &&
               !cached->modules[idx].spec.DoesFor(spec.runtime_info, &spec.fetch_shader_data,
                                                  spec.key)) {
            ++idx;
        }
        if (idx < cached->modules.size()) {
            // A matching permutation is valid only at its original index. A different index means
            // the store holds entries from more than one cache generation, so this pipeline is
            // left to compile at runtime.
            if (perm_idx != idx) {
                LOG_WARNING(
                    Render_Vulkan,
                    "Cached permutation %zu of %s_%" PRIx64 " conflicts with index %u, skipping "
                    "preload",
                    perm_idx, Shader::NameOf(program->info.hw_stage), program->info.pgm_hash, idx);
                return false;
            }
            module = cached->modules[idx].module;
        } else {
            module = make_module();
            if (!module) {
                return false;
            }
        }
    }
    cached->InsertPermut(module, std::move(spec), perm_idx, true);

    infos[stage] = &cached->info;
    modules[stage] = module;
    // The pipeline goes by it too: without, one whose vertex shader stores positions for the
    // motion vectors was never told where to, and the GPU wrote them anywhere
    runtime_infos[stage] = cached->modules[perm_idx].spec.runtime_info;
    if (Shader::Gcn::FetchShaderData& fetch = cached->modules[perm_idx].spec.fetch_shader_data;
        !fetch.Empty()) {
        fetch_shader = &fetch;
    }

    return true;
}

ShaderModuleHandle PipelineCache::LoadKeptStage(u64 perm_hash) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return {};
    }
    char meta_name[32];
    snprintf(meta_name, sizeof(meta_name), "0x%016" PRIx64, perm_hash);
    const Common::Span<const u8> meta_blob =
        Storage::DataBase::Instance().Load(Storage::BlobType::ShaderMeta, meta_name);
    if (meta_blob.empty()) {
        return {};
    }
    Serialization::Archive meta_ar{meta_blob};
    const bool is_loaded = LoadPipelineStage(meta_ar, 0);
    const ShaderModuleHandle module = is_loaded ? modules[0] : ShaderModuleHandle{};
    // Nothing of a draw's is left behind
    infos[0] = nullptr;
    modules[0] = ShaderModuleHandle{};
    fetch_shader = nullptr;
    return module;
}

bool PipelineCache::OpenKept() {
    if (!emu_settings_get_pipeline_cache_enabled()) {
        return false;
    }

    Storage::DataBase::Instance().Open(front.pack_name ? front.pack_name
                                                       : Storage::DataBase::VulkanPack);

    // The shaders kept are the shader recompiler's output, and the rest of the renderer reads
    // them as this build lays them out: a cache another build of the core made is started
    // again, where it was read as if this one had made it (Bloodborne crashed in its own code
    // on the shaders an earlier build had kept)
    {
        const char* const build = Common::g_scm_rev[0] ? Common::g_scm_rev : Common::g_scm_date;
        const size_t build_len = strlen(build);
        bool same_build = false;
        {
            // Let go before the files are removed: Windows keeps a mapped file
            const Common::Span<const u8> stamp =
                Storage::DataBase::Instance().Load(Storage::BlobType::ShaderProfile, "build");
            same_build = !stamp.empty() && stamp.size() == build_len &&
                         memcmp(stamp.data(), build, build_len) == 0;
            if (!stamp.empty() && !same_build) {
                LOG_INFO(Render, "Pipeline cache made by another build: started again");
            }
        }
        if (!same_build) {
            Storage::DataBase::Instance().Clear();
            Storage::DataBase::Instance().SaveCopy(Storage::BlobType::ShaderProfile, "build", build,
                                                   build_len);
            Storage::DataBase::Instance().SaveCopy(Storage::BlobType::ShaderProfile, "profile",
                                                   &profile, sizeof(profile));
            return false;
        }
    }

    // Check if cache is compatible
    const Common::Span<const u8> profile_data =
        Storage::DataBase::Instance().Load(Storage::BlobType::ShaderProfile, "profile");
    if (profile_data.empty()) {
        Storage::DataBase::Instance().SaveCopy(Storage::BlobType::ShaderProfile, "profile",
                                               &profile, sizeof(profile));
        return false;
    }
    if (profile_data.size() != sizeof(Shader::Profile)) {
        LOG_WARNING(Render,
                    "Pipeline cache profile has unexpected size (%zu != %llu). Ignoring the cache",
                    profile_data.size(), static_cast<unsigned long long>(sizeof(Shader::Profile)));
        Storage::DataBase::Instance().Close();
        return false;
    }

    Shader::Profile cached_profile{};
    memcpy(&cached_profile, profile_data.data(), sizeof(cached_profile));
    // Its fields follow each other without gaps; behind the last there may be one
    if (memcmp(&cached_profile, &profile,
               offsetof(Shader::Profile, numbers_from_draw_start) + sizeof(bool)) != 0) {
        LOG_WARNING(Render,
                    "Pipeline cache isn't compatible with current system. Ignoring the cache");
        Storage::DataBase::Instance().Close();
        return false;
    }
    return true;
}

void PipelineCache::WarmUp() {
    if (!OpenKept()) {
        return;
    }

    // The pipelines loaded below are made into the driver's cache as it was kept
    CreateDriverCache(true);

    u32 num_pipelines{};
    u32 num_total_pipelines{};

    WarmUpCount count{this, 0, 0};
    Storage::DataBase::Instance().ForEachBlob(Storage::BlobType::PipelineKey, WarmUpBlob, &count);
    num_pipelines = count.loaded;
    num_total_pipelines = count.total;

    LOG_INFO(Render, "Preloaded %u pipelines", num_pipelines);
    if (num_total_pipelines > num_pipelines) {
        LOG_WARNING(Render, "%u stale pipelines were found. Consider re-generating the cache",
                    num_total_pipelines - num_pipelines);
    }
}

void PipelineCache::WarmHelpers(vk_helpers_t* helpers) {
    struct Warmed {
        vk_helpers_t* helpers;
        u32 noted;
    } warmed{helpers, 0};
    helpers->driver_cache = pipeline_cache;
    const u32 usual = vk_helpers_make_usual(helpers);
    if (Storage::DataBase::Instance().IsOpened()) {
        Storage::DataBase::Instance().ForEachBlob(
            Storage::BlobType::HelperNote,
            [](void* user, Common::Span<const u8> note) {
                Warmed& to = *static_cast<Warmed*>(user);
                to.noted += vk_helpers_make_noted(to.helpers, note.data(), note.size());
            },
            &warmed);
    }
    LOG_INFO(Render_Vulkan, "Made %u usual pipelines of the renderer's own and %u noted", usual,
             warmed.noted);
}

void PipelineCache::WarmUpBlob(void* user, Common::Span<const u8> data) {
    WarmUpCount& count = *static_cast<WarmUpCount*>(user);
    ++count.total;

    Serialization::Archive ar{data};
    Serialization::Reader pldata{ar};

    u32 version{};
    pldata.Read(version);
    if (version != Serialization::PipelineKeyVersion) {
        return;
    }

    u32 is_compute{};
    pldata.Read(is_compute);

    bool result{};
    if (is_compute) {
        result = count.cache->LoadComputePipeline(ar);
    } else {
        result = count.cache->LoadGraphicsPipeline(ar);
    }
    if (result) {
        ++count.loaded;
    }
}

void PipelineCache::Sync() {
    Storage::DataBase::Instance().Close();
}

} // namespace Vulkan

namespace Shader {

/// Calls @io with each list of a shader's resources, of which only those there are are kept, and
/// the bytes of them; false if there are more than the list has room for
template <typename InfoT, typename Io>
static bool EachList(InfoT& info, Io&& io) {
    const auto list = [&](auto& resources, u32 count) {
        if (count > sizeof(resources) / sizeof(resources[0])) {
            return false;
        }
        io(&resources[0], count * sizeof(resources[0]));
        return true;
    };
    return list(info.buffers, info.buffer_count) && list(info.images, info.image_count) &&
           list(info.samplers, info.sampler_count) && list(info.fmasks, info.fmask_count);
}

// What the translation found, so that a pipeline from the cache is described as the one compiled
// was
void Info::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer info{ar};

    info.Write(static_cast<const gcn_info_t*>(this), GCN_INFO_HEAD_SIZE);
    EachList(*this, [&](const auto* list, size_t size) { info.Write(list, size); });
    info.Write(flat_count);
    info.Write(flat, flat_count * sizeof(u32));
    // The walker as it was made, not as a fault may have changed it since
    const size_t walker_size = walker ? walker->walker_size : 0;
    info.Write(walker_size);
    if (walker) {
        info.Write(walker->walker_made, walker_size);
    }
}

/// More words than any shader reads through its user data: a count that is none of ours
static constexpr u32 FlatWordsKept = 1u << 20;

bool Info::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader info{ar};

    info.Read(static_cast<gcn_info_t*>(this), GCN_INFO_HEAD_SIZE);
    if (!EachList(*this, [&](auto* list, size_t size) { info.Read(list, size); })) {
        return false;
    }
    u32 count{};
    info.Read(count);
    if (flat_words < NUM_USER_DATA_REGS || flat_words > count || count > FlatWordsKept) {
        return false;
    }
    gcn_info_size_flat(this, count);
    info.Read(flat, count * sizeof(u32));
    size_t walker_size{};
    info.Read(walker_size);
    walker = nullptr;
    if (walker_size) {
        // Looked up where it lies in the file
        const u8* const made = ar.ReadPtr();
        ar.Advance(walker_size);
        walker = srt_shared_walker(made, walker_size);
        if (!walker) {
            return false;
        }
    }
    return true;
}

void Gcn::FetchShaderData::Serialize(Serialization::Archive& ar) const {
    constexpr size_t head = offsetof(gcn_fetch_t, attributes);
    Serialization::Writer fetch{ar};
    ar.Grow(head + num_attributes * sizeof(attributes[0]) + num_ones * sizeof(ones[0]));
    fetch.Write(static_cast<const gcn_fetch_t*>(this), head);
    fetch.Write(attributes, num_attributes * sizeof(attributes[0]));
    fetch.Write(ones, num_ones * sizeof(ones[0]));
}

bool Gcn::FetchShaderData::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader fetch{ar};
    fetch.Read(static_cast<gcn_fetch_t*>(this), offsetof(gcn_fetch_t, attributes));
    if (num_attributes > GCN_FETCH_ATTRIBUTES_MAX || num_ones > GCN_FETCH_ATTRIBUTES_MAX) {
        return false;
    }
    fetch.Read(attributes, num_attributes * sizeof(attributes[0]));
    fetch.Read(ones, num_ones * sizeof(ones[0]));
    return true;
}

void StageSpecialization::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer spec{ar};
    spec.Write(runtime_info);
    fetch_shader_data.Serialize(ar);
    const size_t key_size = gcn_key_size(&key);
    spec.Write(key_size);
    spec.Write(&key, key_size);
}

bool StageSpecialization::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader spec{ar};
    spec.Read(runtime_info);
    if (!fetch_shader_data.Deserialize(ar)) {
        return false;
    }
    size_t key_size{};
    spec.Read(key_size);
    if (key_size > sizeof(key)) {
        return false;
    }
    spec.Read(&key, key_size);
    return gcn_key_is_whole(&key, key_size);
}

} // namespace Shader
