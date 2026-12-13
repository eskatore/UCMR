#include <array>
#include <atomic>
#include <string_view>
#include <cstdio>
#include <algorithm>
#include <unordered_map>
#include <chrono>
#include <mutex>
#ifndef _WIN32
#include <dlfcn.h>
#endif
// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <boost/container/small_vector.hpp>
#include <fmt/format.h>
#include "core/emulator_settings.h"
#include "gow3_toggles.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_copy_region.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "video_core/renderer_vulkan/vk_scene_resolution.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/blit_helper.h"
#include "video_core/texture_cache/image.h"

#include <vulkan/vulkan_format_traits.hpp>

namespace Vulkan {

static vk::ImageType ConvertImageType(AmdGpu::ImageType type) noexcept {
    switch (type) {
    case AmdGpu::ImageType::Color1D:
    case AmdGpu::ImageType::Color1DArray:
        return vk::ImageType::e1D;
    case AmdGpu::ImageType::Color2D:
    case AmdGpu::ImageType::Color2DMsaa:
    case AmdGpu::ImageType::Color2DArray:
        return vk::ImageType::e2D;
    case AmdGpu::ImageType::Color3D:
        return vk::ImageType::e3D;
    default:
        UNREACHABLE_MSG("Unexpected image type {}", u32(type));
    }
}

static std::pair<u32, u32> SanitizeCopyLayers(const VideoCore::ImageInfo& src_info,
                                              const VideoCore::ImageInfo& dst_info,
                                              const u32 depth) {
    const auto vk_src_type = ConvertImageType(src_info.type);
    const auto vk_dst_type = ConvertImageType(dst_info.type);

    u32 src_layers = src_info.resources.layers;
    u32 dst_layers = dst_info.resources.layers;

    // 3D images can only use 1 layer.
    if (vk_src_type == vk::ImageType::e3D && src_layers != 1) {
        LOG_WARNING(Render_Vulkan, "Coercing copy 3D source layers {} to 1.", src_layers);
        src_layers = 1;
    }
    if (vk_dst_type == vk::ImageType::e3D && dst_layers != 1) {
        LOG_WARNING(Render_Vulkan, "Coercing copy 3D destination layers {} to 1.", dst_layers);
        dst_layers = 1;
    }

    // If the image type is equal, layer count must match. Take the minimum of both.
    if (vk_src_type == vk_dst_type) {
        if (src_layers != dst_layers) {
            // gow3 11 Dec 2026: a fewer-layer source is the normal copy into an image made again
            // with more layers (TextureCache::ExpandImage, ResolveDepthOverlap): every source layer
            // is copied. A Mac U3 match printed it 6,620 times in 30 min (a depth array growing
            // 1 -> 16 layers about every 2 s), so that case is shown 8 times, then every 1000th
            // with the total. A copy that drops source layers is shown every time.
            static std::atomic<u64> grow_copies{0};
            const u64 grow = src_layers < dst_layers
                                 ? grow_copies.fetch_add(1, std::memory_order_relaxed) + 1
                                 : 0;
            if (grow == 0 || grow <= 8 || grow % 1000 == 0) {
                LOG_WARNING(Render_Vulkan,
                            "Coercing copy source layers {} and destination layers {} to "
                            "minimum{}.",
                            src_layers, dst_layers,
                            grow > 8 ? fmt::format(" ({} copies into a grown image so far)", grow)
                                     : std::string{});
            }
            src_layers = dst_layers = std::min(src_layers, dst_layers);
        }
    } else {
        // For 2D <-> 3D copies, 2D layer count must equal 3D depth.
        if (vk_src_type == vk::ImageType::e2D && vk_dst_type == vk::ImageType::e3D &&
            src_layers != depth) {
            LOG_WARNING(Render_Vulkan,
                        "Coercing copy 2D source layers {} to 3D destination depth {}", src_layers,
                        depth);
            src_layers = depth;
        }
        if (vk_src_type == vk::ImageType::e3D && vk_dst_type == vk::ImageType::e2D &&
            dst_layers != depth) {
            LOG_WARNING(Render_Vulkan,
                        "Coercing copy 2D destination layers {} to 3D source depth {}", dst_layers,
                        depth);
            dst_layers = depth;
        }
    }

    return std::make_pair(src_layers, dst_layers);
}

static u32 BufferImageCopySize(const vk::BufferImageCopy& copy, const vk::Format pixel_format) {
    const u32 row_length = copy.bufferRowLength ? copy.bufferRowLength : copy.imageExtent.width;
    const u32 height = copy.bufferImageHeight ? copy.bufferImageHeight : copy.imageExtent.height;

    const auto block = vk::blockExtent(pixel_format);
    const u32 block_size = vk::blockSize(pixel_format);
    const u32 row_pitch = (row_length / block[0]) * block_size;
    const u32 slice_pitch = (height / block[1]) * row_pitch;

    const u32 width_in_blocks = (copy.imageExtent.width + block[0] - 1) / block[0];
    const u32 height_in_blocks = (copy.imageExtent.height + block[1] - 1) / block[1];
    const u32 num_slices = copy.imageExtent.depth * copy.imageSubresource.layerCount;

    return (num_slices - 1) * slice_pitch + (height_in_blocks - 1) * row_pitch +
           width_in_blocks * block_size;
}

Runtime::Runtime(const Instance& instance_, Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_}, staging_pool{instance_, scheduler_} {
    blit_helper = std::make_unique<VideoCore::BlitHelper>(instance, scheduler);

    memory_barrier.dstStageMask = vk::PipelineStageFlagBits2::eAllCommands;
    memory_barrier.dstAccessMask =
        vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
}

void Runtime::TickFrame() {
    staging_pool.TickFrame();
}

// LOCAL DIAGNOSTIC (not for the PR): GOW3_COPY_SITES=1 prints, every 5 s, the callers of
// Runtime::CopyBuffer by bytes copied (offsets in the runtime image, for atos).
static void NoteCopySite(void* caller, u64 bytes, bool flushed, u64 regions) {
    static const bool on = [] {
        const char* env = std::getenv("GOW3_COPY_SITES");
        return env && env[0] == '1';
    }();
    if (!on) {
        return;
    }
    struct Entry {
        u64 calls = 0, bytes = 0, max = 0, flushes = 0, regions = 0, max_regions = 0, big = 0;
    };
    static std::mutex mutex;
    static std::unordered_map<uintptr_t, Entry> sites;
    static auto last = std::chrono::steady_clock::now();
    std::scoped_lock lock{mutex};
    uintptr_t site = reinterpret_cast<uintptr_t>(caller);
#ifndef _WIN32
    if (Dl_info info{}; dladdr(caller, &info) && info.dli_fbase) {
        site -= reinterpret_cast<uintptr_t>(info.dli_fbase);
    }
#endif
    auto& e = sites[site];
    ++e.calls;
    e.bytes += bytes;
    e.max = std::max(e.max, bytes);
    e.flushes += flushed;
    e.regions += regions;
    e.max_regions = std::max(e.max_regions, regions);
    e.big += regions > 256;
    if (const auto now = std::chrono::steady_clock::now(); now - last >= std::chrono::seconds{5}) {
        last = now;
        std::vector<std::pair<u64, uintptr_t>> order;
        for (const auto& [s, v] : sites) {
            order.emplace_back(v.bytes, s);
        }
        std::ranges::sort(order, std::greater{});
        std::string text;
        for (size_t i = 0; i < std::min<size_t>(order.size(), 8); ++i) {
            const auto& v = sites[order[i].second];
            text += fmt::format(" {:#x}: {} calls, {} KB, max {} KB, {} flushes, {} regions (max {}, {} calls over 256);",
                                order[i].second, v.calls, v.bytes >> 10, v.max >> 10, v.flushes,
                                v.regions, v.max_regions, v.big);
        }
        std::printf("Copy sites (5 s):%s\n", text.c_str());
        std::fflush(stdout);
        sites.clear();
    }
}


// LOCAL DIAGNOSTIC (not for the PR): copies listed while an effect trace runs (see
// GOW3_EFFECT_TRACE_TRIGGER in vk_rasterizer.cpp), each with its caller, regions, bytes, buffer
// sizes and the effect shader dispatched last before it (0: another dispatch came between).
std::atomic<int> g_copy_log_left{0};
std::atomic<u64> g_copy_after_effect{0};
static void NoteCopyTrace(void* caller, u64 regions, u64 bytes, u64 src_size, u64 dst_size,
                          u64 first_size) {
    const u64 effect = g_copy_after_effect.exchange(0);
    if (g_copy_log_left.load(std::memory_order_relaxed) <= 0) {
        return;
    }
    g_copy_log_left.fetch_sub(1);
    uintptr_t site = reinterpret_cast<uintptr_t>(caller);
#ifndef _WIN32
    if (Dl_info info{}; dladdr(caller, &info) && info.dli_fbase) {
        site -= reinterpret_cast<uintptr_t>(info.dli_fbase);
    }
#endif
    std::printf("Copy trace: caller %#llx, %llu regions, %llu bytes (first %llu), src %llu KB, dst %llu KB, after effect %08llx\n",
                static_cast<unsigned long long>(site), static_cast<unsigned long long>(regions),
                static_cast<unsigned long long>(bytes), static_cast<unsigned long long>(first_size),
                static_cast<unsigned long long>(src_size >> 10),
                static_cast<unsigned long long>(dst_size >> 10),
                static_cast<unsigned long long>(effect));
    std::fflush(stdout);
}
void Runtime::CopyBuffer(const VideoCore::Buffer* src, const VideoCore::Buffer* dst,
                         std::span<const vk::BufferCopy> copies, std::source_location where) {
    scheduler.EndRendering();
    void* const copy_caller = __builtin_return_address(0);

    // gow3: many regions (HLE copy shaders) are tracked as one bounding range per buffer:
    // conservative for barriers, and two tree lookups instead of two per region.
    const bool bounded = copies.size() > 4;
    u64 src_min = ~0ULL, src_max = 0, dst_min = ~0ULL, dst_max = 0;
    if (bounded) {
        for (const auto& copy : copies) {
            src_min = std::min<u64>(src_min, copy.srcOffset);
            src_max = std::max<u64>(src_max, copy.srcOffset + copy.size);
            dst_min = std::min<u64>(dst_min, copy.dstOffset);
            dst_max = std::max<u64>(dst_max, copy.dstOffset + copy.size);
        }
    }

    bool needs_flush{};
    if (bounded) {
        needs_flush = IsBufferAccessed(src, src_min, src_max - src_min) ||
                      IsBufferAccessed(dst, dst_min, dst_max - dst_min, true);
    } else {
        for (const auto& copy : copies) {
            needs_flush |= IsBufferAccessed(src, copy.srcOffset, copy.size);
            needs_flush |= IsBufferAccessed(dst, copy.dstOffset, copy.size, true);
        }
    }
    if (needs_flush) {
        FlushBarriers();
    }
    {
        u64 bytes = 0;
        for (const auto& copy : copies) {
            bytes += copy.size;
        }
        NoteCopySite(copy_caller, bytes, needs_flush, copies.size());
        NoteCopyTrace(copy_caller, copies.size(), bytes, src->SizeBytes(), dst->SizeBytes(),
                      copies.empty() ? 0 : copies[0].size); // LOCAL DIAGNOSTIC
    }
    if (BarrierStatsEnabled()) {
        u64 bytes = 0;
        for (const auto& copy : copies) {
            bytes += copy.size;
        }
        NoteBarrierStat(1, bytes);
    }

    // GOW3_VK_MARKERS=1 (a test aid): each buffer copy names its caller, its regions and its
    // size in a debug label, so a GPU trace (Instruments on a Mac, RenderDoc) says which copy
    // it shows. Empty, and nothing extra recorded, without the switch.
    std::array<char, 96> label{};
    static const bool markers = EmulatorSettings.IsVkHostMarkersEnabled();
    if (markers) {
        u64 bytes = 0;
        for (const auto& copy : copies) {
            bytes += copy.size;
        }
        std::string_view file = where.file_name();
        if (const auto slash = file.find_last_of("/\\"); slash != std::string_view::npos) {
            file.remove_prefix(slash + 1);
        }
        fmt::format_to_n(label.data(), label.size() - 1,
                         "copy {}:{} {} regions {} KB src {} MB dst {} MB", file, where.line(),
                         copies.size(), (bytes + 1023) >> 10, src->SizeBytes() >> 20,
                         dst->SizeBytes() >> 20);
    }
    // LOCAL DIAGNOSTIC (not for the PR): GOW3_COPY_TWICE=1 records every buffer copy twice (the
    // same regions again), to see whether a long GPU interval grows with the copies. A value other
    // than 1 doubles only the copies made from that source line (for example 4644).
    static const int copy_twice_line = [] {
        const char* env = std::getenv("GOW3_COPY_TWICE");
        return env ? std::atoi(env) : 0;
    }();
    const bool copy_twice = copy_twice_line == 1 ||
                            (copy_twice_line > 1 && where.line() == static_cast<u32>(copy_twice_line));
    // LOCAL DIAGNOSTIC (not for the PR): GOW3_COPY_SKIP=<line> leaves out the copies made from that
    // source line (wrong data, a test of where a GPU stall sits only).
    static const int copy_skip_line = [] {
        const char* env = std::getenv("GOW3_COPY_SKIP");
        return env ? std::atoi(env) : 0;
    }();
    if (copy_skip_line > 0 && where.line() == static_cast<u32>(copy_skip_line)) {
        return;
    }
    scheduler.Record([src_handle = src->Handle(), dst_handle = dst->Handle(),
                      regions = scheduler.RecordData(copies), label, copy_twice](vk::CommandBuffer cmdbuf) {
        if (label[0]) {
            cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{.pLabelName = label.data()});
        }
        cmdbuf.copyBuffer(src_handle, dst_handle, regions.size(), regions.data());
        if (copy_twice) {
            cmdbuf.copyBuffer(src_handle, dst_handle, regions.size(), regions.data());
        }
        if (label[0]) {
            cmdbuf.endDebugUtilsLabelEXT();
        }
    });

    if (bounded) {
        AccessBuffer(src, src_min, src_max - src_min, vk::PipelineStageFlagBits2::eCopy,
                     vk::AccessFlagBits2::eTransferRead);
        AccessBuffer(dst, dst_min, dst_max - dst_min, vk::PipelineStageFlagBits2::eCopy,
                     vk::AccessFlagBits2::eTransferWrite);
        return;
    }
    for (const auto& copy : copies) {
        AccessBuffer(src, copy.srcOffset, copy.size, vk::PipelineStageFlagBits2::eCopy,
                     vk::AccessFlagBits2::eTransferRead);
        AccessBuffer(dst, copy.dstOffset, copy.size, vk::PipelineStageFlagBits2::eCopy,
                     vk::AccessFlagBits2::eTransferWrite);
    }
}

void Runtime::FillBuffer(const VideoCore::Buffer* dst, u64 offset, u64 size, u32 value) {
    { // LOCAL DIAGNOSTIC (not for the PR): GOW3_FILL_LOG=1 lists GPU fills of 4 KB or more (the
      // first 400); GOW3_FILL_SKIP_MIN=<bytes> drops GPU fills of that size or more.
        static const bool log = [] {
            const char* env = std::getenv("GOW3_FILL_LOG");
            return env && env[0] == '1';
        }();
        static const u64 skip_min = [] {
            const char* env = std::getenv("GOW3_FILL_SKIP_MIN");
            return env ? std::strtoull(env, nullptr, 0) : 0ull;
        }();
        static int logged = 0;
        if (log && size >= 4096 && logged < 400) {
            ++logged;
            std::printf("GPU fill: %llu bytes (%llu KB) value %#x at %llu in a %llu KB buffer\n",
                        static_cast<unsigned long long>(size),
                        static_cast<unsigned long long>(size >> 10), value,
                        static_cast<unsigned long long>(offset),
                        static_cast<unsigned long long>(dst->SizeBytes() >> 10));
            std::fflush(stdout);
        }
        if (skip_min && size >= skip_min) {
            return;
        }
    }
    scheduler.EndRendering();

    if (IsBufferAccessed(dst, offset, size, true)) {
        FlushBarriers();
    }

    scheduler.Record([handle = dst->Handle(), offset, size, value](vk::CommandBuffer cmdbuf) {
        cmdbuf.fillBuffer(handle, offset, size, value);
    });

    AccessBuffer(dst, offset, size, vk::PipelineStageFlagBits2::eClear,
                 vk::AccessFlagBits2::eTransferWrite);
}

void Runtime::InlineData(VideoCore::Buffer* dst, u64 offset, u32 value) {
    scheduler.EndRendering();

    if (IsBufferAccessed(dst, offset, sizeof(value), true)) {
        FlushBarriers();
    }

    scheduler.Record([handle = dst->Handle(), offset, value](vk::CommandBuffer cmdbuf) {
        cmdbuf.updateBuffer(handle, offset, sizeof(value), &value);
    });

    AccessBuffer(dst, offset, sizeof(value), vk::PipelineStageFlagBits2::eCopy,
                 vk::AccessFlagBits2::eTransferWrite);
}

bool Runtime::Transit(VideoCore::Image* image, vk::ImageLayout dst_layout,
                      vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access,
                      std::optional<VideoCore::SubresourceRange> subres_range) {
    BeforeImageAccess();
    if (scene_targets) scene_targets->NativeAccess(*image, dst_access);
    const size_t prev_num_barriers = static_cast<size_t>(image_barriers.size());
    // gow3 diagnostics (GOW3_TRACE_IMAGE=<hex guest address>): this image's transitions.
    static const u64 trace_address = [] {
        const char* env = std::getenv("GOW3_TRACE_IMAGE");
        return env ? std::strtoull(env, nullptr, 16) : 0ULL;
    }();
    const bool trace = trace_address && image->info.guest_address == trace_address;
    const auto before = image->backing->state;
    image->GetBarriers(image_barriers, dst_layout, dst_access, dst_stage, subres_range);
    if (trace) {
        static std::atomic<int> lines{0};
        if (lines.fetch_add(1) < 300) {
            std::printf("Trace image: transit %s/%s/%s -> %s/%s/%s, barrier %d, caller %p\n",
                        vk::to_string(before.layout).c_str(), vk::to_string(before.access_mask).c_str(),
                        vk::to_string(before.pl_stage).c_str(), vk::to_string(dst_layout).c_str(),
                        vk::to_string(dst_access).c_str(), vk::to_string(dst_stage).c_str(),
                        int(image_barriers.size() != prev_num_barriers), __builtin_return_address(0));
            std::fflush(stdout);
        }
    }
    return image_barriers.size() != prev_num_barriers;
}

Runtime::TransferMark::TransferMark(Runtime& runtime, const char* what,
                                    const VideoCore::Image& image) {
    profiler = GpuProfiler::Get();
    if (!profiler || !profiler->Records(&runtime.scheduler)) {
        profiler = nullptr;
        return;
    }
    resume = profiler->Current();
    const auto& info = image.info;
    const u64 key = (u64(reinterpret_cast<uintptr_t>(what)) << 20) ^
                    (u64(info.pixel_format) << 40) ^ (u64(info.size.width) << 16) ^
                    info.size.height ^ 0x7A5Full;
    profiler->Mark(key, [&] {
        return fmt::format("{} {} {}x{}", what, vk::to_string(info.pixel_format),
                           info.size.width, info.size.height);
    });
}

Runtime::TransferMark::~TransferMark() {
    if (profiler && resume) {
        profiler->Resume(resume);
    }
}

void Runtime::UploadImage(VideoCore::Image* dst, const VideoCore::Buffer* src,
                          std::span<const vk::BufferImageCopy> upload_copies) {
    SetBackingSamples(dst, dst->info.num_samples, false);
    scheduler.EndRendering();
    const TransferMark mark{*this, "image upload", *dst};

    bool needs_flush =
        Transit(dst, vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferWrite);
    for (const auto& copy : upload_copies) {
        const auto copy_size = BufferImageCopySize(copy, dst->info.pixel_format);
        needs_flush |= IsBufferAccessed(src, copy.bufferOffset, copy_size);
    }
    if (needs_flush) {
        FlushBarriers();
    }

    scheduler.Record([src_handle = src->Handle(), image = dst->GetImage(),
                      regions = scheduler.RecordData(upload_copies)](vk::CommandBuffer cmdbuf) {
        cmdbuf.copyBufferToImage(src_handle, image, vk::ImageLayout::eTransferDstOptimal,
                                 regions.size(), regions.data());
    });

    for (const auto& copy : upload_copies) {
        const auto copy_size = BufferImageCopySize(copy, dst->info.pixel_format);
        AccessBuffer(src, copy.bufferOffset, copy_size, vk::PipelineStageFlagBits2::eCopy,
                     vk::AccessFlagBits2::eTransferRead);
    }

    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyAliasImage(VideoCore::Image* src, VideoCore::Image* dst,
                             const vk::Extent3D& extent) {
    SetBackingSamples(src, src->info.num_samples);
    SetBackingSamples(dst, dst->info.num_samples);
    scheduler.EndRendering();
    const TransferMark mark{*this, "image alias copy", *dst};
    const u32 layers = std::min(src->info.resources.layers, dst->info.resources.layers);
    const vk::ImageCopy region{
        .srcSubresource{.aspectMask = vk::ImageAspectFlagBits::eColor, .layerCount = layers},
        .dstSubresource{.aspectMask = vk::ImageAspectFlagBits::eColor, .layerCount = layers},
        .extent = extent,
    };
    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal,
                           vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
    if (needs_flush) {
        FlushBarriers();
    }
    scheduler.Record([src_image = src->GetImage(), dst_image = dst->GetImage(),
                      region](vk::CommandBuffer cmdbuf) {
        cmdbuf.copyImage(src_image, vk::ImageLayout::eTransferSrcOptimal, dst_image,
                         vk::ImageLayout::eTransferDstOptimal, region);
    });
}

void Runtime::DownloadImage(VideoCore::Image* src, const VideoCore::Buffer* dst,
                            std::span<const vk::BufferImageCopy> download_copies) {
    SetBackingSamples(src, src->info.num_samples);
    scheduler.EndRendering();
    const TransferMark mark{*this, "image download", *src};

    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    for (const auto& copy : download_copies) {
        const auto copy_size = BufferImageCopySize(copy, src->info.pixel_format);
        needs_flush |= IsBufferAccessed(dst, copy.bufferOffset, copy_size, true);
    }
    if (needs_flush) {
        FlushBarriers();
    }

    scheduler.Record([image = src->GetImage(), buffer = dst->Handle(),
                      regions = scheduler.RecordData(download_copies)](vk::CommandBuffer cmdbuf) {
        cmdbuf.copyImageToBuffer(image, vk::ImageLayout::eTransferSrcOptimal, buffer,
                                 regions.size(), regions.data());
    });

    for (const auto& copy : download_copies) {
        const auto copy_size = BufferImageCopySize(copy, src->info.pixel_format);
        AccessBuffer(dst, copy.bufferOffset, copy_size, vk::PipelineStageFlagBits2::eCopy,
                     vk::AccessFlagBits2::eTransferWrite);
    }
}

void Runtime::CopyImage(VideoCore::Image* src, VideoCore::Image* dst) {
    const u32 num_mips = std::min(src->info.resources.levels, dst->info.resources.levels);

    // Format mismatch warning (safe but useful)
    if (src->info.pixel_format != dst->info.pixel_format) {
        LOG_DEBUG(Render_Vulkan,
                  "Copy between different formats: src={}, dst={}. "
                  "Result may be undefined.",
                  vk::to_string(src->info.pixel_format), vk::to_string(dst->info.pixel_format));
    }

    const u32 base_width = src->info.size.width;
    const u32 base_height = src->info.size.height;
    const u32 base_depth =
        dst->info.type == AmdGpu::ImageType::Color3D ? dst->info.size.depth : src->info.size.depth;

    // Match sample count before copying
    SetBackingSamples(dst, dst->info.num_samples, false);
    SetBackingSamples(src, src->info.num_samples);

    boost::container::small_vector<vk::ImageCopy, 8> regions;

    const vk::ImageAspectFlags src_aspect = src->aspect_mask & ~vk::ImageAspectFlagBits::eStencil;
    const vk::ImageAspectFlags dst_aspect = dst->aspect_mask & ~vk::ImageAspectFlagBits::eStencil;

    const bool src_is_2d = ConvertImageType(src->info.type) == vk::ImageType::e2D;
    const bool src_is_3d = ConvertImageType(src->info.type) == vk::ImageType::e3D;

    const bool dst_is_2d = ConvertImageType(dst->info.type) == vk::ImageType::e2D;
    const bool dst_is_3d = ConvertImageType(dst->info.type) == vk::ImageType::e3D;

    const bool is_2d_to_3d = src_is_2d && dst_is_3d;
    const bool is_3d_to_2d = src_is_3d && dst_is_2d;
    const bool is_same_type = !is_2d_to_3d && !is_3d_to_2d;

    for (u32 mip = 0; mip < num_mips; ++mip) {
        const u32 mip_w = std::max(base_width >> mip, 1u);
        const u32 mip_h = std::max(base_height >> mip, 1u);
        const u32 mip_d = std::max(base_depth >> mip, 1u);

        const auto [src_layers, dst_layers] = SanitizeCopyLayers(src->info, dst->info, mip_d);

        vk::ImageCopy region{};
        region.srcSubresource.aspectMask = src_aspect;
        region.srcSubresource.mipLevel = mip;
        region.srcSubresource.baseArrayLayer = 0;
        region.dstSubresource.aspectMask = dst_aspect;
        region.dstSubresource.mipLevel = mip;
        region.dstSubresource.baseArrayLayer = 0;

        if (is_same_type) {
            // 2D->2D OR 3D->3D
            if (src_is_3d) {
                // 3D images must use layerCount=1
                region.srcSubresource.layerCount = 1;
                region.dstSubresource.layerCount = 1;
                region.extent = vk::Extent3D(mip_w, mip_h, mip_d);
            } else {
                // Array images
                const u32 copy_layers = std::min(src_layers, dst_layers);
                region.srcSubresource.layerCount = copy_layers;
                region.dstSubresource.layerCount = copy_layers;
                region.extent = vk::Extent3D(mip_w, mip_h, 1);
            }
        } else if (is_2d_to_3d) {
            // 2D array -> 3D volume
            region.srcSubresource.layerCount = src_layers;
            region.dstSubresource.layerCount = 1;
            region.extent = vk::Extent3D(mip_w, mip_h, src_layers);
        } else if (is_3d_to_2d) {
            // 3D volume -> 2D array
            region.srcSubresource.layerCount = 1;
            region.dstSubresource.layerCount = dst_layers;
            region.extent = vk::Extent3D(mip_w, mip_h, dst_layers);
        }

        regions.push_back(region);
    }

    // gow3 12 Dec 2026: every region within both images as Vulkan holds them (vk_copy_region.h);
    // a region that does not fit is cut to fit or dropped, and named in the log (the first 16,
    // then every 1000th).
    if (!src->backing || !dst->backing || !src->GetImage() || !dst->GetImage()) {
        std::printf("Image copy skipped: no Vulkan image (source %p, destination %p)\n",
                    static_cast<void*>(src->backing), static_cast<void*>(dst->backing));
        return;
    }
    {
        const vk::ImageCreateInfo& src_ci = src->backing->image.image_ci;
        const vk::ImageCreateInfo& dst_ci = dst->backing->image.image_ci;
        static std::atomic<u64> fitted{0};
        const auto fit = [&](vk::ImageCopy& region) {
            const vk::ImageCopy asked = region;
            const bool kept = FitCopyRegion(region, src_ci, dst_ci);
            if (!kept || region != asked) {
                const u64 count = fitted.fetch_add(1, std::memory_order_relaxed) + 1;
                if (count <= 16 || count % 1000 == 0) {
                    std::printf(
                        "Image copy %s (%llu so far): %s %ux%ux%u mips %u layers %u samples %u -> "
                        "%s %ux%ux%u mips %u layers %u samples %u; mip %u, %ux%ux%u layers %u/%u "
                        "-> %ux%ux%u layers %u/%u\n",
                        kept ? "cut to fit both images" : "dropped",
                        static_cast<unsigned long long>(count), vk::to_string(src_ci.format).c_str(),
                        src_ci.extent.width, src_ci.extent.height, src_ci.extent.depth,
                        src_ci.mipLevels, src_ci.arrayLayers, u32(src_ci.samples),
                        vk::to_string(dst_ci.format).c_str(), dst_ci.extent.width,
                        dst_ci.extent.height, dst_ci.extent.depth, dst_ci.mipLevels,
                        dst_ci.arrayLayers, u32(dst_ci.samples), asked.srcSubresource.mipLevel,
                        asked.extent.width, asked.extent.height, asked.extent.depth,
                        asked.srcSubresource.layerCount, asked.dstSubresource.layerCount,
                        region.extent.width, region.extent.height, region.extent.depth,
                        region.srcSubresource.layerCount, region.dstSubresource.layerCount);
                }
            }
            return kept;
        };
        u32 left = 0;
        for (vk::ImageCopy& region : regions) {
            if (fit(region)) {
                regions[left++] = region;
            }
        }
        regions.resize(left);
        if (regions.empty()) {
            return;
        }
    }

    scheduler.EndRendering();

    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal,
                           vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
    if (needs_flush) {
        FlushBarriers();
    }

    scheduler.Record([src_image = src->GetImage(), dst_image = dst->GetImage(),
                      regions](vk::CommandBuffer cmdbuf) {
        cmdbuf.copyImage(src_image, vk::ImageLayout::eTransferSrcOptimal, dst_image,
                         vk::ImageLayout::eTransferDstOptimal, regions);
    });

    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyImageWithBuffer(VideoCore::Image* src, VideoCore::Image* dst,
                                  const VideoCore::Buffer* buffer, u64 offset) {
    const u32 num_mips = std::min(src->info.resources.levels, dst->info.resources.levels);
    const u32 num_layers = std::min(src->info.resources.layers, dst->info.resources.layers);
    ASSERT(src->info.resources.layers == dst->info.resources.layers && num_mips == 1);

    SetBackingSamples(dst, dst->info.num_samples, false);
    SetBackingSamples(src, src->info.num_samples);

    vk::BufferImageCopy buffer_copy = {
        .bufferOffset = offset,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource{
            .aspectMask = src->aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
            .mipLevel = 0u,
            .baseArrayLayer = 0,
            .layerCount = num_layers,
        },
        .imageOffset = {0, 0, 0},
        .imageExtent = {src->info.size.width, src->info.size.height, src->info.size.depth},
    };
    const auto copy_size = BufferImageCopySize(buffer_copy, src->info.pixel_format);

    scheduler.EndRendering();

    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal,
                           vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
    needs_flush |= IsBufferAccessed(buffer, offset, copy_size);
    if (needs_flush) {
        FlushBarriers();
    }

    const auto download_copy = buffer_copy;
    buffer_copy.imageSubresource.aspectMask = dst->aspect_mask & ~vk::ImageAspectFlagBits::eStencil;
    scheduler.Record([src_image = src->GetImage(), dst_image = dst->GetImage(),
                      handle = buffer->Handle(), download_copy,
                      upload_copy = buffer_copy](vk::CommandBuffer cmdbuf) {
        cmdbuf.copyImageToBuffer(src_image, vk::ImageLayout::eTransferSrcOptimal, handle,
                                 download_copy);
        const vk::MemoryBarrier2 post_copy_barrier = {
            .srcStageMask = vk::PipelineStageFlagBits2::eCopy,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eCopy,
            .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
        };
        cmdbuf.pipelineBarrier2(vk::DependencyInfo{
            .dependencyFlags = vk::DependencyFlagBits::eByRegion,
            .memoryBarrierCount = 1u,
            .pMemoryBarriers = &post_copy_barrier,
        });
        cmdbuf.copyBufferToImage(handle, dst_image, vk::ImageLayout::eTransferDstOptimal,
                                 upload_copy);
    });

    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyMip(VideoCore::Image* src, VideoCore::Image* dst, u32 mip, u32 slice) {
    const auto dst_dim = dst->info.props.is_block ? 2 : 0;
    const auto mip_block_w = std::max(dst->info.size.width >> (mip + dst_dim), 1u);
    const auto mip_block_h = std::max(dst->info.size.height >> (mip + dst_dim), 1u);
    const auto mip_block_p = std::max(dst->info.mips_layout[mip].pitch >> dst_dim, 1u);

    const auto src_dim = src->info.props.is_block ? 2 : 0;
    ASSERT(mip_block_w == (src->info.size.width >> src_dim));
    ASSERT(mip_block_h == (src->info.size.height >> src_dim));
    // gow3 24 Oct 2026 (GOW3_MIP_TARGETS): a target taken as a mip may have the wider pitch
    // (ImageInfo::MipOf); the copy below uses the sizes only.
    ASSERT(mip_block_p == (src->info.pitch >> src_dim) ||
           (VideoCore::ImageInfo::MipTargetsEnabled() && (src->info.pitch >> src_dim) > mip_block_p));

    const auto [src_layers, dst_layers] =
        SanitizeCopyLayers(src->info, dst->info, src->info.size.depth);

    const vk::ImageCopy image_copy{
        .srcSubresource{
            .aspectMask = src->aspect_mask,
            .mipLevel = 0,
            .baseArrayLayer = 0,
            .layerCount = src_layers,
        },
        .dstSubresource{
            .aspectMask = src->aspect_mask,
            .mipLevel = mip,
            .baseArrayLayer = slice,
            .layerCount = dst_layers,
        },
        .extent = {src->info.size.width, src->info.size.height, src->info.size.depth},
    };

    SetBackingSamples(dst, dst->info.num_samples);
    SetBackingSamples(src, src->info.num_samples);

    scheduler.EndRendering();

    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal,
                           vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
    if (needs_flush) {
        FlushBarriers();
    }

    scheduler.Record([src_image = src->GetImage(), dst_image = dst->GetImage(),
                      image_copy](vk::CommandBuffer cmdbuf) {
        cmdbuf.copyImage(src_image, vk::ImageLayout::eTransferSrcOptimal, dst_image,
                         vk::ImageLayout::eTransferDstOptimal, image_copy);
    });

    dst->flags |= (src->flags & VideoCore::ImageFlagBits::GpuModified);
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyColorAndDepth(VideoCore::Image* src, VideoCore::Image* dst) {
    if (src->info.num_samples == 1 && dst->info.num_samples == 1) {
        if (instance.IsMaintenance8Supported() ||
            src->info.props.is_depth == dst->info.props.is_depth) {
            CopyImage(src, dst);
        } else {
            // Perform depth from/to color copy using the intermediate copy buffer.
            static constexpr size_t COPY_BUFFER_SIZE = 128_MB;
            const auto copy_ref =
                staging_pool.Request(COPY_BUFFER_SIZE, VideoCore::MemoryType::DeviceLocal);
            CopyImageWithBuffer(src, dst, copy_ref.buffer, copy_ref.offset);
        }
    } else if (src->info.num_samples == 1 && dst->info.num_samples > 1 &&
               dst->info.props.is_depth) {
        // Perform a rendering pass to transfer the channels of source as samples in dest.
        bool needs_flush =
            Transit(src, vk::ImageLayout::eShaderReadOnlyOptimal,
                    vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);
        needs_flush |= Transit(dst, vk::ImageLayout::eDepthStencilAttachmentOptimal,
                               vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                                   vk::PipelineStageFlagBits2::eLateFragmentTests,
                               vk::AccessFlagBits2::eDepthStencilAttachmentWrite);
        if (needs_flush) {
            FlushBarriers();
        }

        blit_helper->ReinterpretColorAsMsDepth(
            dst->info.size.width, dst->info.size.height, dst->info.num_samples,
            src->info.pixel_format, dst->info.pixel_format, src->GetImage(), dst->GetImage());
    } else {
        LOG_WARNING(Render_Vulkan, "Unimplemented depth overlap copy");
    }
}

void Runtime::CopyDepthStencil(VideoCore::Image* src, VideoCore::Image* dst,
                               const VideoCore::SubresourceRange& sub_range) {
    scheduler.EndRendering();

    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal,
                           vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
    if (needs_flush) {
        FlushBarriers();
    }

    const auto aspect_mask = src->aspect_mask & dst->aspect_mask;

    const vk::ImageCopy region = {
        .srcSubresource{
            .aspectMask = aspect_mask,
            .mipLevel = 0,
            .baseArrayLayer = sub_range.base.layer,
            .layerCount = sub_range.extent.layers,
        },
        .srcOffset = {0, 0, 0},
        .dstSubresource{
            .aspectMask = aspect_mask,
            .mipLevel = 0,
            .baseArrayLayer = sub_range.base.layer,
            .layerCount = sub_range.extent.layers,
        },
        .dstOffset = {0, 0, 0},
        .extent = {dst->info.size.width, dst->info.size.height, 1},
    };

    scheduler.Record([src_image = src->GetImage(), dst_image = dst->GetImage(),
                      region](vk::CommandBuffer cmdbuf) {
        cmdbuf.copyImage(src_image, vk::ImageLayout::eTransferSrcOptimal, dst_image,
                         vk::ImageLayout::eTransferDstOptimal, region);
    });

    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::CopyStencil(VideoCore::Image* src, VideoCore::Image* dst) {
    scheduler.EndRendering();
    bool needs_flush =
        Transit(src, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eCopy,
                vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal,
                           vk::PipelineStageFlagBits2::eCopy, vk::AccessFlagBits2::eTransferWrite);
    if (needs_flush) {
        FlushBarriers();
    }
    const vk::ImageSubresourceLayers plane{
        .aspectMask = vk::ImageAspectFlagBits::eStencil,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    const vk::ImageCopy region = {
        .srcSubresource = plane,
        .srcOffset = {0, 0, 0},
        .dstSubresource = plane,
        .dstOffset = {0, 0, 0},
        .extent = {dst->info.size.width, dst->info.size.height, 1},
    };
    scheduler.Record([src_image = src->GetImage(), dst_image = dst->GetImage(),
                      region](vk::CommandBuffer cmdbuf) {
        cmdbuf.copyImage(src_image, vk::ImageLayout::eTransferSrcOptimal, dst_image,
                         vk::ImageLayout::eTransferDstOptimal, region);
    });
    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
}

void Runtime::ResolveImage(VideoCore::Image* src, VideoCore::Image* dst,
                           const VideoCore::SubresourceRange& src_range,
                           const VideoCore::SubresourceRange& dst_range) {
    SetBackingSamples(dst, 1, false);
    scheduler.EndRendering();

    const bool needs_resolve = src->backing->num_samples != 1;
    const auto dst_stage =
        needs_resolve ? vk::PipelineStageFlagBits2::eResolve : vk::PipelineStageFlagBits2::eCopy;

    bool needs_flush = Transit(src, vk::ImageLayout::eTransferSrcOptimal, dst_stage,
                               vk::AccessFlagBits2::eTransferRead);
    needs_flush |= Transit(dst, vk::ImageLayout::eTransferDstOptimal, dst_stage,
                           vk::AccessFlagBits2::eTransferWrite);
    if (needs_flush) {
        FlushBarriers();
    }

    const auto [src_layers, dst_layers] = SanitizeCopyLayers(src->info, dst->info, 1);
    if (!needs_resolve) {
        const vk::ImageCopy region = {
            .srcSubresource{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = src_range.base.layer,
                .layerCount = src_layers,
            },
            .srcOffset = {0, 0, 0},
            .dstSubresource{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = dst_range.base.layer,
                .layerCount = dst_layers,
            },
            .dstOffset = {0, 0, 0},
            .extent = {src->info.size.width, src->info.size.height, 1},
        };
        scheduler.Record([src_image = src->GetImage(), dst_image = dst->GetImage(),
                          region](vk::CommandBuffer cmdbuf) {
            cmdbuf.copyImage(src_image, vk::ImageLayout::eTransferSrcOptimal, dst_image,
                             vk::ImageLayout::eTransferDstOptimal, region);
        });
    } else {
        const vk::ImageResolve region = {
            .srcSubresource{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = src_range.base.layer,
                .layerCount = src_layers,
            },
            .srcOffset = {0, 0, 0},
            .dstSubresource{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = dst_range.base.layer,
                .layerCount = dst_layers,
            },
            .dstOffset = {0, 0, 0},
            .extent = {src->info.size.width, src->info.size.height, 1},
        };
        scheduler.Record([src_image = src->GetImage(), dst_image = dst->GetImage(),
                          region](vk::CommandBuffer cmdbuf) {
            cmdbuf.resolveImage(src_image, vk::ImageLayout::eTransferSrcOptimal, dst_image,
                                vk::ImageLayout::eTransferDstOptimal, region);
        });
    }

    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::ClearImage(VideoCore::Image* dst, const VideoCore::SubresourceRange& range,
                         const vk::ClearValue& clear_value) {
    scheduler.EndRendering();

    const bool needs_flush =
        Transit(dst, vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eClear,
                vk::AccessFlagBits2::eTransferWrite, range);
    if (needs_flush) {
        FlushBarriers();
    }

    const vk::ImageSubresourceRange vk_range = {
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = range.base.level,
        .levelCount = range.extent.levels,
        .baseArrayLayer = range.base.layer,
        .layerCount = range.extent.layers,
    };
    scheduler.Record([image = dst->GetImage(), color = clear_value.color,
                      vk_range](vk::CommandBuffer cmdbuf) {
        cmdbuf.clearColorImage(image, vk::ImageLayout::eTransferDstOptimal, color, vk_range);
    });

    dst->flags |= VideoCore::ImageFlagBits::GpuModified;
    dst->flags &= ~VideoCore::ImageFlagBits::Dirty;
}

void Runtime::SetBackingSamples(VideoCore::Image* image, u32 num_samples, bool copy_backing) {
    BeforeImageAccess();
    auto& backing = image->backing;
    auto& backing_images = image->backing_images;
    const auto& info = image->info;
    if (!backing || backing->num_samples == num_samples) {
        return;
    }
    ASSERT_MSG(!image->info.props.is_depth, "Swapping samples is only valid for color images");
    VideoCore::Image::BackingImage* new_backing;
    auto it = std::ranges::find(backing_images, num_samples,
                                &VideoCore::Image::BackingImage::num_samples);
    if (it == backing_images.end()) {
        auto new_image_ci = backing->image.image_ci;
        new_image_ci.samples = LiverpoolToVK::NumSamples(num_samples, image->supported_samples);

        new_backing = &backing_images.emplace_back();
        new_backing->num_samples = num_samples;
        new_backing->image = VideoCore::UniqueImage{instance.GetDevice(), instance.GetAllocator()};
        new_backing->image.Create(new_image_ci);

        Vulkan::SetObjectName(instance.GetDevice(), new_backing->image.image,
                              "Image {}x{}x{} {} {} {:#x}:{:#x} L:{} M:{} S:{} (backing)",
                              info.size.width, info.size.height, info.size.depth,
                              AmdGpu::NameOf(info.tile_mode), vk::to_string(info.pixel_format),
                              info.guest_address, info.guest_size, info.resources.layers,
                              info.resources.levels, num_samples);
    } else {
        new_backing = std::addressof(*it);
    }

    if (copy_backing) {
        scheduler.EndRendering();
        ASSERT(image->info.resources.levels == 1 && image->info.resources.layers == 1);

        // Transition current backing to shader read layout
        Transit(image, vk::ImageLayout::eShaderReadOnlyOptimal,
                vk::PipelineStageFlagBits2::eFragmentShader, vk::AccessFlagBits2::eShaderRead);

        // Transition dest backing to color attachment layout, not caring of previous contents
        constexpr auto dst_stage = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
        constexpr auto dst_access =
            vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite;
        constexpr auto dst_layout = vk::ImageLayout::eColorAttachmentOptimal;
        image_barriers.push_back(vk::ImageMemoryBarrier2{
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_access,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = dst_layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = new_backing->image,
            .subresourceRange{
                .aspectMask = image->aspect_mask,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = image->info.resources.layers,
            },
        });
        FlushBarriers();

        // Copy between ms and non ms backing images
        blit_helper->CopyBetweenMsImages(
            info.size.width, info.size.height, new_backing->num_samples, info.pixel_format,
            backing->num_samples > 1, backing->image, new_backing->image);

        // Update current layout in tracker to new backings layout
        new_backing->state.layout = dst_layout;
        new_backing->state.access_mask = dst_access;
        new_backing->state.pl_stage = dst_stage;
    }

    backing = new_backing;
}

bool Runtime::IsBufferAccessed(const VideoCore::Buffer* handle, u64 offset, u64 size,
                               bool check_read_access) {
    const AddressRange range = {
        .resource = reinterpret_cast<u64>(handle),
        .range_start = offset,
        .range_end = offset + size - 1,
    };
    bool has_access = barrier_tracker.FindRange(range, Access::Write);
    if (check_read_access && !has_access) {
        has_access |= barrier_tracker.FindRange(range, Access::Read);
    }
    return has_access;
}

void Runtime::AccessBuffer(const VideoCore::Buffer* handle, u64 offset, u64 size,
                           vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access) {
    AddressRange range = {
        .resource = reinterpret_cast<u64>(handle),
        .range_start = offset,
        .range_end = offset + size - 1,
    };

    constexpr static vk::AccessFlags2 READ_MASK =
        vk::AccessFlagBits2::eIndexRead | vk::AccessFlagBits2::eVertexAttributeRead |
        vk::AccessFlagBits2::eUniformRead | vk::AccessFlagBits2::eShaderRead |
        vk::AccessFlagBits2::eColorAttachmentRead |
        vk::AccessFlagBits2::eDepthStencilAttachmentRead | vk::AccessFlagBits2::eTransferRead |
        vk::AccessFlagBits2::eMemoryRead;

    constexpr static vk::AccessFlags2 WRITE_MASK =
        vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eColorAttachmentWrite |
        vk::AccessFlagBits2::eDepthStencilAttachmentWrite | vk::AccessFlagBits2::eTransferWrite |
        vk::AccessFlagBits2::eMemoryWrite | vk::AccessFlagBits2::eTransformFeedbackWriteEXT;

    // gow3: reads are tracked at 4 KiB granularity. Constant data comes from ring allocations
    // at a new offset every draw; rounded, they land in ranges already present and the
    // insert returns early instead of growing the tree until the next barrier flush.
    // Wider read ranges only add barriers, never drop one.
    if (!(src_access & WRITE_MASK) && !Gow3Toggle::Disabled(Gow3Toggle::CoarseReadTracking)) {
        range.range_start &= ~u64{0xFFF};
        range.range_end |= 0xFFF;
    }
    const auto insert = [&](Access access) {
        if (Gow3Toggle::Disabled(Gow3Toggle::AccessMemo)) {
            barrier_tracker.InsertRange(range, access);
            return;
        }
        u64 hash = range.resource ^ range.range_start * 0x9E3779B97F4A7C15ull ^
                   range.range_end << 13 ^ u64(access) << 61;
        hash = (hash ^ hash >> 31) * 0xFF51AFD7ED558CCDull;
        auto& memo = access_memo[(hash ^ hash >> 29) % access_memo.size()];
        if (memo.epoch == access_epoch && memo.resource == range.resource &&
            memo.start == range.range_start && memo.end == range.range_end &&
            memo.access == u32(access)) {
            return;
        }
        barrier_tracker.InsertRange(range, access);
        memo = {range.resource, range.range_start, range.range_end, access_epoch, u32(access)};
    };
    if (src_access & WRITE_MASK) {
        insert(Access::Write);
    }
    if (src_access & READ_MASK) {
        insert(Access::Read);
    }

    if (!memory_barrier.srcStageMask) {
        first_access_serial = scheduler.RecordSerial(); // FlushBarriersForDispatch()
    }
    memory_barrier.srcStageMask |= src_stage;
    memory_barrier.srcAccessMask |= src_access & WRITE_MASK;
}

bool BarrierStatsEnabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("GOW3_BARRIER_STATS");
        return env && env[0] == '1';
    }();
    return enabled;
}

void NoteBarrierStat(int kind, u64 bytes) {
    struct Entry {
        u64 barriers = 0, copies = 0, bytes = 0;
    };
    static std::unordered_map<u64, Entry> per_shader;
    static auto last = std::chrono::steady_clock::now();
    auto& entry = per_shader[g_barrier_stats_shader];
    (kind == 0 ? entry.barriers : entry.copies) += 1;
    entry.bytes += bytes;
    if (const auto now = std::chrono::steady_clock::now(); now - last >= std::chrono::seconds{5}) {
        last = now;
        std::vector<std::pair<u64, u64>> order;
        for (const auto& [shader, e] : per_shader) {
            order.emplace_back(e.barriers + e.copies, shader);
        }
        std::ranges::sort(order, std::greater{});
        std::string text;
        for (size_t i = 0; i < std::min<size_t>(order.size(), 10); ++i) {
            const auto& e = per_shader[order[i].second];
            text += fmt::format(" {:08x}: {} barriers, {} copies ({} KB);", order[i].second,
                                e.barriers, e.copies, e.bytes >> 10);
        }
        std::printf("Barrier stats (5 s, by shader being recorded, 0 = none):%s\n", text.c_str());
        std::fflush(stdout);
        per_shader.clear();
    }
}

void Runtime::FlushBarriers() {
    BeforeImageAccess();
    vk::DependencyInfo dep_info{};

    if (memory_barrier.srcStageMask) {
        dep_info.pMemoryBarriers = &memory_barrier;
        dep_info.memoryBarrierCount = 1U;
    }
    if (!image_barriers.empty()) {
        dep_info.pImageMemoryBarriers = image_barriers.data();
        dep_info.imageMemoryBarrierCount = static_cast<u32>(image_barriers.size());
    }

    if ((dep_info.memoryBarrierCount || dep_info.imageMemoryBarrierCount) && BarrierStatsEnabled()) {
        NoteBarrierStat(0);
    }
    if (!dep_info.memoryBarrierCount && !dep_info.imageMemoryBarrierCount) {
        return;
    }
    // LOCAL DIAGNOSTIC (not for the PR): GOW3_RUN_BREAK_LOG=1 prints, every 4000 barriers, what
    // was recorded first after the last dispatch when a barrier is recorded outside a dispatch run.
    static const bool run_break_log = [] {
        const char* env = std::getenv("GOW3_RUN_BREAK_LOG");
        return env && env[0] == '1';
    }();
    if (run_break_log) {
        static std::unordered_map<std::string, u64> sites;
        static u64 notes = 0;
        std::string key;
        if (scheduler.InDispatchRun()) {
            key = flushing_for_dispatch ? "in run (for dispatch)" : "in run (other flush)";
        } else if (!scheduler.run_break_valid) {
            key = "no dispatch yet";
        } else {
            const auto& site = scheduler.run_break_site;
            const char* file = std::strrchr(site.file_name(), '/');
            key = fmt::format("{}:{} {}{}", file ? file + 1 : site.file_name(), site.line(),
                              flushing_for_dispatch ? "(for dispatch) " : "", site.function_name());
            if (key.size() > 150) {
                key.resize(150);
            }
        }
        ++sites[key];
        if (++notes % 4000 == 0) {
            std::vector<std::pair<u64, std::string>> top;
            for (const auto& [k, v] : sites) {
                top.emplace_back(v, k);
            }
            std::sort(top.rbegin(), top.rend());
            std::printf("Run break log (%llu barriers):\n", static_cast<unsigned long long>(notes));
            for (size_t i = 0; i < top.size() && i < 12; ++i) {
                std::printf("  %6llu %s\n", static_cast<unsigned long long>(top[i].first),
                            top[i].second.c_str());
            }
            std::fflush(stdout);
            sites.clear();
        }
    }
    if (!flushing_for_dispatch && scheduler.InDispatchRun()) {
        Gow3Stats::dispatch_barriers[4].fetch_add(1, std::memory_order_relaxed); // "Perf encoders"
    }

    scheduler.EndRendering();
    scheduler.Record([memory = memory_barrier, has_memory = dep_info.memoryBarrierCount != 0,
                      images = scheduler.RecordData(std::span<const vk::ImageMemoryBarrier2>(
                          image_barriers.data(), image_barriers.size()))](vk::CommandBuffer cmdbuf) {
        const vk::DependencyInfo info = {
            .memoryBarrierCount = has_memory ? 1U : 0U,
            .pMemoryBarriers = has_memory ? &memory : nullptr,
            .imageMemoryBarrierCount = static_cast<u32>(images.size()),
            .pImageMemoryBarriers = images.data(),
        };
        cmdbuf.pipelineBarrier2(info);
    });

    memory_barrier.srcStageMask = vk::PipelineStageFlagBits2::eNone;
    memory_barrier.srcAccessMask = vk::AccessFlagBits2::eNone;

    image_barriers.clear();
    barrier_tracker.Clear();
    ++access_epoch;
}

void Runtime::FlushBarriersForDispatch() {
    BeforeImageAccess();
    const bool in_run = scheduler.InDispatchRun() &&
                        (memory_barrier.srcStageMask || !image_barriers.empty());
    if (!image_barriers.empty() ||
        memory_barrier.srcStageMask != vk::PipelineStageFlagBits2::eComputeShader ||
        !scheduler.CanHoldComputeBarrier(first_access_serial)) {
        if (in_run) {
            // gow3 12 Dec 2026 (Mac performance): why a barrier between dispatches was recorded
            // ("Perf encoders", dispatch barriers); FlushBarriers() below counts none of its own.
            const auto other_stages = u64(memory_barrier.srcStageMask & ~vk::PipelineStageFlagBits2::eComputeShader);
            const int reason = !image_barriers.empty() ? 1 : other_stages ? 2 : 3;
            if (reason == 2) {
                Gow3Stats::dispatch_barrier_stages.fetch_or(other_stages, std::memory_order_relaxed);
            }
            Gow3Stats::dispatch_barriers[reason].fetch_add(1, std::memory_order_relaxed);
        }
        flushing_for_dispatch = true;
        FlushBarriers();
        flushing_for_dispatch = false;
        return;
    }
    if (in_run) {
        Gow3Stats::dispatch_barriers[0].fetch_add(1, std::memory_order_relaxed);
    }
    if (BarrierStatsEnabled()) {
        NoteBarrierStat(0);
    }
    // Everything recorded later finds this barrier in front of it, except the dispatches that
    // follow directly: the accesses up to here are settled, as after FlushBarriers().
    scheduler.HoldComputeBarrier(memory_barrier);
    memory_barrier.srcStageMask = vk::PipelineStageFlagBits2::eNone;
    memory_barrier.srcAccessMask = vk::AccessFlagBits2::eNone;
    barrier_tracker.Clear();
    ++access_epoch;
}

} // namespace Vulkan
