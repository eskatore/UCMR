// SPDX-License-Identifier: GPL-2.0-or-later
// gow3 10 Dec 2026: the performance log's lines (gow3_perf_log.h, docs/PERFORMANCE-LOG.md): the
// header at the first flip, the log thread (once a second; system queries once per 5 s), the
// long-frame event on the flip path, and the reports for out of memory, a lost device and a stop.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <SDL3/SDL_power.h>

#include "common/thread.h"
#include "core/emulator_settings.h"
#include "gow3_perf_log.h"
#include "gow3_perf_stats.h"
#include "gow3_settings.h"
#include "gow3_toggles.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h" // g_perf_out_of_memory_report (Check)

// Hooks the renderer calls when they are set (null until Start).
namespace Vulkan {
extern void (*g_perf_device_lost_report)(); // vk_scheduler.cpp DumpDeviceFault
} // namespace Vulkan
extern void (*gow3_fatal_report)(const char*); // shim/common/assert.cpp

namespace Gow3PerfLog {
namespace {

constexpr std::int64_t Second = 1'000'000'000;
constexpr std::int64_t LongFrameNs = 250'000'000; ///< a frame this long is an event
const Vulkan::Instance* g_instance = nullptr;
std::int64_t g_start_ns = 0;
std::atomic<bool> g_stopping{false}; // the program is ending: the log thread stops touching anything

// Last known numbers, refreshed every 5 s by the log thread, for the event lines (which must not
// query the system on the frame path).
std::atomic<long long> last_vram_used_mib{-1}, last_vram_budget_mib{-1}, last_ram_private_mib{-1},
    last_ram_available_mib{-1};
std::atomic<double> last_fps{0.0};

bool FiveSecondLines() {
    return Gow3Stats::enabled; // the launcher's "Performance log" switch (GOW3_FRAME_STATS=1)
}

double SecondsSinceStart(std::int64_t now) {
    return double(now - g_start_ns) / 1e9;
}

/// "video memory 3332 of 18186 MiB, RAM 9221 MiB (8000 MiB free)", from the last known numbers.
std::string MemoryText() {
    char text[160];
    std::snprintf(text, sizeof(text), "video memory %lld of %lld MiB, game RAM %lld MiB (system %lld MiB free)",
                  last_vram_used_mib.load(), last_vram_budget_mib.load(), last_ram_private_mib.load(),
                  last_ram_available_mib.load());
    return text;
}

void PrintLine(const std::string& line) {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
}

// ---------------------------------------------------------------- header

std::string Mib(long long value) {
    return value < 0 ? std::string{"n/a"} : std::to_string(value) + " MiB";
}

void PrintHeader(const Vulkan::Instance& instance) {
    char line[512];
    const char* launcher = std::getenv("UNCHARTED_LAUNCHER_VERSION");
    const char* game = std::getenv("UNCHARTED_GAME");
    std::snprintf(line, sizeof(line),
                  "Perf header: game %s, launcher %s; 5 s lines %s (launcher switch \"Performance log\", "
                  "GOW3_FRAME_STATS), events on (GOW3_PERF_LOG=0 turns the whole performance log off)",
                  game && *game ? game : "n/a", launcher && *launcher ? launcher : "n/a",
                  FiveSecondLines() ? "on" : "off");
    PrintLine(line);

    const SystemInfo sys = QuerySystem();
    std::snprintf(line, sizeof(line),
                  "Perf header: system: %s, %s; processor %s, %d cores / %d threads; RAM %s (%s free)",
                  sys.os.empty() ? "n/a" : sys.os.c_str(), sys.arch.c_str(),
                  sys.cpu.empty() ? "n/a" : sys.cpu.c_str(), sys.cores, sys.threads, Mib(sys.ram_mib).c_str(),
                  Mib(sys.ram_free_mib).c_str());
    PrintLine(line);

    int seconds = -1, percent = -1;
    const SDL_PowerState power = SDL_GetPowerInfo(&seconds, &percent);
    const char* power_text = power == SDL_POWERSTATE_ON_BATTERY  ? "on battery"
                             : power == SDL_POWERSTATE_CHARGING  ? "plugged in, charging"
                             : power == SDL_POWERSTATE_CHARGED   ? "plugged in, charged"
                             : power == SDL_POWERSTATE_NO_BATTERY ? "plugged in, no battery"
                                                                  : "unknown";
    const std::string thermal = ThermalState();
    std::snprintf(line, sizeof(line), "Perf header: power: %s%s%s; thermal state %s", power_text,
                  percent >= 0 ? (", battery " + std::to_string(percent) + "%").c_str() : "", "",
                  thermal.empty() ? "n/a (macOS only)" : thermal.c_str());
    PrintLine(line);

    // The graphics card, its driver and its memory heaps (budget = what this process may use now).
    const auto& vk12 = instance.GetVk12Properties();
    const u32 api = instance.ApiVersion();
    const std::string driver_version = const_cast<Vulkan::Instance&>(instance).GetDriverVersionName();
    std::snprintf(line, sizeof(line),
                  "Perf header: GPU: %s (%s), vendor %s 0x%04x, device 0x%04x; driver %s %s (%s); "
                  "Vulkan %u.%u.%u; unified memory %s",
                  std::string(instance.GetModelName()).c_str(), instance.IsIntegrated() ? "integrated" : "discrete or other",
                  std::string(instance.GetVendorName()).c_str(), instance.GetVendorID(), instance.GetDeviceID(),
                  vk12.driverName.data(), vk12.driverInfo.data(), driver_version.c_str(), VK_API_VERSION_MAJOR(api),
                  VK_API_VERSION_MINOR(api), VK_API_VERSION_PATCH(api), instance.IsIntegrated() ? "yes" : "no");
    PrintLine(line);
    {
        const auto& memory = instance.GetMemoryProperties();
        vk::PhysicalDeviceMemoryBudgetPropertiesEXT budget{};
        if (instance.CanReportMemoryUsage()) {
            vk::PhysicalDeviceMemoryProperties2 props{.pNext = &budget};
            instance.GetPhysicalDevice().getMemoryProperties2(&props);
        }
        std::string text = "Perf header: video memory heaps:";
        for (u32 h = 0; h < memory.memoryHeapCount; ++h) {
            const auto& heap = memory.memoryHeaps[h];
            char part[160];
            std::snprintf(part, sizeof(part), "%s heap %u %llu MiB%s", h ? ";" : "", h,
                          static_cast<unsigned long long>(heap.size >> 20),
                          heap.flags & vk::MemoryHeapFlagBits::eDeviceLocal ? " device-local" : " system");
            text += part;
            if (instance.CanReportMemoryUsage()) {
                std::snprintf(part, sizeof(part), " (budget %llu MiB, in use %llu MiB)",
                              static_cast<unsigned long long>(budget.heapBudget[h] >> 20),
                              static_cast<unsigned long long>(budget.heapUsage[h] >> 20));
                text += part;
            }
        }
        if (!instance.CanReportMemoryUsage()) {
            text += "; no budget from this driver (VK_EXT_memory_budget missing)";
        }
        PrintLine(text);
    }

    // Display and the speed settings (in-game menu and launcher).
    const auto& s = Gow3Settings::Get();
    static constexpr const char* upscalers[] = {"off", "FSR 3.1", "FSR 4", "FSR 4.1.1", "TAA", "DLSS"};
    static constexpr const char* presets[] = {"native AA", "quality", "balanced", "performance", "ultra performance"};
    const int upscaler = s.upscaler.load(), preset = s.preset.load();
    const char* pipe = std::getenv("GOW3_DRAW_PIPE");
    const char* recorder = std::getenv("GOW3_VK_RECORD_THREAD");
    std::snprintf(line, sizeof(line),
                  "Perf header: display %.2f Hz, window %dx%d (%s), image %dx%d, render %dx%d; vblank %u Hz; "
                  "VSync %s, FPS limit %d, frames queued %d, engine FPS %d; upscaler %s (%s); async shaders %s; "
                  "multithreaded rendering: draw pipe %s, Vulkan recording thread %s",
                  Gow3DisplayRefreshRate(), s.window_width.load(), s.window_height.load(),
                  s.display_mode.load() == 0 ? "windowed" : "fullscreen", s.image_width.load(),
                  s.image_height.load(), s.active_render_width.load(), s.active_render_height.load(),
                  EmulatorSettingsImpl::GetInstance()->GetVblankFrequency(), s.vsync.load() ? "on" : "off",
                  s.fps_limit.load(), s.frames_queued.load(), s.engine_fps.load(),
                  upscaler >= 0 && upscaler < 6 ? upscalers[upscaler] : "?",
                  preset >= 0 && preset < 5 ? presets[preset] : "?", s.async_shaders.load() ? "on" : "off",
                  pipe && pipe[0] == '1' ? "on" : "off", recorder && recorder[0] == '1' ? "on" : "off");
    PrintLine(line);
    for (const std::string& env : EnvLines()) {
        PrintLine("Perf header: env: " + env);
    }
}

// ---------------------------------------------------------------- 5 s lines (log thread)

void PrintThreadLine(double window_s, std::uint64_t draws) {
    const std::vector<ThreadGroup> groups = SampleThreads();
    std::string text = "Perf threads (5 s, % of one core):";
    double gpu_ns = -1;
    unsigned shown = 0;
    for (const ThreadGroup& g : groups) {
        if (g.name == "GpuCommandProcessor") {
            gpu_ns = g.ns;
        }
        if (shown == 16 || g.ns < window_s * 1e9 * 0.005) { // the busiest 16, from 0.5% of a core
            continue;
        }
        char part[96];
        std::snprintf(part, sizeof(part), "%s %s%s %.0f", shown ? "," : "", g.name.c_str(),
                      g.threads > 1 ? (" x" + std::to_string(g.threads)).c_str() : "", g.ns / (window_s * 1e7));
        text += part;
        ++shown;
    }
    if (gpu_ns >= 0 && draws) {
        char part[64];
        std::snprintf(part, sizeof(part), "; GPU command thread %.2f us/draw", gpu_ns / 1e3 / double(draws));
        text += part;
    }
    PrintLine(text);
}

// last_process/last_system: the times at the window's start, taken when the log starts (the first
// line printed "game processor time 0%" when they were first read here), moved on here.
void PrintSystemLine(double window_s, ProcessTimes& last_process, SystemTimes& last_system) {
    const ProcessTimes process = QueryProcess();
    const SystemTimes system = QuerySystemTimes();
    const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
    char text[400];
    int at = std::snprintf(text, sizeof(text), "Perf system (5 s):");
    if (process.user_ns >= 0 && last_process.user_ns >= 0) {
        const double user = double(process.user_ns - last_process.user_ns),
                     kernel = double(process.kernel_ns - last_process.kernel_ns);
        at += std::snprintf(text + at, sizeof(text) - at,
                            " game processor time %.0f%% of one core (kernel %.0f%%), %.0f%% of all %u threads;",
                            (user + kernel) / (window_s * 1e7), kernel / (window_s * 1e7),
                            (user + kernel) / (window_s * 1e7 * threads), threads);
        if (system.total > last_system.total && last_system.total >= 0) {
            const double total = double(system.total - last_system.total);
            const double busy = double(system.busy - last_system.busy);
            const double others = std::max(0.0, busy - user - kernel);
            at += std::snprintf(text + at, sizeof(text) - at,
                                " whole system %.0f%% busy, other programs %.0f%%;", 100.0 * busy / total,
                                100.0 * others / total);
        }
    }
    if (process.faults >= 0 && last_process.faults >= 0) {
        at += std::snprintf(text + at, sizeof(text) - at, " page faults %lld", process.faults - last_process.faults);
        if (process.hard_faults >= 0) {
            at += std::snprintf(text + at, sizeof(text) - at, " (%lld from disk)",
                                process.hard_faults - last_process.hard_faults);
        }
        at += std::snprintf(text + at, sizeof(text) - at, ";");
    }
    const std::string thermal = ThermalState();
    if (!thermal.empty()) {
        at += std::snprintf(text + at, sizeof(text) - at, " thermal state %s;", thermal.c_str());
    }
    std::snprintf(text + at, sizeof(text) - at, " %s", MemoryText().c_str());
    last_process = process;
    last_system = system;
    PrintLine(text);
}

void RefreshMemory() {
    const Gow3PerfStats::HostMemory host = Gow3PerfStats::QueryHostMemory();
    last_ram_private_mib = host.private_mib;
    last_ram_available_mib = host.available_mib;
    if (g_instance && g_instance->CanReportMemoryUsage()) {
        last_vram_used_mib = static_cast<long long>(g_instance->GetDeviceMemoryUsage() >> 20);
        last_vram_budget_mib = static_cast<long long>(g_instance->GetDeviceMemoryBudgetNow() >> 20);
    }
}

// ---------------------------------------------------------------- events (log thread)

struct Limiter { // at most `per_run` lines in a run
    unsigned shown = 0, per_run;
    bool Take() {
        return shown < per_run && ++shown;
    }
};

std::string WaitsText(const std::uint64_t (&d)[NumFlipCounters], double span_ns) {
    char text[400];
    std::snprintf(text, sizeof(text),
                  "GPU command thread waiting for the game %.0f%%; waits: GPU %.0f ms, recorder %.0f ms, host "
                  "copies %.0f ms, presentation frame %.0f ms, job counters %.0f ms; %llu compiles %.0f ms; "
                  "%.1f MiB read from files",
                  span_ns > 0 ? 100.0 * double(d[GpuIdle]) / span_ns : 0.0, d[TickWait] / 1e6,
                  d[RecorderWait] / 1e6, d[HostCopyWait] / 1e6, d[FrameWait] / 1e6, d[JobCounterWait] / 1e6,
                  static_cast<unsigned long long>(d[Compiles]), d[CompileNs] / 1e6,
                  double(d[FileBytes]) / (1 << 20));
    return text;
}

void LogThread() {
    Common::SetCurrentThreadName("gow3:PerfLog");
    std::uint64_t prev[NumFlipCounters];
    ReadFlipCounters(prev);
    std::uint64_t window_base[NumFlipCounters];
    std::copy(std::begin(prev), std::end(prev), std::begin(window_base));
    Limiter no_frame{.per_run = 100}, loads{.per_run = 200}, compiles{.per_run = 100};
    std::int64_t reported_gap_flip = -1; // the flip after which "no frame" was reported
    bool loading = false;
    unsigned quiet_seconds = 0;
    std::int64_t load_start = 0;
    std::uint64_t load_flips = 0, load_files = 0;
    std::uint64_t load_base[NumFlipCounters];
    std::uint64_t window_compiles = compiles_total.load(), window_compile_ns = compile_ns_total.load();
    std::uint64_t window_draws = Gow3Stats::draws.load();
    std::int64_t window_start = NowNs();
    ProcessTimes window_process = QueryProcess();
    SystemTimes window_system = QuerySystemTimes();
    unsigned tick = 0;
    RefreshMemory();
    bool first_frame_reported = false;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (g_stopping.load(std::memory_order_acquire)) {
            return;
        }
        const std::int64_t now = NowNs();
        std::uint64_t cur[NumFlipCounters], d[NumFlipCounters];
        ReadFlipCounters(cur);
        for (unsigned i = 0; i < NumFlipCounters; ++i) {
            d[i] = cur[i] - prev[i];
        }
        std::copy(std::begin(cur), std::end(cur), std::begin(prev));

        // No frame for 2 s (a hang, or a load without a loading screen): once per gap.
        const std::int64_t last_flip = LastFlipNs();
        const std::uint64_t flips = Flips();
        if (last_flip && now - last_flip > 2 * Second && reported_gap_flip != std::int64_t(flips) &&
            no_frame.Take()) {
            reported_gap_flip = std::int64_t(flips);
            PrintLine("Perf event: no frame for " + std::to_string((now - last_flip) / Second) + " s at " +
                      std::to_string(int(SecondsSinceStart(now))) + " s (after frame " + std::to_string(flips) +
                      "); in the last second: " + WaitsText(d, double(Second)) + "; " + MemoryText());
        }

        // No first frame 20 s after the renderer started (a start that hangs or loads very long): once.
        if (!first_frame_reported && flips == 0 && now - g_start_ns > 20 * Second) {
            first_frame_reported = true;
            PrintLine("Perf event: no first frame " + std::to_string(int(SecondsSinceStart(now))) +
                      " s after the renderer started; in the last second: " + WaitsText(d, double(Second)) + "; " +
                      MemoryText());
        }

        // Loading: reads over 4 MiB/s; it ends after 3 quiet seconds.
        constexpr std::uint64_t LoadRate = 4u << 20;
        if (!loading && d[FileBytes] >= LoadRate) {
            loading = true;
            quiet_seconds = 0;
            load_start = now - Second;
            load_flips = flips;
            load_files = files_opened.load();
            for (unsigned i = 0; i < NumFlipCounters; ++i) {
                load_base[i] = cur[i] - d[i];
            }
        } else if (loading) {
            quiet_seconds = d[FileBytes] >= LoadRate ? 0 : quiet_seconds + 1;
            if (quiet_seconds == 3) {
                loading = false;
                const double seconds = double(now - load_start) / 1e9 - 3.0;
                std::uint64_t ld[NumFlipCounters];
                for (unsigned i = 0; i < NumFlipCounters; ++i) {
                    ld[i] = cur[i] - load_base[i];
                }
                if (loads.Take()) {
                    char text[200];
                    std::snprintf(text, sizeof(text),
                                  "Perf event: loading (file reads over 4 MiB/s) from %.0f s took %.1f s: %.0f MiB "
                                  "read, %llu files opened, %llu frames (%.1f FPS), ",
                                  SecondsSinceStart(load_start), seconds, double(ld[FileBytes]) / (1 << 20),
                                  static_cast<unsigned long long>(files_opened.load() - load_files),
                                  static_cast<unsigned long long>(flips - load_flips),
                                  seconds > 0 ? double(flips - load_flips) / (seconds + 3.0) : 0.0);
                    PrintLine(text + WaitsText(ld, double(now - load_start)));
                }
            }
        }

        if (++tick % 5 != 0) {
            continue;
        }
        const double window_s = double(now - window_start) / 1e9;
        window_start = now;
        // Shader compile bursts: 10 or more compiles on the GPU thread in 5 s.
        const std::uint64_t c = compiles_total.load(), c_ns = compile_ns_total.load();
        if (c - window_compiles >= 10 && compiles.Take()) {
            char text[200];
            std::snprintf(text, sizeof(text),
                          "Perf event: %llu shader/pipeline compiles on the GPU thread in the last %.0f s, %.0f ms "
                          "(pipeline cache misses; first run or a new area)",
                          static_cast<unsigned long long>(c - window_compiles), window_s,
                          double(c_ns - window_compile_ns) / 1e6);
            PrintLine(text);
        }
        window_compiles = c;
        window_compile_ns = c_ns;
        RefreshMemory();
        const std::uint64_t draws = Gow3Stats::draws.load();
        if (FiveSecondLines()) {
            PrintThreadLine(window_s, draws - window_draws);
            PrintSystemLine(window_s, window_process, window_system);
        } else {
            window_process = QueryProcess();
            window_system = QuerySystemTimes();
        }
        window_draws = draws;
        std::copy(std::begin(cur), std::end(cur), std::begin(window_base));
    }
}

// ---------------------------------------------------------------- reports from the renderer

void OutOfMemory(const char* what) {
    static std::atomic<unsigned> shown{0};
    if (shown.fetch_add(1) < 20) {
        RefreshMemory();
        PrintLine(std::string("Perf event: out of memory (") + what + ") at " +
                  std::to_string(int(SecondsSinceStart(NowNs()))) + " s; " + MemoryText());
    }
}

void DeviceLost() {
    char text[256];
    std::snprintf(text, sizeof(text), "Perf event: GPU device lost at %.1f s, frame %llu, %.1f FPS in the last 5 s; ",
                  SecondsSinceStart(NowNs()), static_cast<unsigned long long>(Flips()), last_fps.load());
    PrintLine(text + MemoryText() + " (last known)");
}

void Fatal(const char* what) {
    char text[256];
    std::snprintf(text, sizeof(text), "Perf event: stop (%s) at %.1f s, frame %llu, %.1f FPS in the last 5 s; ", what,
                  SecondsSinceStart(NowNs()), static_cast<unsigned long long>(Flips()), last_fps.load());
    PrintLine(text + MemoryText() + " (last known)");
}

void AtExit() {
    NoteExit("program end");
}

} // namespace

void NoteExit(const char* why) {
    if (g_start_ns == 0 || g_stopping.exchange(true)) {
        return; // not started, or already reported
    }
    char text[200];
    std::snprintf(text, sizeof(text), "Perf event: exit (%s) at %.1f s after %llu frames (a normal end)", why,
                  SecondsSinceStart(NowNs()), static_cast<unsigned long long>(Flips()));
    PrintLine(text);
}

void Start(const Vulkan::Instance& instance) {
    static std::once_flag once;
    std::call_once(once, [&instance] {
        if (!Enabled()) {
            return;
        }
        g_instance = &instance;
        g_start_ns = NowNs();
        PrintHeader(instance);
        Vulkan::g_perf_device_lost_report = DeviceLost;
        Vulkan::g_perf_out_of_memory_report = OutOfMemory;
        gow3_fatal_report = Fatal;
        std::atexit(AtExit);
        // Never joined, like the overlay's sampler: it sleeps between its looks.
        std::thread{LogThread}.detach();
    });
}

void OnFlip() {
    if (!Enabled()) {
        return;
    }
    std::uint64_t delta[NumFlipCounters];
    const std::int64_t now = NowNs();
    const std::int64_t frame = NoteFlip(now, LongFrameNs, delta);
    if (!frame) {
        return;
    }
    // A long frame: at most 5 lines in 5 s and 200 in a run (a loading screen can stall many).
    static std::int64_t window = 0;
    static unsigned in_window = 0, total = 0;
    if (now - window > 5 * Second) {
        window = now;
        in_window = 0;
    }
    if (in_window >= 5 || total >= 200) {
        return;
    }
    ++in_window;
    ++total;
    char text[120];
    std::snprintf(text, sizeof(text), "Perf event: long frame %.0f ms at %.1f s (frame %llu): ", frame / 1e6,
                  SecondsSinceStart(now), static_cast<unsigned long long>(Flips()));
    PrintLine(text + WaitsText(delta, double(frame)));
}

void ReportFrames(const double* sorted_ms, std::size_t count, double window_s) {
    if (!Enabled()) {
        return;
    }
    const FrameSummary f = SummarizeFrames(sorted_ms, count);
    last_fps = window_s > 0 ? double(count) / window_s : 0.0;
    static std::uint64_t last[12];
    const std::uint64_t now[12] = {Gow3Stats::draws.load(),
                                  Gow3Stats::dispatches.load(),
                                  Gow3Stats::submissions.load(),
                                  Gow3Stats::queue_submits.load(),
                                  Gow3Stats::images_registered.load(),
                                  Gow3Stats::render_passes.load(),
                                  Gow3Stats::render_passes_resumed.load(),
                                  Gow3Stats::attachment_pixels_loaded.load(),
                                  Gow3Stats::attachment_pixels_stored.load(),
                                  Gow3Stats::draws_without_effect.load(),
                                  Gow3Stats::quad_lists_as_triangles.load(),
                                  Gow3Stats::tessellated_draws.load()};
    const double frames = count ? double(count) : 1.0;
    // gow3 12 Dec 2026: the Metal encoders MoltenVK makes of the frame's commands, what ended the
    // compute encoders, and what lay between a render pass and the next one on the same
    // attachments (vk_encoder_stats.h). Printed before "Perf frames", which ends a 5 s block.
    {
        static std::uint64_t last_started[5], last_ended[5], last_resumed[16];
        const auto per_frame = [frames](std::atomic<std::uint64_t>& total, std::uint64_t& before) {
            const std::uint64_t value = total.load(std::memory_order_relaxed);
            const double result = double(value - before) / frames;
            before = value;
            return result;
        };
        double started[5], ended[5];
        for (int i = 0; i < 5; ++i) {
            started[i] = per_frame(Gow3Stats::metal_encoders[i], last_started[i]);
            ended[i] = per_frame(Gow3Stats::compute_encoders_ended_by[i], last_ended[i]);
        }
        std::string between;
        for (int bits = 0; bits < 16; ++bits) {
            const double passes = per_frame(Gow3Stats::passes_resumed_after[bits], last_resumed[bits]);
            if (passes < 0.05) {
                continue;
            }
            std::string name;
            static const char* const names[4] = {"barrier", "compute", "copy", "other"};
            for (int bit = 0; bit < 4; ++bit) {
                if (bits & (1 << bit)) {
                    name += name.empty() ? "" : "+";
                    name += names[bit];
                }
            }
            char text[96];
            std::snprintf(text, sizeof text, "%s %s %.1f", between.empty() ? "" : ",",
                          name.empty() ? "nothing" : name.c_str(), passes);
            between += text;
        }
        std::printf("Perf encoders (5 s, per frame, as MoltenVK encodes for Metal): %.1f render, %.1f compute, "
                    "%.1f copy, %.1f other; compute encoders ended by: barrier %.1f, copy %.1f, render pass %.1f, "
                    "other %.1f, command buffer end %.1f; passes on the attachments of the pass before, by what "
                    "lay between:%s\n",
                    started[1], started[2], started[3], started[4], ended[0], ended[1], ended[2], ended[3],
                    ended[4], between.empty() ? " none" : between.c_str());
        // gow3 12 Dec 2026: the barriers right after a dispatch, by what happened to them (gow3_toggles.h)
        static std::uint64_t last_barriers[5];
        double barriers[5];
        for (int i = 0; i < 5; ++i) {
            barriers[i] = per_frame(Gow3Stats::dispatch_barriers[i], last_barriers[i]);
        }
        std::printf("Perf encoders: barriers after a dispatch (per frame): held %.1f; recorded for images %.1f, for "
                    "other stages %.1f (stages 0x%llx), for an access before the run %.1f, by other flushes %.1f\n",
                    barriers[0], barriers[1], barriers[2],
                    static_cast<unsigned long long>(Gow3Stats::dispatch_barrier_stages.exchange(0)), barriers[3],
                    barriers[4]);
    }
    // gow3 11 Dec 2026: the render passes and their attachment megapixels (vk_pass_stats.h), added at the
    // end: the launcher reads the FPS and the draws from the start of this line (display.cpp).
    std::printf("Perf frames (5 s): %.1f FPS, avg %.1f ms, 1%% low %.1f FPS, 0.1%% low %.1f FPS, max %.1f ms; "
                "frames over 33 ms %u, over 50 ms %u, over 100 ms %u; per frame: %.0f draws, %.0f dispatches, "
                "%.1f guest submissions, %.1f queue submits, %.1f images created, %.1f render passes (%.1f on "
                "the attachments of the pass before; attachment megapixels: %.1f loaded, %.1f stored), "
                "%.1f draws without effect left out, %.1f quad lists as triangles, %.1f draws with "
                "tessellation\n",
                last_fps.load(), f.avg_ms, f.low1_fps, f.low01_fps, f.max_ms, f.over_33, f.over_50, f.over_100,
                (now[0] - last[0]) / frames, (now[1] - last[1]) / frames, (now[2] - last[2]) / frames,
                (now[3] - last[3]) / frames, (now[4] - last[4]) / frames, (now[5] - last[5]) / frames,
                (now[6] - last[6]) / frames, (now[7] - last[7]) / frames / 1e6,
                (now[8] - last[8]) / frames / 1e6, (now[9] - last[9]) / frames,
                (now[10] - last[10]) / frames, (now[11] - last[11]) / frames);
    std::copy(std::begin(now), std::end(now), std::begin(last));
}

} // namespace Gow3PerfLog
