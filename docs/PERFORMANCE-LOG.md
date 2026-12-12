# Reading the performance log

The game writes its log to `analysis/<game>/attempts/boot-<time>/boot.log`. The launcher's **Performance log**
switch (Settings, on by default) adds statistics every 5 seconds. One log should answer the usual speed questions
without a second run. Every line below starts with a fixed prefix, so `grep "^Perf "` pulls out the whole summary.

Logs never contain user folder names, account names, servers or tokens. Paths show `<user>` in place of the user
folder, and environment values that could hold such data show `<set>`.

## Always present

| Line | What it tells you |
|---|---|
| `Perf header: game ..., launcher ...` (printed when the renderer starts) | Game key, launcher version, and whether the 5 s lines are on. |
| `Perf header: system:` | OS name and version, `Rosetta 2` on Apple silicon, `x64 emulation on Arm64` on Windows on Arm, Wine. Also processor model, cores and threads, installed and free RAM. |
| `Perf header: power:` | Battery or mains power. Thermal state on macOS. |
| `Perf header: GPU:` | Graphics card, vendor, driver name and version (MoltenVK's version on a Mac), Vulkan version, and unified memory yes/no (integrated GPU). |
| `Perf header: video memory heaps:` | Size of each heap, and its budget and use at start (VK_EXT_memory_budget). |
| `Perf header: display ...` | Refresh rate, window and render sizes, vblank, VSync, FPS limit, frames queued, upscaler and preset, async shaders, multithreaded rendering. |
| `Perf header: env:` | Every `GOW3_*`, `UNCHARTED_*`, `MVK_CONFIG_*` and `ROSETTA_*` variable, test-env.txt lines included. A path keeps only its last part. |
| `Perf event: long frame N ms` | A frame over 250 ms and what filled it. It shows the GPU command thread's idle share (waiting for the game), the waits on the GPU, the recording thread, host copies, a presentation frame and U3 job counters, plus compiles and MiB read from files. Limit: 5 per 5 s, 200 per run. |
| `Perf event: no frame for N s` | No frame for 2 s or more (a hang or a load without a loading screen), with the last second's waits and the memory. Printed once per gap. |
| `Perf event: no first frame N s after the renderer started` | A start that shows no frame within 20 s (hang or very long load), with waits and memory. Once per run. |
| `Perf event: loading ... took N s` | A stretch of file reads over 4 MiB/s, with MiB read, files opened, FPS during it, and the same waits. |
| `Perf event: N shader/pipeline compiles` | 10 or more compiles on the GPU thread in 5 s, which means pipeline cache misses. |
| `Perf event: out of memory` | A Vulkan call ran out of video or host memory, with the memory numbers at that moment. |
| `Perf event: GPU device lost` | Time, frame, last FPS and last known memory when the device was lost. The fault report, checkpoints and MoltenVK's own reason follow it. |
| `Perf event: stop (...)` / `Perf event: exit (...)` | An assertion stopped the game, or the game ended normally (window closed, or program end). If neither line is there, the process was killed, crashed (see the fault lines above), or stopped on an unsupported call (`STOP:`). |
| `Slow 5 s (n)` | With the switch off: a window with under half the usual frames, and where the time went. |

## With the Performance log switch (every 5 s)

| Line | What it tells you |
|---|---|
| `Perf frames (5 s)` | FPS, average frame time, 1% and 0.1% low FPS, the longest frame, and counts of frames over 33, 50 and 100 ms. Per frame: draws, dispatches, guest submissions, queue submits, images created, and the render passes begun for the game's draws and the renderer's own blits (the two or three passes of the final picture are not counted): how many, how many of them on the attachments of the pass before (one pass cut in two by a copy, a barrier or a dispatch, or begun again with other load operations), and the megapixels of attachments the passes load and store (width x height x layers, per attachment). A tile-based GPU (Apple silicon) reads every loaded attachment into its tile memory and writes every stored one back, for each pass; a desktop card does not, so the same numbers cost it next to nothing. Last on the line: the draws left out because they could change nothing (no color or depth attachment, no shader that stores anything, no occlusion query open; `GOW3_SKIP_EMPTY_DRAWS=0` records them), the quad lists drawn as triangle lists, and the draws recorded with tessellation stages (quad and rectangle lists drawn as patches, and the game's own patches). MoltenVK runs the first stages of a tessellated draw in a compute pass, which cuts the render pass the draw is in into two, so on a Mac quad lists are drawn as triangle lists (`GOW3_QUAD_TRIANGLES=1` / `0` forces that on / off on any system). |
| `Perf encoders (5 s, per frame, as MoltenVK encodes for Metal)` | The recorded Vulkan commands, counted as MoltenVK 1.4.2 turns them into Metal encoders (one GPU pass each): render, compute (dispatches and buffer fills), copy (buffer and image copies) and other (image blits, resolves and clears), on every system, so a Windows log shows what a Mac would be given. Only one encoder is open at a time; a pipeline barrier outside a render pass ends the open one. Then what ended the compute encoders (a barrier between two dispatches makes two GPU passes of one), and for the render passes on the attachments of the pass before, what lay between the two (`barrier` alone: one pass cut in two by a barrier). On Apple silicon each encoder costs GPU time of its own, so these counts, not the draws, are what a slow frame there is made of. |
| `Perf threads (5 s, % of one core)` | Processor time of every named thread: game threads (`main`, `NdJobWorkerThread x6`, ...), the GPU command thread (`GpuCommandProcessor`), the draw recording thread (`DrawRec`), the Vulkan recorder (`VkRecorder`), draw preparation (`DrawScan`), copy threads, the swap thread. It also gives the GPU command thread's µs per draw, now on macOS too. That is processor time, so it counts the time the thread waits for the draw recording thread (`stage A waited` in `Draw pipe`) when that wait spins instead of sleeping: the wait sleeps on macOS by default, elsewhere with `GOW3_PIPE_DRAIN_SLEEP=1` (`=0` turns the macOS sleep off). |
| `Perf system (5 s)` | The game's processor time against the whole system's. "Other programs" is processor time the game did not use: a browser, an emulator, a recorder. Also page faults (from disk on macOS and Linux), thermal state (macOS) and memory (system free memory on macOS = free + inactive pages, as in the header). |
| `Frame stats` | FPS, worst frame, compiles, GPU command thread idle share, and blocked shares (recorder, host copies, copy threads, GPU ticks = waiting for the GPU; of that, the frames-ahead wait and the part on the draw recording thread). |
| `Frame pacing` | Median, spread and p99 of frame times. |
| `Stall:` (plus indented lines) | Breakdown of each frame over 40 ms. |
| `Memory:` / `System memory:` | Game RAM, video memory against the driver's budget, arenas and images. System RAM, compressed memory, swap and memory pressure (macOS). |
| `Fault stats`, `Download stats`, `EOP readbacks`, `GPU fence waits`, `Wait profile` | Readbacks and CPU faults on GPU-written pages, and waits by caller. |
| `Staging pool`, `GPU: ... arena(s) merged`, `Staging: ... given back` | Growth of buffer memory, and when it is given back. |
| `Draw pipe`, `Constant ring`, `Compiler stats`, `Sizes:` | Work and caches of the draw pipeline. |

## Common readings

- **The game's own threads are the limit**: `Frame stats` shows the GPU command thread idle a lot ("waiting for the
  game"), while a game thread is near 100 in `Perf threads`. U3's `main` mostly waits on job counters (see `Slow 5 s`).
- **Our renderer is the limit**: `GpuCommandProcessor` or `DrawRec` near 100 in `Perf threads` and little GPU wait.
  µs per draw lets you compare builds. A busy `GpuCommandProcessor` with a high `stage A waited` share in
  `Draw pipe` is mostly waiting (spinning) for `DrawRec`, not its own work, unless the drain sleeps (above).
- **The GPU is the limit**: most of the `GPU ticks` share in `Frame stats` is the frames-ahead wait (the command side
  is a frame ahead and waits for the GPU), with the processor threads below 100.
- **The processor and the GPU take turns**: the `GPU ticks` share is mostly other waits: `Wait profile` lines of
  `buffer_cache.cpp` or `vk_rasterizer.cpp` (GPU results the game needs at once: readbacks a fault has to land,
  downloads). The profile names the calling line (needs `GOW3_PERF_DIAG=1`). Of its two `vk_presenter.cpp` lines,
  the one with the large wait is the frames-ahead wait as a whole; the other is the short final wait inside it. The two
  shares in brackets after `GPU ticks` can overlap (the frames-ahead wait may run on the draw recording thread).
- **Video memory**: `Memory: video memory X of Y MiB` near Y, slow image creates, and FPS that follows memory use.
- **RAM or swap**: `System memory` shows swap written or pressure warning, and `Perf system` shows page faults from
  disk.
- **Another program or a throttled laptop**: `Perf system` shows high "other programs", a battery in the header, or a
  thermal state other than nominal.

## Cost and switches

- On the frame path: one clock read and a few relaxed counter loads per frame, measured at about 30 ns (under
  0.001% of a 16.7 ms frame). Nothing per draw.
- System queries (thread times, process and system times, thermal state, memory) run once per 5 s on the log's own
  thread (`PerfLog`), measured at about 20 µs with ~70 threads.
- `GOW3_PERF_LOG=0` turns off the header, the events and the `Perf` 5 s lines (for a same-build comparison).
  `GOW3_SLOW_WINDOW_LOG=0` turns off `Slow 5 s`. The launcher switch controls the rest.
- Heavier tools stay opt-in, through `analysis/uncharted-user/test-env.txt`:
  - `GOW3_PROFILE=5` with `GOW3_DUMP_DIR`: per-thread sampling profiles.
  - `GOW3_GPU_PROFILE=1`: GPU time per pass. It shows nothing on Apple silicon, where timestamps only work at
    command-buffer ends.
  - `GOW3_SUBMIT_STATS=1`: submits by caller, Windows only.
  - `GOW3_GPU_CHECKPOINTS=1`: fuller lost-device trace.
  - `MVK_CONFIG_PERFORMANCE_TRACKING=1`: MoltenVK's own timings.
