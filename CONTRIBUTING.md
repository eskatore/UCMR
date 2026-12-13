# 🤝 Contributing

Thank you for helping improve the project. Read the
[README's Contributing section](README.md#contributing) for the contribution scope and workflow.

The rules below are ordered by priority: **legal and distribution requirements come first**, followed by
the contribution process and development priorities. Every contribution must follow all applicable rules.

## 💚 1. Wellbeing — Put yourself first!

A message from the project creator: if you’re reading this, chances are, you may be thinking about contributing. Remember that
this project revolves around a video game, and your personal life comes first. Everyone who wants to contribute is very welcome, but no
contribution is worth harming your mental health, physical health, or prioritizing the project over yourself or your loved ones. Please contribute at a pace that feels comfortable,
and take a break whenever you need one. ❤️

## ⚖️ 2. Legal and distribution requirements — HIGH PRIORITY!

This is an unofficial, non-commercial fan project, not affiliated with Sony Interactive Entertainment,
Naughty Dog or Bluepoint Games. These requirements protect the project and take priority over convenience,
features and implementation preferences. Contributions that break them will be rejected. If prohibited
material is merged by mistake, it must be removed, including from repository history where necessary.

### 🚫 No game files or game-derived data

Do not contribute or distribute game executables, paks, textures, audio, models, text, fonts or images from
the games. This also includes converted or extracted files, patched game images, and tables or blobs copied
out of game files or executables. If a fix needs game data, it must be generated on the player's PC from
their own legally obtained copy, using project code or a recipe step.

### 🔒 No piracy, licence bypass, dumping or game-download assistance

Do not add functionality that gives access to a game the player has not legally obtained, or that bypasses a
licence or copy protection to do so. Do not provide instructions for dumping games, links to game downloads, or
directions for obtaining unauthorized copies.

The launcher processes files locally only so that the player's own PS3 copy can work together with their own
PS4 copy (interoperability), and only within these limits, which every change must keep:

- It works on the player's own copy, on the player's PC. The files it makes are never uploaded, shared or
  packaged by the project.
- No keys are part of this repository or its releases. The launcher reads them from RPCS3's public key files,
  downloaded from RPCS3's repository at a fixed revision and checked by SHA-256.
- A store copy's executable is read, and a store package (game or DLC) is installed, only with that
  copy's own RAP licence, which the player supplies. The launcher checks it before it writes anything: a
  game's RAP must unlock the package's own executable, a DLC's must match it as RPCS3 checks it. A package
  whose licence does not match is refused.
- The only packages installed without a licence are the games' own free updates, which Sony publishes without
  one. When the launcher downloads one, it does so only from Sony's update server and checks it against the
  SHA-1 Sony gives for it.

### 🛑 No copied or identically reproduced proprietary game code

Write independent implementations that aim to reproduce the required behavior. Do not copy and paste
Naughty Dog's, Bluepoint's or Sony's proprietary game code, reproduce whole functions from it, or include
large arrays of executable bytes. Renaming variables, reformatting code or mechanically translating
decompiled code does not make a copied implementation independent.

Short instruction patterns used only to locate and verify patch sites in the player's own copy remain
permitted; they must not embed complete game functions or substantial executable code.

### 🔑 No keys or secrets

Do not include encryption keys, signing keys, passwords, tokens or credentials belonging to the games,
Sony, a server or anyone else.

### 📜 Only code you have permission to share

Contribute your own code, or third-party code whose license permits its inclusion here and is compatible
with the project's GNU GPL v2 or later license. Preserve the required credits, copyright notices and
license notices.

### 💸 Keep the project non-commercial

Do not add donation links, paid features, advertisements or anything sold in connection with this project.

## 🛡️ 3. Community server privacy

Do not publish the community server's IP address or host names in code, documentation, logs, screenshots
or other contributed material.

## 🔀 4. Submit contributions through pull requests

**All contributions must be submitted as a pull request (PR) from a fork.** Follow the scope and coordination
steps in the [README](README.md#contributing), keep each PR focused on one change, and rebase your branch
on the latest `main` before submitting.

Describe the problem, how to reproduce it, what you changed and how you tested it. Build and test your change before sending it: without the maintainer key
(`tools/maintainer_key.sh`) the build scripts make an unofficial test build, whose launcher says so and never updates
itself. Official builds and releases come from the maintainer only, who reviews and tests every contribution before
it is merged.

## 🔄 5. Develop against current supported versions

Keep the launcher and game installation up to date with the versions currently supported by the project.
Base new work on the latest project code and test against that supported launcher and game combination
to reduce compatibility problems and regressions.

State the launcher/build version and game update used for testing in your PR. When changing supported
versions, check that the change does not regress existing supported behavior.

## ⚙️ 6. C++ above everything else

**Everything in this project is written in C++.** Another language is accepted only where C++ is really impossible or
clearly not practical. Pull requests that add Python, add C, or grow existing Python or C are not accepted.

- **New code:** C++ (C++20), for features, fixes, tools, tests and build or import steps.
- **Existing Python** is being replaced (the C is gone: the helper and the runtime are C++): if your change touches
  it, port the part you need to C++ and remove the old code.
- **The only exceptions:** third-party libraries kept as they are (BearSSL), a few lines of assembly inside C++ where
  the game's calling convention needs it, and short shell / PowerShell / CMake glue for CI, packaging and builds.
- If you think something really needs another language, ask the maintainer first.

If you are using a coding agent, it reads the same rules from [AGENTS.md](AGENTS.md).

### 🐧 Portable code: Windows, Linux and macOS, x86-64 and arm64

**Write code that can be compiled on Windows, Linux (all distributions) and macOS, on x86-64 and on arm64.** UCMR ships
for all three systems from one source, so every fix carries the code for all of them in the same pull request, and the
Windows, Linux and macOS builds must all pass. Use the C++ standard library (`<filesystem>`, `<thread>`,
`<chrono>`) and the cross-platform libraries the project already uses (SDL3, Qt, Vulkan, zlib) instead of
single-system calls. Where an operating-system call is really needed, keep it inside one small platform function with
a Windows, a Linux and a macOS version side by side (`#ifdef _WIN32` / `__linux__` / `__APPLE__`), not spread
through the code. x86 intrinsics or assembly stay behind an x86-64 check with a portable fallback. Use `std::filesystem::path` for paths (no hard-coded `\` or drive letters), and keep new
build steps runnable from bash.

## 🎨 7. Assets: PS4 first, PS3 only when PS4 has none

**Write code to impport an asset from the PS3 version only when the PS4 version does not have it.** If PS4 already has the asset
anywhere, multiplayer or campaign, the import uses the PS4 one: it usually has better textures, and not bringing
over a second copy keeps the import smaller. For example, baseball-shirt Drake (red shirt Drake) is used in a playable skin in both Uncharted 2 and Uncharted 3 Multiplayer. However, the skin is already in the PS4 singleplayer, so instead of writing code to import it from PS3, we can write code to use the PS4 version. Before adding a PS3 asset to an import step, check PS4's data for
the same asset.

## 🧩 8. Helper source: working side by side

The Uncharted 3 helper's source is in [`u3mp/helper-source/`](u3mp/helper-source/README.md). Several people port
its code at the same time, so these rules keep pull requests from colliding:


**In short, how a contributor works on the helper:**

1. Click **Sync fork** on your fork of this repo (always before you start, and again after each new helper version).
2. Edit only the files in `u3mp/helper-source/`.
3. Open a **Pull Request**.
4. GitHub builds the helper from your branch (the `Helper` check), so you see at once whether it compiles and fits.
5. The maintainer merges it, then ships the next helper version (also built on GitHub).

**What the GitHub build gives you:**

- **You find out yourself whether your change builds.** The `Helper` check compiles and links the whole helper
  from your branch, with the maintainer's exact compiler version (LLVM 22), and runs every check of the real build:
  compile and link errors, the size limit of each helper region, the helper's entry point, and the reserved area in
  region C (the X window). A red check shows the error in its log. No game, no private files and nothing to install
  are needed.
- **You can play your change before it is merged.** The check keeps the built helper as a download (`helper-build`
  on the check's run page, under Artifacts). It holds a folder `v<version>` with `link.json` and `build.json`: put it
  into your launcher's `u3mp/patcher/build/` folder (launcher 0.86.083 or later), and the launcher offers the
  multiplayer update. The import makes the helper's image from your own game, as for any release. To go back to the
  official helper, delete that folder again and take the update the launcher then offers.
- **The same source gives the same helper.** The build is reproducible: the check's helper is byte for byte the one
  the maintainer ships from the same source. Anyone can check that a released helper comes from the public code.
- **You can build it on your own PC too:** `bash u3mp/helper-source/tools/ci_build_helper.sh <empty work folder>`
  with LLVM 22 (`clang`, `clang++`, `ld.lld`) on the `PATH`, on Windows (MSYS2 CLANG64), Linux or macOS. The new
  build folder is in `<work folder>/out`.

**How nobody gets in each other's way:**

- **Never change a version number or commit a build.** Only the maintainer makes helper versions, once per batch of
  rows (the `Helper` workflow, run by hand on `main`).
- **Write only in your own marked spots** (between the "contributor" marker lines, details below). The maintainer
  writes only at the very end of `u3x_fixes.cpp`, so two people never change the same lines.
- **Port only the rows assigned to you** in the current split file, so two people never work on the same function.

The details:

**Only the maintainer makes helper versions.**
- Never change a helper version: no new or renamed `u3mp/patcher/build/v*` folder, no `build.json`, no version
  number anywhere. The maintainer merges the open helper PRs, then makes **one** new helper version per batch.
- Never commit a built helper or anything generated: not `profile-helper.bin`, and no generated block at the end of `u3_lan_profiles.cpp` (from the line `u3x (C++): generated from
  u3x_fixes.cpp` to the end of the file). Every build adds that block in its own work folder; it is not published,
  and the file here ends with a note where it goes.

**Write only in your own places.**
- New C++ goes into `u3x_fixes.cpp` between `===== contributor section =====` and
  `===== end of contributor section =====`, just above the end line. The maintainer adds code only at the end of
  the file, so the two never touch the same lines.
- New `u3x_` prototypes go into `u3_lan_profiles.cpp` between `contributor prototypes` and
  `end of contributor prototypes`; new `U3H` exports and `_Static_assert` checks go between `contributor exports`
  and `end of contributor exports`.
- The C function you port keeps its name and place and becomes a one-line wrapper that calls your `u3x_` function,
  so every other caller keeps working. That is the only place you edit outside your sections.
- Never change the three lines right after each end marker.
- Take only rows assigned to you (the current split lists who does what) so two people never port the same function.

**Pull requests.**
1. Sync your fork and start a branch from the latest `main` for each batch of rows.
2. Port the rows. The old-versus-new tests that used to be in `u3mp/helper-source/tests/` are retired (see the
   [helper source README](u3mp/helper-source/README.md)); the group tests are maintainer-only, and the maintainer
   runs them on your change.
3. Open the PR with the rows you ported, and check that its `Helper` check is green (fix what its log shows). The
   maintainer reviews, merges, checks it in the game and ships the next helper version with it.
4. After a new helper version ships, update your branch from `main` (`git pull --rebase` on your branch) before you
   continue. Your sections and wrappers carry over.

## ✅ Pull request checklist

Copy this into every pull request (the PR template already has it) and tick every box. A PR with an unticked box is
not merged.

```markdown
- [ ] 1. No game files or game-derived data, no piracy / licence-bypass / dumping / download help, local processing only
      within CONTRIBUTING's limits, no copied game code (only short patterns to find a patch site), no keys or
      secrets, only code I may share (credits and licenses kept), nothing commercial.
- [ ] 2. No community server addresses (IP or host names) anywhere, including logs and screenshots.
- [ ] 3. One focused change from my fork, rebased on the latest `main`; the problem, how to reproduce it, what I
      changed and how I tested it are described below.
- [ ] 4. Tested on the current launcher and game update; both versions are stated below.
- [ ] 5. New code is C++ (C++20); no new or grown Python or C; C or Python I touched is ported to C++; it compiles
      on Windows, Linux and macOS, x86-64 and arm64 (no single-system dependency; system calls behind one platform
      function).
- [ ] 6. Assets come from PS4; a PS3 asset only where PS4 has none.
- [ ] 7. Helper changes: only files in `u3mp/helper-source/`, on a freshly synced fork.
- [ ] My contribution is licensed under the GNU GPL v2 or later.
```

---

By contributing, you agree that your contribution is licensed under the **GNU GPL v2 or later**, like the
rest of the project.
