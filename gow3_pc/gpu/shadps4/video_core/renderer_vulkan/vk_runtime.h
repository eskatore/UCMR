// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/vk_barrier_tracker.h"
#include "video_core/renderer_vulkan/vk_free_extents.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/types.h"

namespace VideoCore {
class BlitHelper;
} // namespace VideoCore

namespace Vulkan {

/// gow3 diagnostics (GOW3_BARRIER_STATS=1): the shader of the draw/dispatch being recorded,
/// so barriers and copies can be counted per shader.
inline thread_local u64 g_barrier_stats_shader = 0;
bool BarrierStatsEnabled();
void NoteBarrierStat(int kind, u64 bytes = 0); // 0 barrier, 1 copy

class GpuProfiler;
class SceneTargets;

class Instance;
class Scheduler;

class Runtime {
public:
    explicit Runtime(const Instance& instance, Scheduler& scheduler);
    ~Runtime() = default;

    Scheduler& GetScheduler() {
        return scheduler;
    }

    const Instance& GetInstance() const {
        return instance;
    }

    StagingBufferPool& GetStagingPool() {
        return staging_pool;
    }

    void TickFrame();
    SceneTargets* scene_targets = nullptr;

    void CopyBuffer(const VideoCore::Buffer* src, const VideoCore::Buffer* dst,
                    std::span<const vk::BufferCopy> copies);

    void FillBuffer(const VideoCore::Buffer* dst, u64 offset, u64 size, u32 value);

    void InlineData(VideoCore::Buffer* dst, u64 offset, u32 value);

    bool Transit(VideoCore::Image* image, vk::ImageLayout dst_layout,
                 vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access,
                 std::optional<VideoCore::SubresourceRange> subres_range = {});

    /// GOW3_GPU_PROFILE: a profiler segment for a transfer of `image` while it lives; the
    /// segment it interrupted continues afterwards.
    class TransferMark {
    public:
        TransferMark(Runtime& runtime, const char* what, const VideoCore::Image& image);
        ~TransferMark();
        TransferMark(const TransferMark&) = delete;
        TransferMark& operator=(const TransferMark&) = delete;

    private:
        GpuProfiler* profiler = nullptr;
        u64 resume = 0;
    };
    void UploadImage(VideoCore::Image* dst, const VideoCore::Buffer* src,
                     std::span<const vk::BufferImageCopy> upload_copies);
    void DownloadImage(VideoCore::Image* src, const VideoCore::Buffer* dst,
                       std::span<const vk::BufferImageCopy> download_copies);

    void CopyImage(VideoCore::Image* src, VideoCore::Image* dst);
    /// gow3: mip 0 of an image sharing guest memory with `dst` (texture_cache aliasing).
    void CopyAliasImage(VideoCore::Image* src, VideoCore::Image* dst, const vk::Extent3D& extent);
    void CopyImageWithBuffer(VideoCore::Image* src, VideoCore::Image* dst,
                             const VideoCore::Buffer* buffer, u64 offset);
    void CopyMip(VideoCore::Image* src, VideoCore::Image* dst, u32 mip, u32 slice);

    void CopyColorAndDepth(VideoCore::Image* src, VideoCore::Image* dst);

    void CopyDepthStencil(VideoCore::Image* src, VideoCore::Image* dst,
                          const VideoCore::SubresourceRange& sub_range);

    /// gow3: the stencil plane (mip 0, layer 0) of one depth image into another of the same
    /// size and format; the depth planes are left as they are.
    void CopyStencil(VideoCore::Image* src, VideoCore::Image* dst);

    void ResolveImage(VideoCore::Image* src, VideoCore::Image* dst,
                      const VideoCore::SubresourceRange& src_range,
                      const VideoCore::SubresourceRange& dst_range);
    void ClearImage(VideoCore::Image* dst, const VideoCore::SubresourceRange& range,
                    const vk::ClearValue& clear_value);

    void SetBackingSamples(VideoCore::Image* image, u32 num_samples, bool copy_backing = true);

    /// gow3 14 Dec 2026: game_dispatch marks the buffer bindings of the game's own compute
    /// dispatches (see IsDispatchWriteHazard).
    void AccessBuffer(const VideoCore::Buffer* handle, u64 offset, u64 size,
                      vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access,
                      bool game_dispatch = false);

    bool IsBufferAccessed(const VideoCore::Buffer* handle, u64 offset, u64 size,
                          bool check_read_access = false);

    /// gow3 14 Dec 2026: whether a buffer range written by one of the game's compute dispatches
    /// must wait for the accesses before it. On the PS4 the command processor starts a dispatch
    /// without waiting for the ones before it to finish: two dispatches run in order only when
    /// the game makes the GPU wait between them (a wait on memory, an event, a cache acquire, a
    /// new command buffer: NoteGameWait). Between waits the game itself keeps their writes apart,
    /// so a write that only overlaps earlier accesses of such dispatches needs no barrier. Every
    /// other access (draws, copies, uploads, emulator passes), and every read of the current
    /// dispatch, still waits as before. Uncharted 3's skinning shaders (cs 9bd0e806, 308607aa)
    /// write ~135 times a frame into the same output buffers, each dispatch its own slice:
    /// without the barriers 73 -> 83 FPS at 1600p (FSR 3.1 Performance), 61 -> 66 FPS at 1600p
    /// (FSR 3.1 Quality) on an M5 Pro (macOS, MoltenVK). GOW3_UNORDERED_DISPATCHES=0: off.
    /// gow3 22 Dec 2026: keeps what it learns about free stretches (free_extents).
    bool IsDispatchWriteHazard(const VideoCore::Buffer* handle, u64 offset, u64 size);

    /// gow3 14 Dec 2026: the game made the GPU wait; the dispatches before it count as ordered
    /// (IsDispatchWriteHazard). Runs in order with the recorded commands.
    void NoteGameWait() {
        if (!dispatch_tracker.Empty() && !dispatch_window_closed) {
            dispatch_window_closed = true;
            free_extents.Clear(); // looked up without the accesses that count from here on
        }
    }

    void FlushBarriers();

    /// A vertex shader is about to write a buffer (`accessed`: used since the last barrier). Barriers
    /// after mere reads leave the vertex stage out, so this writer makes up for them: true when the
    /// caller has to flush a barrier, which then covers everything before it.
    [[nodiscard]] bool VertexShaderWrites(bool accessed) {
        if (accessed || vertex_passed_reads) {
            memory_barrier.srcStageMask |= vk::PipelineStageFlagBits2::eAllCommands;
            return true;
        }
        return false;
    }

    /// gow3 12 Dec 2026: FlushBarriers() in front of a compute dispatch. A barrier that only makes
    /// compute shader writes visible, with a dispatch recorded right before this one, is handed
    /// to the scheduler to hold where it allows that (Scheduler::CanHoldComputeBarrier).
    void FlushBarriersForDispatch();
    /// gow3: ranges the barrier tracker holds since the last barrier.
    size_t BarrierTrackerSize() const {
        return barrier_tracker.Size() + dispatch_tracker.Size();
    }
    /// gow3: advances at every barrier flush that recorded a barrier.
    u32 AccessEpoch() const {
        return access_epoch;
    }

    /// gow3: runs before this thread changes image state (layouts, pending image
    /// barriers): the rasterizer joins its texture binding helper there (BindHelper).
    void SetImageAccessHook(void (*hook)(void*), void* context) {
        image_access_hook = hook;
        image_access_context = context;
    }
    void BeforeImageAccess() {
        if (image_access_hook) {
            image_access_hook(image_access_context);
        }
    }

private:
    void (*image_access_hook)(void*) = nullptr;
    void* image_access_context = nullptr;
    const Instance& instance;
    Scheduler& scheduler;
    std::unique_ptr<VideoCore::BlitHelper> blit_helper;
    StagingBufferPool staging_pool;
    BarrierTracker barrier_tracker;
    // gow3 14 Dec 2026: the accesses of the game's compute dispatches since the last barrier, while
    // the game has not waited since the first of them (IsDispatchWriteHazard).
    BarrierTracker dispatch_tracker;
    bool dispatch_window_closed = false;
    // gow3 22 Dec 2026: stretches without an access IsDispatchWriteHazard counts: none in
    // barrier_tracker and, while the window is closed, none in dispatch_tracker. AccessBuffer alone
    // adds accesses and cuts them out here; used by the thread that uses the trackers.
    FreeExtents free_extents;
    VideoCore::Image::Barriers image_barriers;
    vk::MemoryBarrier2 memory_barrier{};
    /// Stages that only read tracked buffers since the last barrier: later writers wait for them.
    vk::PipelineStageFlags2 read_stages{};
    /// A barrier let the vertex stage pass earlier reads (VertexShaderWrites).
    bool vertex_passed_reads = false;
    // gow3: ranges inserted into barrier_tracker since its last Clear(); re-inserting a
    // contained range is a no-op, and draws re-bind the same ranges constantly.
    struct AccessMemo {
        u64 resource;
        u64 start;
        u64 end;
        u32 epoch;
        u32 access;
    };
    std::array<AccessMemo, 512> access_memo{};
    u32 access_epoch = 1;
    /// gow3 12 Dec 2026: the scheduler's record serial at the first access since the last barrier.
    u64 first_access_serial = 0;
};

} // namespace Vulkan
