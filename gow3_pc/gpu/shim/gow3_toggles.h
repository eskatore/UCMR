// gow3: optimizations that can be switched off while the game runs (GOW3_TOGGLE_FILE,
// see runtime_memory.c), to find which one changes rendering without restarting.
#pragma once
#include <atomic>
#include <csetjmp>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#ifdef _WIN32
// gow3 (Windows): no signals. The loader's exception handler resumes the faulting thread
// in gow3_longjmp (src/compat_win.cpp: no unwinding through the faulting frames).
typedef unsigned long long sigjmp_buf[32];
extern "C" __attribute__((returns_twice)) int gow3_setjmp(sigjmp_buf buffer);
#define sigsetjmp(buffer, save) gow3_setjmp(buffer)
#endif

extern "C" std::uint64_t runtime_disabled_optimizations;
/// Recovery point for speculative guest memory reads on this thread (runtime_memory.c).
extern "C" __thread sigjmp_buf* runtime_fault_recover;

namespace Gow3Toggle {
enum : std::uint64_t {
    RegionCache = 1,
    FetchShaderCache = 2,
    PageTrackingEarlyExit = 4,
    PendingPollLimit = 8,
    ThreadedRecording = 16,
    ImageDescCache = 32,
    LockFreeUploadCheck = 64,
    FindImageCache = 128,
    DeferredUploads = 256,
    AccessMemo = 512,
    TextureBindingMemo = 1024,
    CoarseReadTracking = 2048,
    PreparedResources = 4096,
    DrawPreparation = 8192,
    DeferredStreamCopies = 16384,
    HotPages = 32768,
    FaultWindow = 65536,
    ParallelCopies = 131072,
    AsyncFences = 262144,
    PoolSmallCopies = 524288,
    RecordPrefetch = 1ull << 32,
    TextureViewMemo = 1ull << 33,
    TextureBindHelper = 1ull << 34,
    EarlyDrawInputs = 1ull << 35,
    ConstantRing = 1ull << 36,
    DrawPipeline = 1ull << 37,
    PipelinedTasks = 1ull << 38,
    PendingFenceWaits = 1ull << 39,
    PipelinedDispatch = 1ull << 40,
    RecorderFences = 1ull << 41,
    PipelinedMemoryWrites = 1ull << 42,
    MultiCopyShader = 1ull << 43,
    RenderStateMemo = 1ull << 44,
    TextureSetMemo = 1ull << 45,
    PipelinedIndirectDraws = 1ull << 46,
    SceneAttachmentsOnly = 1ull << 47,
    SampleSceneProxies = 1ull << 48,
    OrderedGuestWrites = 1ull << 49,
    SceneHalfRes = 1ull << 50, ///< live scaling also reduces the 960x540 post targets
    UpdateImageFastPath = 1u << 30,
    // TAA A/B in one run: optional techniques, off by default (no measured gain, 2026-10-02).
    TaaTonemapBlend = 1ull << 51,
    TaaClip = 1ull << 52,
    TaaVariance = 1ull << 53,
    TaaFilter = 1ull << 54,
    // On by default (bit set: off): history of a thin feature this jitter phase missed is kept
    // when nothing moves. Static-camera flicker of railings/window bars p99.9 -45% (2026-10-03).
    TaaKeepNearerHistory = 1ull << 55,
    /// Constant ring copies equal to a recent copy of the same range bind that copy (#191,
    /// vk_ring_reuse.h).
    ConstantRingReuse = 1ull << 56,
    SceneMipBias = 1ull << 57, ///< negative LOD bias of G-buffer samplers at reduced scene sizes
    /// One upscaler frame start per frame (Uncharted draws twice into its display buffer).
    OneFrameStart = 1ull << 59,
    /// Upscaler jitter for the full-screen passes in GOW3_JITTER_PS (the sun shadow pass).
    FullScreenPassJitter = 1ull << 60,
    /// On by default (bit set: off): an end-of-pipe fence after ray-cast readbacks does not stop
    /// the draw recording thread for the copies before it (liverpool.cpp RunEventWriteEop).
    EopNoWait = 1ull << 61,
    /// On by default (bit set: off): a GPU wait met by a fence the draw recording thread has
    /// deferred already passes without draining that thread (liverpool.cpp LandDeferredFenceFor).
    DeferredFenceLookup = 1ull << 62,
    /// On by default (bit set: off): a draw's constant copies are left to the draw recording thread
    /// while that thread has caught up (vk_rasterizer.cpp PostDraw).
    RingCopyBalance = 1ull << 63,
    // Bits 20-29 are used as raw debug toggles by the camera/object motion and the upscaler.
};
inline bool Disabled(std::uint64_t bit) {
    return (__atomic_load_n(&runtime_disabled_optimizations, __ATOMIC_RELAXED) & bit) != 0;
}
} // namespace Gow3Toggle

/// gow3 9 Dec 2026: speed-ups that can be compared within one run. GOW3_AB_TEST=1 turns them off
/// and on again with every 5 s statistics window (GOW3_FRAME_STATS; the "A/B test" line under
/// "Draw pipe" says which state the window had).
namespace Gow3Ab {
/// The draw recording thread's cheaper notes of GPU writes (BufferCache::GpuRangesAdd) and its
/// bounds test for metadata addresses (TextureCache::IsMeta). GOW3_RECORDER_NOTES_FAST=0: off.
inline std::atomic<bool> recorder_notes_fast{[] {
    const char* env = std::getenv("GOW3_RECORDER_NOTES_FAST");
    return !(env && env[0] == '0');
}()};
/// Repeated sampler lookups answered from a per-thread table (texture_cache/sampler_memo.h).
/// GOW3_SAMPLER_MEMO=0: off.
inline std::atomic<bool> sampler_memo{[] {
    const char* env = std::getenv("GOW3_SAMPLER_MEMO");
    return !(env && env[0] == '0');
}()};
/// Reads of the stream buffer stay out of the barrier tracker (vk_rasterizer.cpp BindBuffers).
/// GOW3_STREAM_READS_UNTRACKED=0: off.
inline std::atomic<bool> stream_reads_untracked{[] {
    const char* env = std::getenv("GOW3_STREAM_READS_UNTRACKED");
    return !(env && env[0] == '0');
}()};
/// gow3 10 Dec 2026 (U1 ruins): a draw's descriptor writes and their info arrays go into the
/// recording chunk as one block each (vk_pipeline_common.cpp PushDescriptorBlock).
/// GOW3_DESCRIPTOR_BLOCK=0: off.
inline std::atomic<bool> descriptor_block{[] {
    const char* env = std::getenv("GOW3_DESCRIPTOR_BLOCK");
    return !(env && env[0] == '0');
}()};
/// gow3 10 Dec 2026 (U1 ruins): commands batched with a guest memory copy go to the Vulkan
/// recording thread at the end of the draw (vk_scheduler.cpp KickRecording).
/// GOW3_COPY_HANDOVER=0: off.
inline std::atomic<bool> copy_handover{[] {
    const char* env = std::getenv("GOW3_COPY_HANDOVER");
    return !(env && env[0] == '0');
}()};
/// gow3 10 Dec 2026 (U1 ruins): the render state memo's test without building the signature
/// (vk_rasterizer.cpp SameBeginSignature). GOW3_BEGIN_TEST_IN_PLACE=0: off.
inline std::atomic<bool> begin_test_in_place{[] {
    const char* env = std::getenv("GOW3_BEGIN_TEST_IN_PLACE");
    return !(env && env[0] == '0');
}()};
/// GOW3_AB_TEST=1 also checks every 8th use of those short cuts against the full lookup.
inline const bool testing = [] {
    const char* env = std::getenv("GOW3_AB_TEST");
    return env && env[0] == '1';
}();
inline std::atomic<std::uint64_t> checks{0}, wrong{0};
/// True for the uses to check; `Checked(ok)` then counts the result.
inline bool CheckNow() {
    return testing && (checks.fetch_add(1, std::memory_order_relaxed) & 7) == 0;
}
inline void Checked(bool ok) {
    if (!ok) {
        wrong.fetch_add(1, std::memory_order_relaxed);
    }
}
/// Per statistics window (counted with GOW3_AB_TEST=1 only): how often each short cut was
/// taken and how often the full path ran instead.
inline std::atomic<std::uint64_t> add_cache_hits{0}, span_hits{0}, span_misses{0}, page_hits{0},
    page_misses{0}, meta_outside{0}, meta_lookups{0}, sampler_memo_hits{0}, sampler_memo_misses{0},
    stream_reads_skipped{0}, tracked_binds{0}, descriptor_blocks{0}, copy_handovers{0},
    begin_tests_in_place{0};
inline void Count(std::atomic<std::uint64_t>& counter) {
    if (testing) {
        counter.fetch_add(1, std::memory_order_relaxed);
    }
}
} // namespace Gow3Ab

namespace Gow3Stats {
/// Queued GPU-thread commands that had to wait for the draw recording thread, by kind
/// (AmdGpu::Liverpool::CommandKind), and the time waited; queue submissions to the driver.
/// Counted with GOW3_FRAME_STATS, printed and cleared with "Draw pipe" every 5 s.
inline std::atomic<std::uint64_t> command_waits[6]{}, command_wait_ns[6]{}, commands_run[6]{};
inline std::atomic<std::uint64_t> queue_submits{0};
/// Render passes begun (Scheduler::BeginRendering), those of them with the attachments of the pass
/// before, and the attachment pixels the passes load and store (vk_pass_stats.h). Running totals
/// for the "Perf frames" line.
inline std::atomic<std::uint64_t> render_passes{0}, render_passes_resumed{0}, attachment_pixels_loaded{0},
    attachment_pixels_stored{0};
/// The Metal encoders MoltenVK makes of the recorded commands (vk_encoder_stats.h): encoders started
/// by kind, what ended the compute encoders, and what lay between a render pass and the next one on
/// the same attachments. Running totals for the "Perf encoders" line.
inline std::atomic<std::uint64_t> metal_encoders[5]{}, compute_encoders_ended_by[5]{}, passes_resumed_after[16]{};
/// Pipeline barriers recorded right after a compute dispatch, while its run of dispatches could
/// still go on (Runtime::FlushBarriersForDispatch, Runtime::FlushBarriers), by what happened to
/// them: [0] held, [1] recorded for image barriers, [2] recorded for stages other than compute
/// (`dispatch_barrier_stages`: those stages, ORed), [3] recorded for an access made before the
/// run, [4] recorded by a flush that is not for a dispatch. Running totals for the "Perf encoders" line.
inline std::atomic<std::uint64_t> dispatch_barriers[5]{}, dispatch_barrier_stages{0};
/// Guest writes caught by page protection, and pages currently left unprotected as hot.
inline std::atomic<std::uint64_t> tracker_faults{0};
inline std::atomic<std::int64_t> hot_pages{0};
/// Stall diagnostics (GOW3_FRAME_STATS): per-frame deltas printed for frames over 40 ms.
inline std::atomic<std::uint64_t> images_registered{0};
inline std::atomic<std::uint64_t> image_upload_bytes{0};
inline std::atomic<std::uint64_t> buffer_upload_bytes{0};
inline std::atomic<int> gpu_thread_clock{-1}; ///< clockid_t of the GPU command thread
inline std::atomic<unsigned long> gpu_thread_id{0}; ///< Windows thread id of the GPU command thread
inline std::atomic<std::uint64_t> draws{0}, dispatches{0}, submissions{0};
/// gow3 12 Dec 2026: draws not recorded because they could change nothing
/// (Rasterizer::DrawWithoutEffect), quad lists drawn as triangle lists (vk_quad_list.h), and draws
/// recorded with tessellation stages (quad and rectangle lists drawn as patches, and the game's own
/// patches): on MoltenVK each of those splits its render pass. Running totals for "Perf frames".
inline std::atomic<std::uint64_t> draws_without_effect{0}, quad_lists_as_triangles{0}, tessellated_draws{0};
/// Frames the GPU command thread has started (display pass), for per-frame diagnostics.
inline std::atomic<std::uint64_t> gpu_frames{0};
/// Wall time spent in operations suspected of stalls (ns, all threads).
inline std::atomic<std::uint64_t> t_resident{0}, t_protect{0}, t_image_create{0}, t_refresh{0},
    t_staging{0}, t_host_wait{0}, t_copy{0}, copy_bytes{0}, t_read_faults{0}, read_faults{0},
    t_write_faults{0}, t_copy_cpu{0}, copy_sys_us{0}, copy_minflt{0}, t_gc{0}, t_readback_wait{0};
/// Diagnostics are collected only with GOW3_FRAME_STATS=1.
inline const bool enabled = [] {
    const char* env = std::getenv("GOW3_FRAME_STATS");
    return env && env[0] == '1';
}();
struct Timer {
    std::atomic<std::uint64_t>& total;
    std::chrono::steady_clock::time_point start =
        enabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    ~Timer() {
        if (!enabled) {
            return;
        }
        total.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - start)
                            .count(),
                        std::memory_order_relaxed);
    }
};
/// Wall time the GPU command thread waited for guest submissions (ns).
inline std::atomic<std::uint64_t> gpu_idle_ns{0};
/// Draws recorded into the reduced scene targets, and draws after the scene started.
inline std::atomic<std::uint64_t> reduced_draws{0}, scene_draws{0};
/// Wall time spent blocked in the scheduler (ns): waiting for the recording thread to drain,
/// for host copies before a submission or fence, and for GPU ticks.
inline std::atomic<std::uint64_t> sync_recording_ns{0}, host_copies_wait_ns{0}, tick_wait_ns{0},
    copy_threads_wait_ns{0}, host_copy_waits{0};
/// gow3 11 Dec 2026: the counters here are running totals and are never reset: the performance
/// log (gow3_perf_log.cpp) and the slow-frame reports read them too, and a reset by one report
/// made the others' differences wrap ("waits: GPU 18446744072608 ms"). A report takes its part as
/// the growth since its own last look (`last`, the report's own).
inline std::uint64_t Since(const std::atomic<std::uint64_t>& total, std::uint64_t& last) {
    const std::uint64_t now = total.load(std::memory_order_relaxed);
    const std::uint64_t grown = now - last;
    last = now;
    return grown;
}
struct WaitTimer {
    std::atomic<std::uint64_t>& total;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ~WaitTimer() {
        total.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - start).count(),
                        std::memory_order_relaxed);
    }
};
/// gow3 10 Dec 2026 (Mac 5 s statistics): of tick_wait_ns, the part on the draw recording
/// thread, and the presenter's frames-ahead wait (the command side running a frame ahead of a
/// busy GPU; every other tick wait is the GPU's result needed at once).
inline std::atomic<std::uint64_t> tick_wait_recording_ns{0}, tick_wait_frames_ahead_ns{0};
/// A wait for GPU ticks: adds to tick_wait_ns, and to tick_wait_recording_ns on the draw
/// recording thread (`recording`: Vulkan::DrawPipe::OnStageB()).
struct TickWaitTimer {
    bool recording;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ~TickWaitTimer() {
        const auto ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - start)
                .count());
        tick_wait_ns.fetch_add(ns, std::memory_order_relaxed);
        if (recording) {
            tick_wait_recording_ns.fetch_add(ns, std::memory_order_relaxed);
        }
    }
};
/// gow3 20 Oct 2026 (hybrid laptops): wall time (ns) waiting on presentation: for a free
/// presentation frame (Presenter::GetRenderFrame), for the submit lock (draw scheduler), and in
/// the swapchain's acquire and present calls (swap thread).
inline std::atomic<std::uint64_t> frame_wait_ns{0}, submit_lock_ns{0}, acquire_ns{0},
    present_ns{0};
/// gow3 10 Dec 2026: wall time (ns) and number of the 1 ms sleeps in Uncharted 3's job counter
/// wait on threads that run no jobs (main thread, sound driver: src/u3fix/counter_wait_log.cpp),
/// for the slow 5 s report (videoout driver.cpp).
inline std::atomic<std::uint64_t> guest_counter_wait_ns{0}, guest_counter_waits{0};
/// gow3 10 Dec 2026: faults that landed a read-protecting readback (Rasterizer::LandWatchedReadback)
/// and stuck faults (BufferCache::ReleaseStuckPage), for the same report.
inline std::atomic<std::uint64_t> readback_watch_landings{0}, stuck_faults{0};
/// gow3 20 Oct 2026 (GitHub #95, memory over long sessions): video memory held by the buffer
/// arenas (residency chunks and ranges; never given back) and by the registered images.
inline std::atomic<std::uint64_t> arena_memory_bytes{0}, image_bytes{0}, images_live{0};
/// gow3 20 Oct 2026: arena memory bound to guest ranges now, and given back so far.
inline std::atomic<std::uint64_t> arena_in_use_bytes{0}, arena_released_bytes{0};
/// GPU thread rusage, refreshed after each graphics submission.
inline std::atomic<std::uint64_t> gpu_sys_us{0}, gpu_user_us{0}, gpu_invol_switches{0},
    gpu_vol_switches{0}, gpu_minor_faults{0};
/// Protection faults (signals) taken by the GPU thread itself.
inline std::atomic<std::uint64_t> gpu_signal_faults{0};
/// gow3 4 Nov 2026: constant ring (vk_constant_ring.h), written by stage A only (plain
/// load+store, no locked add): allocations, failed allocations (ring still in use by the GPU:
/// the binding falls back to stage B), GPU progress queries, and stalled regions published
/// by the stall fix. Printed with the frame stats every 5 s.
inline std::atomic<std::uint64_t> ring_allocations{0}, ring_failed{0}, ring_queries{0},
    ring_stall_publishes{0};
/// gow3 8 Dec 2026 (#191): totals of constant ring copies reused instead (vk_ring_reuse.h), their
/// bytes, and compares that found the source changed since the earlier copy. Stage A stores them.
inline std::atomic<std::uint64_t> ring_reused{0}, ring_reused_bytes{0}, ring_reuse_changed{0};
inline void Bump(std::atomic<std::uint64_t>& counter) {
    counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}
/// Protection changes: calls and pages, those removing write access (TLB shootdowns) apart.
inline std::atomic<std::uint64_t> protect_calls{0}, protect_pages{0}, protect_revoke_calls{0},
    protect_revoke_pages{0};
} // namespace Gow3Stats
