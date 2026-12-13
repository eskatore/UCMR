# Rules for coding agents (Claude, Codex, Copilot, Cursor and others)

These rules apply to every change in this repository. They are the owner's decision and are not up for discussion.

## Language: EVERYTHING in C++. No C, no Python.

**The goal is a codebase that is 100% C++.** Another language is used only where C++ is really impossible or clearly
not practical, and that case is rare. "It is quicker", "the file is already C" or "it is just a small script" are not
reasons.

- **Write all new code in C++** (C++20, built with clang through the existing `build.sh` / CMake setups). This includes
  tools, tests, build and import steps, one-off helpers and fixes.
- **All existing C is ported to C++.** That covered the Uncharted 3 helper (`u3_lan_profiles.cpp` and its `.inc`
  files, C++ since helper v7.278), the PC runtime `gow3_pc/src` and every other `.c` / `.h`: no C of our own is left
  (BearSSL is third-party and stays as it is). Do not add C files or C functions.
- **"Done" means the code is C++.** Reimplementing game code from descriptions and moving our own C to C++ are both
  part of the job; a component still written in C is not finished.
- **Report progress as the share of C++ in the repository** (GitHub's language bar), not only as functions or groups.
- **No Python, ever.** Never add a Python file (`.py`, `.pyw`, `.pyi`, notebooks): not for a feature, a fix, a "quick"
  tool, a test, a build step, a one-off script or a CI step. Never extend existing Python: port the tool (or the part
  you need) to C++, switch the callers, and remove the Python file in its own commit. Never copy Python files into new
  folders (for example a new helper build folder under `u3mp/patcher/build/`).
- **The only accepted exceptions,** because C++ cannot do the job or it would not be practical:
  - third-party libraries kept as they are (for example BearSSL, `u3_bearssl.inc`);
  - a few lines of assembly inside C++ where the game's calling convention or an instruction needs it (calls that
    pass floats in x87 / xmm registers, `int 0x41`);
  - short shell (`bash`) for CI and packaging, PowerShell on Windows, CMake for builds: glue only, anything with real
    logic goes into C++.
- **If you think something really needs another language, stop and ask the owner** before writing it. Do not write it
  "for now".

## Map fixes are part of the PS3 -> PS4 conversion itself

- **Every map and asset fix is built into the asset converters own conversion logic** (the level, actor, DC, sound and
  particle converters in `u3mp/patcher/tools/fixes/`), so the converter writes the correct result directly and the
  import converts each asset in one pass, already fixed.
- **No separate fix-ups:** no new recipe steps that patch converted maps afterwards, and no "convert, then patch"
  pass inside a step either (no second pass that re-reads and edits what the converter just wrote). Fix the rule that
  produced the wrong bytes.
- **The goal is a faster import with fewer steps.** Existing fix-up steps (map-colors, map-lighting, london-fade,
  water-jitter, grass-leaf, facility-collapse, wall-emblem and the like) are turned into converter rules and removed.
- No per-map patches and no md5- or offset-locked edits.

## Keep it simple, but legal and exact

- **Prefer the simplest implementation that does the job**, with fewer moving parts, fewer special cases and no
  layers, options or abstractions nobody needs yet. Before adding code, check whether existing code already does it.
- **Always legal:** code that comes from the game (PS3 or PS4) is reimplemented from a description of what it does,
  never rewritten 1:1 from the original code, so that no copyrighted code is reproduced. Do not copy constant tables
  or values from the game into the source.
- **No copied or identically reproduced proprietary game code** (as in CONTRIBUTING.md): write independent
  implementations that aim to reproduce the required behaviour. Do not copy and paste Naughty Dog's, Bluepoint's or
  Sony's proprietary game code, reproduce whole functions from it, or include large arrays of executable bytes.
  Renaming variables, reformatting code or mechanically translating decompiled code does not make a copied
  implementation independent. Short instruction patterns used only to locate and verify patch sites in the player's
  own copy remain permitted; they must not embed complete game functions or substantial executable code.
- **Simple only when it is exact:** a simpler version is used only if it replicates 100% of what the original does,
  in every case. If the simpler way would change or break any behaviour, keep the full behaviour and do not simplify.
  Check this with a test that runs the old and the new code on the same inputs.

## Assets: PS4 first, PS3 only when PS4 has none

- **Port an asset from the PS3 version only when the PS4 version has no such asset.** If PS4 already has it
  anywhere (multiplayer or campaign), the import uses the PS4 asset: it usually has better textures, and not
  bringing over a second copy keeps the import smaller.
- Example: baseball-shirt Drake (red shirt Drake) is in PS4 as a campaign skin, so it is not ported from PS3; the
  import uses the PS4 asset.
- Before adding a PS3 asset to an import step, check PS4's data (campaign and multiplayer) for the same asset.

## Portable code: Windows, Linux and macOS, x86-64 and arm64

- **Write code that can be compiled on Windows, Linux (all distributions) and macOS, on x86-64 and on arm64.** The
  launcher, the tools and the runtime ship for all three systems from one source. Every fix carries the code for all
  three in the same pull request; a change that builds or works on only one of them is not finished. The Windows,
  Linux and macOS CI builds must all pass before a merge.
- Prefer the C++ standard library (`<filesystem>`, `<thread>`, `<chrono>`, `<mutex>`) and the cross-platform
  libraries already in use (SDL3, Qt, Vulkan, zlib) over Win32, Linux-only or Mac-only calls.
- Where a system call has no portable form, keep it behind one small platform function (Windows, Linux and macOS
  implementations side by side, chosen with `#ifdef _WIN32` / `__linux__` / `__APPLE__`), not spread through the
  code. New code adds every system's side, not a stub.
- Linux means every distribution: no distribution-specific paths or package names in code; link against what the
  packages already bundle.
- CPU: code must compile for x86-64 and arm64. x86 intrinsics or assembly stay behind
  `#if defined(__x86_64__) || defined(_M_X64)` with a portable fallback. Code that runs the game's own x86-64
  instructions (the runtime and the helper) is built for x86-64 and runs under the system's x86-64 translator on arm64
  (Rosetta 2 on Apple silicon, Windows on Arm's x64 emulation, FEX-Emu or box64 on Linux); keep it free of anything
  those cannot run. Everything else ships as arm64 in the arm64 packages (`UCMR_<system>_arm64`, made from the x64
  package's runtime by `tools/package_*.sh` on an arm64 machine; CI jobs `windows-arm64`, `linux-arm64`, `macos-arm64`).
  A library takes the processor of the program that loads it: `u3_online` (launcher, importers) is arm64 there,
  `u2_online` (loaded by the game runtime) stays x86-64.
- Results that must be the same bytes on every processor (the imports, the launcher core's image preparation) are
  built with `-ffp-contract=off -fsigned-char` (no fused multiply-add, signed `char` as on x86-64); FFmpeg stays the
  x64 build in every package, because the import checks its output against fixed checksums.
- No new dependency on single-system tools or libraries (MSVC-only features, COM, the registry, PowerShell-only steps)
  where a portable choice exists. Paths: use `std::filesystem::path` and `/`-safe joins, never hard-coded `\` or
  drive letters. Text: UTF-8 inside the code; convert to wide strings only at a Windows API boundary.
- Build scripts: keep new build and packaging steps runnable from a POSIX shell (bash) as well.

## Versions: keep ONLY the latest

- **The repository holds only the latest version of anything versioned.** Never keep an older version next to a new
  one: no `v7.109/` beside `v7.110/`, no `tool_v2.cpp` beside `tool.cpp`, no `old/`, `backup/` or `-copy` folders.
  Older versions live in git history only.
- **A new helper build replaces the previous one in the same commit:** `git mv u3mp/patcher/build/v<old>
  u3mp/patcher/build/v<new>`, then update its files. `u3mp/patcher/build/` always contains exactly one folder.
  `tools/package_windows.sh` stops when more than one is committed.
- **Never copy files to make a new version.** Change the existing files. Shared code lives in one place and is used
  from there, not duplicated per version.

## Where C++ goes

- Launcher: `launcher-qt/native/` (the core, pages, updates, game setup); the window is the rest of `launcher-qt/` (Qt).
- Game runtime and tests: `gow3_pc/` (build with ninja; see its README).
- New import or recipe steps: a C++ tool built with the launcher, run by the recipe like any other step.
- Console package makers: `u3mp/ps4pkg-source/` and `u3mp/ps3pkg-source/` (the PS3 network layer in its `ppu/`). The
  package builds ship the committed `u3mp/patcher/ps3pkg/ps3net.bin` and do not build it: a change under `ppu/`
  rebuilds the layer and commits that file in the same pull request (`u3mp/docs/CONSOLE-PACKAGE-MAKERS.md`).

## Helper source: several people at once

The Uncharted 3 helper's source is `u3mp/helper-source/` (see CONTRIBUTING.md, section 7).

In short: the contributor syncs their fork, edits only `u3mp/helper-source/`, and opens a pull request; the
maintainer merges it, builds and ships the next helper version (on GitHub: the `Helper` workflow, run by hand on
main, see `u3mp/helper-source/README.md`). Nobody else changes a version number or builds. Each
person writes only in their own marked spots and ports only the rows assigned to them, so changes never collide.
When you work for a contributor:

- **Never make a helper version.** No new or renamed `u3mp/patcher/build/v*` folder, no `build.json` change, no
  version number. Only the maintainer ships helper versions, once per batch, after merging the helper PRs.
- **Never edit or commit the generated block** at the end of `u3_lan_profiles.cpp` (from the line
  `u3x (C++): generated from u3x_fixes.cpp` to the end; it is not published, the file ends with a note there) or any
  built file.
- **Write only between the contributor markers:** C++ in `u3x_fixes.cpp` above `===== end of contributor section
  =====`; `u3x_` prototypes and `U3H` exports in their contributor blocks in `u3_lan_profiles.cpp`. Outside them,
  only turn the function you ported into a one-line wrapper that calls your `u3x_` function. Never change the three
  lines after an end marker. The maintainer's agent appends only at the very end of `u3x_fixes.cpp`.
- **Port only the rows assigned to your contributor.** The old-versus-new tests (`tests/`) are retired; the group
  tests are maintainer-only.

## A fix that needs a new helper: build it right away (maintainer)

- **A change needs a new helper** when it changes `u3mp/helper-source/` (`u3x_fixes.cpp`, `u3_lan_profiles.cpp` and
  its `.inc` files) or anything else the `Helper` workflow builds into the helper. Changes to the runtime, the
  launcher, the import steps or the importer's image patches do not.
- **The maintainer's agent starts the build itself, without being asked.** As soon as the pull requests that change
  the helper source are merged, it runs the `Helper` workflow on main (by hand or through the API; see
  `u3mp/helper-source/README.md`), then opens the pull request for the branch the workflow pushes (`helper-v<new>`)
  and merges it when all checks are green. In a batch of fixes, build once, after the last helper pull request is
  merged.
- **A release never ships helper-source changes without their helper.** Before tagging, `git log <commit of the
  latest helper build>..main -- u3mp/helper-source` must be empty.
- **No helper-source change since the last helper build: no build.** The result would be the same helper.
- **A change that needs a new image hook or stub** (a new flag in `u3_helper_build`'s `version_options`) cannot be
  relinked on GitHub; the maintainer builds that one with the game (README, "Built on GitHub").
- Contributors still never make a helper version (section above).

## Agent tools: context-mode and caveman lite, always on

- **context-mode is always on.** Agents that have the context-mode connector (MCP server / plugin) use it for every
  step that counts, sums, filters or searches more than about 20 lines of data: logs (`boot.log`), build and test
  output, disassembly, big JSON / TSV, long source files, web pages. Run the step with `ctx_execute` and print only the
  answer, not the raw data; use `ctx_search` to find more in output it already indexed. Small output and file edits
  use the normal tools. Do not turn it off or work around it.
- **Caveman lite is the reply style, always on.** Answer first, then the reason, then the next step. Short, complete,
  natural sentences; no greetings, filler, hedging or recaps. Keep every technical fact exact: commands, paths,
  numbers, addresses, error lines verbatim. Never drop a "not", "never", "no" or "only". Use plain full sentences for
  security warnings, irreversible actions, step-by-step instructions and questions to the owner. It applies to chat
  replies only: code, comments, commit messages, pull requests, docs and release notes stay normal, clear prose. The
  style stays on until the owner says "normal mode".

## Other rules

- No game files, no server addresses, host names or credentials, anywhere in the repository or in commit messages.
- Keep the launcher's UI exactly as it is unless the owner asks for a change.
