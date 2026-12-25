# Build wiring and continuous integration of quickjs and the qjs-* projects

Status: assessment and plan, nothing of section 3 is implemented. Requirements will be added by the
maintainer; implementation waits for them (see "Open questions" at the end).

Written 2026-11-15 from a read of the top-level `CMakeLists.txt`, `cmake/`, `.gitmodules`, the
`CMakeLists.txt` and `cmake/` of every `qjs-*` project, and `cmake-sync.sh status`. Facts below are what
those files say; anything not yet run on a clean machine is marked *unverified*.

## 0. Goals as stated

Continuous integration:

- A user who clones the quickjs fork and any of the `qjs-*` projects can build everything they want in
  one go, without failing on something that is only installed or tweaked on the maintainer's machine.
- **Headline requirement: for adopters and for CI, building the whole stack is one `git clone`, one
  `cmake` run and one `make` or `ninja`, nothing else** (details in 2.0).
- Supported targets:
  - aarch64: Raspberry Pi 4, Termux on an Android phone
  - i686 / x86_64: Linux (Debian, Ubuntu, Alpine), glibc or musl
- musl builds have no GUI modules (libX11 dependencies) by default.
- CI builds against a fresh sysroot: MSYS2, Termux, debootstrap.

Dependencies:

- Shape `Deps.cmake` into a generic system for library dependencies of a project, each satisfied in one
  of three ways: **system installed**, **vendored** in `third_party/` (git submodule), or, when not
  vendored, **built from a temporary clone or an extracted archive**.
- It must suit the `qjs-*` projects, which bind one or more C/C++ libraries.

Coordination from `~/Sources/quickjs`:

- A cmake script that lets the user configure and coordinate the build of the `qjs-*` submodules.
- It decides which modules are built by default (a non-GUI target gets no qjs-imgui, qjs-glfw,
  qjs-nanovg).
- It coordinates the `qjs-*/cmake/Deps.cmake` subsystems for **singleton dependencies**: qjs-imgui,
  qjs-nanovg and qjs-glfw all need GLFW; if GLFW has to be built in-tree it is built once, and every
  module receives the libraries and include paths (source and build directory) of that one build.

Three ways to install quickjs and the modules:

1. Build quickjs with every `MODULE_*` off and install it; build each `qjs-*` separately against it.
2. Build through the submodules (every `MODULE_*` on): a self-contained build of everything including
   all dependencies, with nothing installed beforehand.
3. `qjs-modules` builds the quickjs fork itself when it finds none. This risks a cycle (quickjs building
   qjs-modules through `MODULE_MODULES=ON`). Preferred direction: quickjs does not build its `qjs-*`
   submodules in this mode, the top-level `qjs-modules` takes control of its sibling projects. How is
   not decided.

## 1. Historic, and how it works today

### 1.1 Layout

`~/Sources/quickjs` is the fork of QuickJS (origin `rsenn/quickjs`) with ten git submodules, one per
binding project: `qjs-debugger`, `qjs-ffi`, `qjs-glfw`, `qjs-imgui`, `qjs-lws`, `qjs-modules`,
`qjs-nanovg`, `qjs-opencv`, `qjs-rgfw`, `qjs-sound`. `qjs-net` is deprecated and no longer a submodule (its
last reference in the top-level module list was removed 2026-11-15). The fork carries its own patch series in `patches/`
(debugger, find-module, poll, cmake, qjsc module path).

Each project grew its own `CMakeLists.txt` (48 lines for qjs-rgfw, 1363 for qjs-modules) and copied the
shared `cmake/` files from its neighbours as it was created. That is how the layer came about, and why
it drifts (1.5).

### 1.2 The three ways to get QuickJS, as implemented

- **Way 1, installed engine.** `find_quickjs()` (`cmake/FindQuickJS.cmake`, synced copy per project)
  looks for `quickjs.h` under `CMAKE_INSTALL_PREFIX`, `/usr/local`, `/usr`, `QUICKJS_ROOT`,
  `QuickJS_DIR`. This works today for every project.
- **Way 2, top-level build.** The top-level `CMakeLists.txt` calls
  `add_quickjs_modules_subdirs(GLFW NanoVG ImGui:OFF FFI LWS Modules OpenCV:OFF Sound:OFF
  Debugger:${QUICKJS_DEBUGGER})`, which makes `MODULE_<X>` options and `add_subdirectory()`s each
  enabled `qjs-<x>`. Each module is configured at a quiet message level (`QUICKJS_MODULE_QUIET`), and
  `message_table()`/`dep_summary()` print through it. Inside one configure the quickjs build tree is the
  engine: `QUICKJS_BUILD_ROOT` and friends are plain variables that children inherit.
- **Way 3, `BUILD_QUICKJS`.** `cmake/BuildQuickJS.cmake` (synced; in glfw, lws, ffi, sound, opencv,
  nanovg, modules) clones `git@github.com:rsenn/quickjs.git` (https fallback) into `third_party/quickjs`
  or `<build>/quickjs-src`, fetches the `qjs-modules` submodule, configures and builds it **at configure
  time** (`qjsc` and `qjs` are needed while configuring), and passes `-DMODULE_<X>=OFF` for every sibling
  so quickjs does not build the projects that are building it. `BUILD_QUICKJS` is `ON`, `AUTO` (default:
  only when no installation is found) or `OFF`. A cross compile needs a host `qjsc` supplied.

The cycle named in the goals is therefore already broken by a convention (`MODULE_<X>=OFF` passed to the
child) rather than by a design: the child build of quickjs includes `qjs-modules/cmake/*.cmake` from
the checked-out `qjs-modules` submodule (top-level `CMakeLists.txt` lines 79 to 81), so qjs-modules is
both a dependency of the engine's build and one of its modules.

### 1.3 Module selection today

- `add_quickjs_modules_subdirs()` defaults every listed module to `ON` except those marked `:OFF`.
  **`GLFW` and `NanoVG` are ON by default, `ImGui` is OFF.** There is no test for a GUI target: on a
  headless or musl machine GLFW and NanoVG are configured, and fail where X11 or OpenGL is missing
  (*unverified on a fresh sysroot*, but nothing in the call site prevents it).
- `RGFW` is not in the list on purpose: qjs-rgfw is a skeleton, an intended project for later. It stays out of the
  default build and out of CI until it has a binding; discovery (2.4) must not pick it up by accident (a
  `status: skeleton` marker in its module metadata, or an explicit exclude list).
- qjs-modules has its own `MODULE_*` family for the modules inside it: `MODULE_ARCHIVE`, `MAGIC`,
  `MYSQL`, `PGSQL`, `SQLITE` (ON/OFF/AUTO, `AUTO` by default, `OFF` on WASI and Emscripten),
  `MODULE_BCRYPT`, `DIGEST`, `SERIAL`, `GPIO` (OFF), `WASM`. `SERIAL` and `GPIO` are forced off for
  WASI, Emscripten and `musl-gcc`. The same name `MODULE_<X>` therefore means "a whole qjs-* project" at
  the top and "a module inside qjs-modules" one level down.
- The top-level build lists no per-target defaults beyond `WASI`/`EMSCRIPTEN` (which turn off shared
  modules); aarch64, Termux and Alpine are not distinguished anywhere.

### 1.4 Third-party libraries: five generations side by side

How each project satisfies its libraries today:

| Project | Libraries (examples) | Mechanism |
|---|---|---|
| qjs-modules | zlib, OpenSSL/LibreSSL, libarchive, libmagic, MariaDB, libpq, SQLite, libb2, bzip2, lz4, lzo2, zstd, liblzma, libserialport, wasm3, pigpio | `cmake/deps/Find*.cmake` and `Build*.cmake` pairs, `BUILD_LIB<X>` and `MODULE_<X>` ON/OFF/AUTO, `Deps.cmake` build policy. Two of them (zlib, openssl) are registered with `dep_declare()`; the rest still use their own `use_<dep>` macros and result variables. Vendored copies in `third_party/` (libarchive, pigpio, libserialport, wasm3, wamr, ...) are submodules; libpq, MariaDB, SQLite and OpenSSL are cloned from git into `third_party/` on demand. |
| qjs-sound | portaudio, portmidi, sndfile, samplerate, soundtouch, aubio, rubberband, FFTW3 | `Find<Lib>.cmake` + `Build<Lib>.cmake` per library on top of `VendoredLibrary.cmake`: `BUILD_<LIB>` OFF = system, ON = `add_subdirectory()` of the submodule, static and PIC. Rubber Band compiled directly (Meson-only upstream). FFTW3 via `ExternalProject_Add` of a tarball in `third_party/`. LabSound and STK via `ExternalProject_Add`. |
| qjs-lws | libwebsockets, mbedTLS, LibreSSL, brotli, zlib, libcap | `BuildLibwebsockets.cmake` (dual PIC/non-PIC `ExternalProject_Add`), `BUILD_LIBWEBSOCKETS` defaults **ON**, 1050-line `CMakeLists.txt` with its own patch step (`ApplyPatches.cmake`). |
| qjs-glfw | GLFW, gl3w, GLEW | `BUILD_GLFW` (OFF) with `BuildGLFW.cmake` (one-time source-prep project, PIC and non-PIC variants), `BuildGL3W.cmake`. Submodules `glfw`, `gl3w` use **https** URLs. |
| qjs-imgui | GLFW, gl3w, imgui, OpenGL | `FindGLFW.cmake` only; the `BUILD_GLFW` branch is commented out (`#[[ ... ]]`). `find_package(OpenGL REQUIRED)`. Submodule URLs are **ssh** (`git@github.com:rsenn/...`). |
| qjs-nanovg | GLFW, GLEW, nanovg | `FindGLFW.cmake`, `BuildGLEW.cmake`, ssh submodule URL. |
| qjs-ffi | libffi, tinycc | `BUILD_LIBFFI` AUTO/ON/OFF, `BuildLibFFI.cmake`, `BuildLibTCC.cmake`; `third_party/libffi`, `tinycc` are checked out, not submodules. |
| qjs-opencv | OpenCV, libpng (pngpp), freetype, exiv2, libcamera/LCCV | `pkg_search_module`, `find_package`; LCCV via `add_subdirectory()`; submodules mix https and ssh. |
| qjs-rgfw, qjs-debugger | RGFW header-only; none | trivial. |

Common to all of them: the choice "system, vendored or fetched" is made by a differently named switch
(`BUILD_FOO`, `BUILD_LIBFOO`, `BUILD_FOO=ON` means "build" in one and "build even when installed" in
another), with different defaults (lws and the qjs-modules AUTO policy build what is missing; sound and
glfw use the system unless asked).

`cmake/Deps.cmake` (qjs-modules only, synced by `cmake-sync.sh` from the skill's canonical copy, see
`~/Sources/rsenn/skills/quickjs-native-bindings/cmake.md`) already provides:

- toolchain probing (`toolchain_prefix/includedir/libdir/pkgconfigdir`, `toolchain_divert()`) so that
  `pkg-config` and `find_*()` look at the target's sysroot, not the host's, including pkgcfg and its path
  map for MSYS2-style prefixes;
- a registry: `dep_declare` (`FIND`, `BUILD`, `DEPENDS`, `BUILDER`, `TOOLS`), `dep_resolve(name SUFFIX
  PIC BINARY SOURCE)`, `dep_provide`, `dep_get`, `dep_tree`, `dep_summary(DEFER)`;
- a policy: `BUILD_<LIB>` and `MODULE_<m>` as ON/OFF/AUTO, `DEPS_BUILD` (REQUESTED, NONE, CMAKE, ALL),
  `DEPS_MISSING` (DISABLE, FAIL), `dep_gate()` returning FOUND, BUILD or SKIP.

What it does not have: a notion of **vendored in `third_party/`** as a third source between "system" and
"clone", a **download of an archive** (only git clones), a registry **shared between projects** (it is
a per-configure `GLOBAL` property set, so qjs-glfw's configure cannot see what qjs-imgui resolved
unless both are `add_subdirectory()`d into the same top-level configure *and* both use it), and a way to
name a library such that two projects asking for "glfw" get the same answer.

### 1.5 Drift of the shared cmake layer

`scripts/cmake-sync.sh status` (2026-11-15):

- `FindQuickJS.cmake` differs from the canonical copy in **8 of 9** projects, `QuickJSModule.cmake` in
  7 (rgfw has none), `BuildQuickJS.cmake` in 5 (3 have none).
- `Functions.cmake`, `Checks.cmake`, `Compat.cmake`, `UseMultiArch.cmake` have **no canonical copy**:
  `Functions` exists in 5 variants across 9 projects, `Checks` in 3, `Compat` in 3, `UseMultiArch` in 2
  largest groups of 6 and 1. Several are whitespace-only differences, but not all.
- `Deps.cmake` is only in qjs-modules.
- `qjs-glfw`, `qjs-imgui`, `qjs-nanovg` each carry their own `FindGLFW.cmake` (glfw and imgui also
  `BuildGL3W.cmake`, glfw and imgui `BuildGLFW.cmake`); there is no shared GLFW.

The top-level quickjs build includes `qjs-modules/cmake/Functions.cmake`, `Checks.cmake`, `Compat.cmake`
directly, so the engine build depends on a submodule's copy of those files being compatible.

### 1.6 What exists for CI

- `qjs-modules` and `qjs-opencv` have a `pages.yml` workflow (documentation site only).
- No workflow builds or tests anything, anywhere.
- `Dockerfile` (alpine 3.24) installs `build-base`, git, cmake, ninja and the `-dev` packages of the
  non-GUI libraries (brotli, bzip2, file, libb2, libcap, libpq, libressl, libwebsockets, lz4, lzo,
  mariadb-connector-c, mbedtls, sqlite, xz, zlib, zstd). It is the closest thing to a recorded "what a
  clean musl box needs", but is not run by anything and does not install a libX11 set.
- Cross and foreign toolchains exist as ad hoc scripts: `cfg.sh`, `cmake/wasi.toolchain.cmake`,
  `cmake/emscripten.toolchain.cmake`, and build logs for i686 MSYS and MinGW in the tree.

### 1.7 Things that will break a user's first build (found, not yet reproduced on a clean machine)

1. **Submodule URLs.** `qjs-glfw` and `qjs-opencv` use https for the upstream libraries, but the
   quickjs fork's own `.gitmodules` (all ten `qjs-*`), `qjs-imgui`, `qjs-nanovg`, `qjs-rgfw`, `qjs-sound`
   and most of `qjs-opencv` use `git@github.com:`. A `git clone --recursive` by someone without an ssh
   key for github fails. `QUICKJS_GIT_URL` defaults to ssh with an https fallback, which only helps
   where the build itself clones.
2. **GUI modules on by default** (1.3): a headless or musl target configures GLFW and NanoVG.
3. **`BUILD_LIBWEBSOCKETS=ON` by default in qjs-lws**: every first build compiles libwebsockets and
   LibreSSL or mbedTLS; fine for self-contained, wrong for "use my distro's".
4. ~~`qjs-rgfw` unreachable~~: intended, it is a skeleton for later (1.3); not a defect.
5. **A configure-time quickjs build** (`BUILD_QUICKJS`) needs network, a submodule fetch and a host
   `qjsc`; there is no cross story for it beyond "supply one".
6. **`CMAKE_BUILD_TYPE` defaults to Debug** in qjs-opencv at least (line 9), unlike the others.
7. **Per-project state in `third_party/`**: archives and clones are written into the source tree
   (`third_party/fftw-3.3.10.tar.gz`, `openssl`, `postgres`, `sqlite`, `mariadb-connector-c`), which dirties
   a user's checkout and is not cleaned by deleting the build directory.

### 1.8 What the first configure on a fresh Termux showed (2026-11-15)

The maintainer reinstalled Termux (aarch64, CMake 4.5.0, clang 21.1.8, quickjs **not installed**) and ran the
configure of every project from `~/restore-configure.log`. This is the first real "clone and configure on a clean
machine" run, and it found the following (bugs are in each project's `BUGS`, follow-ups in its `TODO.md`):

| Finding | Where | Effect |
|---|---|---|
| `BuildQuickJS.cmake` forwards `CMAKE_SYSTEM_NAME=Android` to the nested quickjs configure; CMake then marks it cross compiling, quickjs uses the bare name `qjsc`, `repl.c` fails with `qjsc: No such file`, Error 127 | qjs-ffi, qjs-glfw, qjs-lws, qjs-modules (`cmake/deps/`), qjs-nanovg, qjs-sound; canonical copy in the skill; root cause also in quickjs `CMakeLists.txt:727` | **every project with `BUILD_QUICKJS` failed its first configure** (way 3 of section 0 does not work natively on Termux) |
| `FindQuickJS.cmake` of the older vintage prints default paths as if quickjs were installed and then `pkg_search_module(QUICKJS REQUIRED quickjs)` aborts; no `BuildQuickJS.cmake` | qjs-imgui, qjs-opencv (qjs-rgfw has the same line, but it is a skeleton for later) | cannot configure without an installed quickjs |
| `lib/pathmap/` sources and headers are untracked in git, the module globs them: `No SOURCES given to target: pathmap` | c-utils | a fresh clone cannot generate |
| `check_cflag()` stores its result in the cache variable `RESULT`, so after the first probe all flags report the first answer (`-w -O0 -ggdb -g3 -g` all "not supported") | the `Checks.cmake` copy of 7 projects | flags silently dropped; verified with a scratch project |
| `-DTERMUX=TRUE` without a cache type is ignored by ExternalProject ("does not match regex") | qjs-lws `BuildLibwebsockets.cmake:381` | the Termux resolv.conf patch is not applied in the libwebsockets build |
| `try_compile` of the C++ standard probe mixes two signatures | qjs-opencv `cmake/CheckFlags.cmake:164` | probe result untrustworthy |
| Termux package `openjpeg` references binaries that live in `openjpeg-tools` | OpenCV source build (not a qjs-* project) | `find_package(OpenJPEG)` fails until `pkg install openjpeg-tools` |
| CMake 4.5 warnings: CMP0225 (ExternalProject, lws, sound, modules), CMP0175 (quickjs `CMakeLists.txt:743`, `SOURCES` in `add_custom_command`), CMP0153/CMP0219 (c-utils), CMP0072 (FindOpenGL, imgui, nanovg), `project()` before `cmake_minimum_required` (c-utils), `endif()` argument mismatch (lws), `cmake_minimum_required(3.5)` deprecation | all | noise now, errors under a newer policy |
| The configure of qjs-lws patches `third_party/libwebsockets` in place ("applied 0010-cygwin-msys-...") | qjs-lws | a default configure writes into the source tree (violates 2.1) |
| The search path gets `lib/aarch64-linux-android/aarch64-unknown-linux-android30/quickjs` (compiler triple with API level as a directory) | old `FindQuickJS.cmake` | a bogus entry in the module path |

What this says for the CI (and why it was not caught before): the maintainer's machine always has quickjs
installed, an older CMake, and `-dev` packages in place, so the "no quickjs installed, newest CMake, fresh
prefix" path (way 3 and the headline recipe of 2.0) was never run. Nothing here needed a special target to fail:
it fails on any machine without an installed quickjs, only Termux made the cross-compiling mistake visible.

## 2. Goals and requirements for a developer-friendly, CI-suitable build

### 2.0 Headline requirement: one clone, one cmake run, one build

```sh
git clone https://github.com/rsenn/quickjs          # no --recursive, no ssh key, no account
cmake -S quickjs -B build                           # -G Ninja or the default Makefiles, no -D needed
cmake --build build                                 # make or ninja
```

That is the whole recipe on a machine that has a compiler, cmake, a build tool and git. CI rows run
exactly these three commands (plus `ctest` and `cmake --install`), and a row that needs a fourth step is
a bug in the build, not a line in the workflow. Consequences:

- **Submodules are populated by the configure**, only those the enabled modules need, including nested
  ones. Two paths, same pinned result:
  - inside a git checkout: `git submodule update --init --depth 1 -- <path>` run by cmake;
  - without git metadata (a GitHub source tarball or zip contains **no** submodules): fetch the archive
    of the exact commit into the build directory. This needs a committed manifest (path, https URL,
    commit, archive URL, hash), because `git ls-tree` of the superproject is not available there.
  - Either way nothing is written into `third_party/` outside what a submodule update would write, and
    an already populated submodule is used as is (a maintainer's edited checkout is never touched).
- **https only** for every URL cmake touches (1.7 item 1); the maintainer's ssh remains a local
  `insteadOf` setting.
- **All failures that need the user happen at configure time, with the fix named**, never half way
  through a build: a missing compiler, no network with an empty cache, a GUI library that is required
  because the user asked for the module with `-DMODULE_<X>=ON`.
- **The default profile configures and builds without any `-D`**, picks the modules the target can
  have (2.4) and skips the others with one summary line each.
- **The engine is part of the same build graph.** quickjs, its `qjsc`, `qjs`, `qjsm` and every enabled
  module are targets of one configure (way 2). A configure-time sub-build of the engine
  (`BUILD_QUICKJS` today) is only the fallback for a standalone `qjs-*` project, not the route of the
  headline recipe; a second `cmake` invocation or an `install` before the build is never required.
- **No host tools beyond cmake, git (optional), a compiler and make or ninja.** A dependency whose
  upstream build needs more (SQLite's `tclsh` for `sqlite3.c`, Rubber Band's meson, gperf, perl for
  OpenSSL) is taken in a form that does not: the amalgamation archive, direct sources, or the tool
  itself is fetched and built first as a build step. The declared `TOOLS` of a dependency that cannot
  avoid it are checked at configure time and named in the message.
- **Same recipe on every supported target.** Cross builds add only `-DCMAKE_TOOLCHAIN_FILE=...`;
  Termux and Alpine run it as written.
- **Re-running is cheap and safe**: a second configure does not re-clone or re-download, a changed
  option does not leave the tree half built, `rm -rf build` resets everything (2.1, nothing outside the
  build directory except the optional download cache).

### 2.1 Principles

- **One vocabulary.** The same option names and values in every project: `MODULE_<X>` (what is built),
  `BUILD_<LIB>` (where a library comes from), each `ON | OFF | AUTO`; `DEPS_BUILD` and `DEPS_MISSING`
  as policy for the tree. The two levels of `MODULE_` (1.3) get distinct prefixes or documented scoping.
- **The default must build on a clean machine** with only the compiler, cmake, a build tool, git and
  the libc: no option the user must know about, no GUI module without the GUI libraries, no library
  missing silently.
- **Missing is an explicit, reported outcome**: a module is switched off with a warning that names the
  switch to change it (already implemented in `dep_gate()`), or the configure fails (`DEPS_MISSING=FAIL`,
  for CI, where a silently skipped module is a bug).
- **Nothing written into the source tree** by a default build (clones, archives, patches applied in
  place go to the build directory or a user cache dir, `third_party/` stays what the submodules put there).
- **One implementation of each shared piece**, with `cmake-sync.sh` reporting `=` for every project.

### 2.2 Dependency sources: system, vendored, fetched

For every library a project binds, in this order of preference, overridable per library:

| Source | When | Result |
|---|---|---|
| `system` | `find`/pkg-config finds a usable install (and passes the behaviour probe where one exists, e.g. aubio's FFT size) | include dirs, libraries, link flags |
| `vendored` | `third_party/<name>` is populated (submodule checked out) | built static (PIC where a module `.so` links it) |
| `fetched` | neither; `DEPS_BUILD` allows it | built from a temporary clone, or an extracted archive (URL + hash), in the build directory |

Requirements on the mechanism:

- A fixed result contract per library: `<NAME>_SOURCE` (`system|vendored|fetched|missing`),
  `_INCLUDE_DIRS` (list, source **and** build include dir where a build generates headers),
  `_LIBRARIES` (link order kept), `_LINK_FLAGS`, `_TARGETS`, and what it was built with (already the
  `dep_provide()` shape).
- Per-flavour results: shared-module link (PIC) and static-module link (non-PIC) of the same library
  are separate suffixes (already `dep_resolve(... SUFFIX ... PIC ...)`).
- Archives: `URL`, `URL_HASH`, mirror list, extraction into `<build>/_deps/<name>-src`, honouring
  `FETCHCONTENT_FULLY_DISCONNECTED`-style "offline" so a CI cache is usable.
- Declared metadata separate from procedure: name, pkg-config module, headers, library names, version
  range, probe, submodule path, git URL and tag or archive URL and hash, builder kind (cmake, autotools,
  meson, direct sources), required tools, platforms where it applies. A declaration should read as data;
  the generic code decides.
- Every fetch is pinned (tag or hash), never a default branch.
- Cross compilation is first class: system lookup goes to the target sysroot (`toolchain_divert()`),
  builds use the target toolchain, host-tools (`qjsc`, `tclsh`, `gperf`) are named explicitly.

### 2.3 Singleton dependencies across projects

When qjs-glfw, qjs-imgui and qjs-nanovg (and libffi for qjs-ffi plus anything that uses it, zlib and
OpenSSL for lws and modules) all want the same library:

- Resolve it **once per configure**, in a registry that all projects in that configure read and write.
  Today the registry (`DEP:*` global properties) is already global to a configure; what is missing is
  that projects *use* it and that two projects asking for "glfw" agree on one declaration.
- The first project (or the coordinator, see 2.4) that resolves `glfw` publishes the result; the
  others call `dep_resolve(glfw ...)` and get it without a second build. Differences in what two
  consumers need (PIC vs non-PIC, shared vs static) are suffixes of one declaration, not two
  declarations.
- The result carries both locations a consumer needs: the **source** include dir and the **build**
  include dir, and the library in the build tree (not the install tree) for compile and link, with the
  install location only for rpath (same rule as the QuickJS contract in `cmake.md`).
- A project must build standalone (clone only that project, run cmake) and give the same library
  result; the coordinator only removes the duplicates.

### 2.4 The coordinator for `~/Sources/quickjs`

A cmake script (or the top-level `CMakeLists.txt` itself) that:

- Makes `MODULE_<X>` **target-aware defaults** instead of a fixed `:OFF` list: GUI modules (glfw,
  imgui, nanovg, rgfw) default AUTO/ON only when the target has the GUI libraries (X11 or Wayland or
  Win32 or Cocoa, plus OpenGL) and is not musl; the check happens before any module is configured.
  Pi and Termux have their own rows.
- Discovers modules from the checked-out submodules instead of a hard-coded list, skipping projects marked as
  skeleton (qjs-rgfw).
- Reads each module's **dependency declarations** before building anything: a module exports a small
  file (or calls a function) listing what it needs, so the coordinator can resolve singletons first and
  report one summary (`dep_summary`) for the tree.
- Honours the three installation ways (2.5).
- Offers a cached **profile** (`-DQJS_PROFILE=minimal|desktop|server|ci-full`) that sets `MODULE_*`,
  `DEPS_BUILD` and `DEPS_MISSING` together, so "build all I can" and "build only what is safe here" are one
  switch.

### 2.5 The three installation ways, made explicit

1. **Engine first.** Configure quickjs with no `MODULE_*`, install; configure each `qjs-*` with
   `-DQUICKJS_PREFIX=<prefix>` (or by `find_quickjs()`); each project must also be able to resolve its
   own dependencies without the others. Check in CI: configure and build every project against only
   that install.
2. **Everything in-tree.** One configure of the top-level with every module on; the engine, the modules
   and every dependency come from one build tree, nothing installed. Check in CI: build in a tree whose
   `CMAKE_INSTALL_PREFIX` does not exist, then run the tests with `QUICKJS_MODULE_PATH` at the build
   tree.
3. **`qjs-modules` as the entry point.** Decision to make (see Open questions); candidate design: when
   `qjs-modules` is the top-level project and finds no engine, it builds the quickjs fork **without any
   qjs-* module** (a child configure with every `MODULE_<X>=OFF`, as `BuildQuickJS.cmake` does today),
   and itself becomes the coordinator for the siblings that are present beside it; quickjs's own
   top-level never adds `qjs-modules` as a subdirectory in this mode, which removes the cycle by
   construction rather than by a passed flag.

### 2.6 CI requirements

- **Matrix**: {x86_64, i686, aarch64} x {glibc (Debian, Ubuntu), musl (Alpine)} plus aarch64 Termux and
  Raspberry Pi OS; WASI and Emscripten as the existing cross targets; MSYS2 and MinGW as a later row.
- **Fresh sysroots**, built by the job and thrown away: `debootstrap` (Debian, Ubuntu, Pi OS,
  `--arch` with qemu-user for aarch64 and i686), an Alpine minirootfs (`apk --root`), a Termux
  bootstrap (aarch64 under qemu-user or a runner), an MSYS2 install. The job installs only the
  documented package list for that row, so the list **is** the documentation of the prerequisites.
- **Each row runs**: configure with the default profile (must succeed, no skipped module that the row
  expects), build, run the test suite, install into a staging dir, run `qjsm` from the staging dir with
  a clean environment, `ldd`/`readelf -d` check that no module links a path outside the staging prefix
  or the system.
- **Second pass per row**: a configure with `DEPS_MISSING=FAIL` and `DEPS_BUILD=ALL` in a sysroot **without**
  the `-dev` packages, so the vendored and fetched paths are the only source (the "self-contained" claim
  proved, not assumed).
- **First configure without an installed engine** is its own required row per project (not only for the top-level):
  `cmake -S qjs-<x> -B b` with no quickjs installed must succeed (it builds the engine, way 3). 1.8 shows this
  is where most of the failures were. The same row runs with the newest CMake (Termux ships 4.5.0 at the time of
  writing) **and** the oldest supported (3.18, the Raspberry Pi 4), because the two fail differently (new policy
  warnings and removed compatibility on one side, missing commands on the other).
- **CMake warnings from our own files are failures** in CI (`--warn-uninitialized`, policy and author warnings of
  files under `cmake/` and `CMakeLists.txt` of the projects, not of third-party modules), so CMP00xx noise cannot
  accumulate unseen; a warning allow-list file records the accepted ones.
- **No write outside the build directory**: after configure and build the row runs `git status --porcelain` in
  every source and submodule tree and fails if anything changed (catches in-place patching such as the
  libwebsockets patches, and archives written to `third_party/`).
- **Fresh clone check**: `git clone` over https with no credentials, `git submodule update --init
  --recursive`, then build. This is the check that fails today (1.7 item 1).
- Network access policy: fetches go through a cache or mirror in CI; a run with the network off must
  still succeed from a populated cache.
- Artifacts: logs of every `ExternalProject` step (already `*-configure.log`, `*-build.log`), the
  `dep_summary` table, the module list built.

### 2.7 Developer experience

- One document of options (this file's table, kept next to the option declarations).
- `cmake --build . --target help-deps` (or a configure-time table) printing each library, its source
  and why (found at ..., built from third_party/..., missing, disabled by ...).
- `cmake-sync.sh status` clean (all `=`) is a CI check.
- No path or switch that only works with the maintainer's installed set: a CI row named "maintainer
  box" is not a goal, a debootstrap row is.

### 2.8 Proposed additional goals (not yet agreed)

Each is a proposal for the maintainer to accept, change or drop.

1. **Binary distribution, not only source builds.** CI publishes per-target tarballs of
   quickjs + qjsm + modules (aarch64/x86_64/i686, glibc/musl, Termux). Most users then never build.
   Static musl builds are the portable baseline; Cosmopolitan (APE) is a candidate extra row.
2. **Reproducible, pinned builds.** One lock file (tag or hash per vendored/fetched library and per
   submodule), a `SOURCE_DATE_EPOCH`-clean build, and a CI check that two builds give identical
   `qjsm`. Makes "works on my machine" bugs bisectable.
3. **Dependency update bot.** A scheduled job that tries the newest tag of each pinned library on the
   matrix and opens a change on success; catches upstream breakage (libwebsockets, FFTW, OpenSSL) early.
4. **Sanitizer and leak rows.** An ASan/UBSan row on x86_64 glibc running the test suites; the skill
   already says finalizer bugs show only under such a tool (SKILL.md section 19).
5. **Per-module smoke test as a contract.** Every module ships a 10-line test (`import`, construct one
   object, call one function, GC); CI runs it for every module the row built, so a module that
   configures but cannot load (wrong init symbol, missing `NEEDED`) fails the row. Add the
   `ldd -r` / `-Wl,-z,defs` check from the skill's git-built-libraries notes.
6. **A `doctor` target.** `cmake --build . --target doctor` (or a script) prints toolchain, sysroot,
   which libraries were found where, what is missing and the exact command to fix it per distro
   (`apt install ...`, `apk add ...`, `pkg install ...`, `pacman -S ...`). Same table feeds the
   documented package lists, so docs and CI cannot drift.
7. **Presets.** `CMakePresets.json` with `default`, `minimal`, `desktop`, `ci-<row>`,
   `cross-aarch64`, so users run `cmake --preset desktop` instead of remembering `-D` flags; CI
   uses the same presets.
8. **Build cost controls.** ccache/sccache in CI and an opt-in locally; a shared download cache
   (`DEPS_CACHE_DIR`); `DEPS_BUILD=REQUESTED` stays the default so a first build is not hours of
   OpenSSL, LibreSSL, libpq, FFTW.
9. **Install layout and packaging.** One install layout for all projects (module dir, js module dir,
   pkg-config `.pc` and CMake package `quickjs-config.cmake` so `find_package(QuickJS)` works
   for third parties), plus `cpack` rows for `.deb`, `.apk` (APKBUILD) and Termux `.deb`.
10. **Consumer test of the install.** A tiny external project that does `find_package(QuickJS)`,
    builds a module against the installed tree and loads it; catches missing headers, wrong rpaths,
    stale `.pc` files (way 1 verified end to end).
11. **Header and ABI hygiene.** Check that each module exports only `js_init_module` (shared) or
    `js_init_module_<name>` (static) (`nm`), and that a module built against one engine build loads
    in another of the same version.
12. **Docs and site build in CI.** The `pages.yml` jobs run on the same matrix trigger, and the
    options table, package lists and `doctor` output are generated into the site so they are never
    stale.
13. **Windows as a tracked target.** MSYS2/MinGW rows (the tree already carries MinGW and MSYS logs),
    reported but not gating at first.
14. **Failure triage aids.** Every failed row uploads `CMakeError.log`, all `ExternalProject` logs and
    the dependency table; a fixed message format for "module X skipped because Y" so a log search
    finds them.
15. **Support policy written down.** Minimum cmake (3.5 is declared today, the code already uses
    3.19+ features like `cmake_language(DEFER)`), minimum compiler, minimum libc/kernel per row; CI
    includes the oldest supported cmake and compiler.

## 3. Plan

Order is chosen so each step is useful alone and leaves the tree building. Each step ends with its CI
row green before the next starts. No step is started before the requirements in section 2 are
confirmed (see Open questions).

### Step 0: baseline (no behaviour change)

00. Fix what 1.8 found, in this order, since each blocks the next: (1) `BuildQuickJS.cmake` forwards
    `CMAKE_SYSTEM_NAME` only when really cross compiling (canonical copy, then `cmake-sync.sh apply`), (2)
    quickjs `CMakeLists.txt:727`: build a native `qjsc` when cross compiling without one, (3) c-utils: commit
    `lib/pathmap/`, (4) adopt the canonical `FindQuickJS`/`BuildQuickJS` in qjs-imgui, qjs-opencv,
    (5) `check_cflag()` result name, (6) lws `-DTERMUX:BOOL=TRUE`. After these, the Termux restore log should
    show no failed configure.

0. Make the 2.0 recipe the first CI job: a container with only compiler, cmake, ninja and git, three
   commands from a credential-free `git clone`. It fails first; every later step is judged by it
   turning green on more rows.

1. Add `docs/build-and-CI.md` (this file) and a `docs/build-options.md` generated or maintained from the
   option declarations.
2. Add the CI skeleton: one workflow with the matrix of 2.6 that only runs configure and build with the
   current defaults, **allowed to fail**, to record what actually breaks on a clean sysroot. This turns
   1.7 from "found" into "reproduced" and fixes the order of the next steps.
3. Fix the submodule URLs to https (item 1 of 1.7) with `url = https://...` and, for the maintainer,
   `git config url.git@github.com:.insteadOf https://github.com/` in a setup note. Same for
   `QUICKJS_GIT_URL`.

### Step 1: reconcile the shared cmake layer

1. Canonicalise `Functions`, `Checks`, `Compat`, `UseMultiArch` (the differing groups listed in 1.5;
   whitespace-only groups first, then the real differences, each decided with the maintainer).
2. `cmake-sync.sh apply` to every project until `status` shows `=` everywhere; make that a CI check.
3. Make the top-level quickjs include its own copies (or the canonical ones) rather than reaching into
   `qjs-modules/cmake/` (removes the engine-depends-on-a-submodule edge noted in 1.5).

### Step 1b: bootstrap of submodules and archives (needed for 2.0)

1. A `cmake/Bootstrap.cmake` (canonical, synced) with `bootstrap_source(<name> PATH <third_party/x>
   URL <https> COMMIT <sha> ARCHIVE <url> HASH <sha>)`: use the populated path; else
   `git submodule update --init --depth 1` when `.git` exists; else download and extract the archive;
   else fail at configure with the three ways to fix it.
2. A generated manifest (`manifest/submodules.cmake`, produced from `.gitmodules` and
   `git ls-tree` by a script, checked by CI to be current) so the no-git path knows the commit and hash.
3. The top-level and every `qjs-*` call it before they look at their `third_party/` directory; nested
   submodules (libarchive and others inside a submodule) are handled by the same call.
4. Enabled modules only: a disabled module's submodules are never fetched.

### Step 2: `Deps.cmake` as the generic system

Extend, do not rewrite; the registry, policy and toolchain parts stay.

1. **Declaration as data.** `dep_declare()` gains `SUBMODULE <path>`, `GIT <url> TAG <tag>`,
   `ARCHIVE <url> HASH <sha>`, `VERSION_MIN`, `PROBE <code or cmake function>`, `PLATFORMS`. Existing
   `FIND`/`BUILD` callbacks remain for libraries that need them.
2. **Three sources** in `dep_resolve()`: system (existing), **vendored** (`third_party/<name>` has
   content: skip the clone, build from there), **fetched** (clone or archive into `<build>/_deps`, never
   `third_party`). `<NAME>_SOURCE` reports which.
3. **Builders** as reusable functions instead of per-library scripts: `cmake` (`add_subdirectory` or
   `ExternalProject`, static+PIC, cache-forced options per the CMP0077 rule, dual PIC/non-PIC),
   `autotools` (make program lookup, `LIBS=`), `meson`, `sources` (direct `add_library`), `header-only`.
   The lessons already recorded in the skill (SKILL.md section 22) become the defaults of these.
4. **Offline and cache**: `DEPS_CACHE_DIR`, `DEPS_OFFLINE`.
5. **Result contract** of 2.2, with source **and** build include dirs.
6. Migrate the remaining qjs-modules `use_<dep>` macros to `dep_declare()`, one library at a time
   (zlib and openssl are done); then qjs-sound's `Find*/Build*` pairs and `VendoredLibrary.cmake`
   (the nine libraries of qjs-sound become nine declarations), then qjs-lws, qjs-ffi, qjs-glfw.
7. `Deps.cmake` and a `deps/` directory of declarations become canonical files in the skill, synced like
   the others; `MANIFEST` scope changes from "qjs-modules" to "all".

### Step 3: singleton dependencies

1. Move GLFW, gl3w, GLEW, OpenGL into one declaration each, in a file that qjs-glfw, qjs-imgui and
   qjs-nanovg all `include()` (canonical, synced). Delete the three `FindGLFW`, two `BuildGLFW`, two
   `BuildGL3W`.
2. libffi (qjs-ffi and anything that links it), zlib, OpenSSL (lws, modules) the same.
3. Publish the **source and build** include dirs and the build-tree library in the result; consumers
   use `dep_include_dirs`/`dep_libraries` and never find GLFW themselves.
4. Test: configure qjs-glfw, qjs-imgui and qjs-nanovg in one tree with `BUILD_GLFW=ON` and check that
   `<build>/_deps` has one GLFW build and all three targets reference it.

### Step 4: the coordinator

1. Replace `add_quickjs_modules_subdirs(...)` by discovery of `qjs-*/` directories with a
   `CMakeLists.txt`, plus per-module metadata (default profile, needs GUI, needs network).
2. Target detection once: `QJS_TARGET_GUI` (X11/Wayland/Win32/Cocoa + OpenGL found in the target
   sysroot, and not musl), `QJS_TARGET_ARCH`, `QJS_TARGET_LIBC`, `QJS_TARGET_PLATFORM` (pi, termux,
   desktop). `MODULE_<X>` defaults derive from these; user values win.
3. Profiles (`QJS_PROFILE`), applied before modules are added.
4. Pre-resolve the union of all enabled modules' dependencies (singletons first), print one
   `dep_summary`, then `add_subdirectory()` the modules.
5. Rename or scope the two `MODULE_` levels (1.3).

### Step 5: the three installation ways

1. Way 1: document and test (CI job `engine-first`); fix whatever each project needs to build
   against an install only.
2. Way 2: the coordinator build is the in-tree build; CI job `in-tree`.
3. Way 3: implement the chosen cycle-free design (2.5 item 3) in `BuildQuickJS.cmake` and the
   qjs-modules entry point; CI job `modules-first`.

### Step 6: CI for real

1. Turn the Step 0 skeleton into the full matrix of 2.6; the jobs that must pass gate merges, the
   others (Termux, Pi OS, MSYS2) report.
2. Add the sysroot bootstrap scripts to the repo (`ci/bootstrap-<debian|ubuntu|alpine|termux|msys2>.sh`)
   so a user can reproduce a CI row locally with one command.
3. Replace the unused `Dockerfile` by the Alpine row's package list (one source of truth).

## 4. Running the CI locally, with cross compilation for aarch64

Goal: every CI row can be run on the maintainer's machine with one command, the same script GitHub
runs; the slow targets (Raspberry Pi 4, Termux) are built by a cross compiler on the host, and only
tested on the device when wanted.

### 4.1 What this machine has (checked 2026-11-15)

- 8 cores, 31 GB RAM. `/` has **31 GB free (86% used)**, but `/mnt/data` has about 620 GB free and is already the
  docker data root: `CI_CACHE` should live there (4.6).
- Present: `docker`, `qemu-aarch64` and `qemu-i386` with binfmt registered (qemu-user runs foreign
  binaries transparently), `bwrap`, `musl-gcc`, `clang`, `ninja`, `ccache`, `cmake`.
- Cross compiler: **clang 22.1.8 (and clang-18) lists the aarch64 target and `lld` is installed**, so no
  extra compiler package is needed; docker 29.1.3 works for the user; qemu-aarch64 is 8.2.2.
- Not present: an aarch64 cross gcc or sysroot, `debootstrap`, `podman`, a current Android NDK (only
  `/opt/android-ndk-r10e`, far too old; `/opt/android-cmake` is a stub toolchain file).
- Devices for confirmation: the sites `raspi4` (Raspberry Pi 4, **Debian 11 bullseye**, glibc 2.31, cmake 3.18.4,
  gcc 10.2, 4 cpus, 1.8 GB RAM, 12 GB free, ssh without password) and `termux` (phone) in the remote-targets
  skill's `sites.yaml`.

### 4.2 Principle: the workflow is a thin wrapper

One script per row, `ci/run-row.sh <row>`, does everything (create or reuse the sysroot or image, clone,
configure, build, test, install, check). The GitHub workflow only calls it, so a local run and a hosted
run are the same code and no tool like `act` is needed. Every row starts from a pristine state:

- **Source**: `git clone --no-local` of the committed HEAD of the quickjs repo into a temp dir (the
  headline recipe of 2.0 from a credential-free clone; submodule fetches go through the download cache
  or a local mirror with `url.<local>.insteadOf`). `--dirty` mode instead rsyncs the working tree
  (uncommitted work, like `rt-sync.sh run`) for development; only the clone mode counts as CI.
- **Build tree**: `$CI_WORK/<row>/build`, deleted after a pass, kept after a failure.
- **Inputs that persist** (never written by a build, rebuilt by script when their recipe changes):
  sysroots, container images, the NDK, `DEPS_CACHE_DIR`, `ccache`.

### 4.3 Rows and how each runs

| Row | How it is built | How it is tested |
|---|---|---|
| `debian-x86_64` (bookworm), `ubuntu-x86_64` (24.04) | docker container `debian:bookworm`, `ubuntu:24.04`; the row installs only its documented package list, then the three commands | inside the container |
| `alpine-x86_64` (musl) | docker `alpine:3.24` (the `Dockerfile` becomes this row); GUI modules off by default (target detection, 2.4) | inside the container |
| `debian-i686`, `alpine-i686` | docker `i386/debian`, `i386/alpine`: 32-bit userland runs natively on an x86_64 kernel, so no emulation and no cross compiler | inside the container |
| `pi4-aarch64` (glibc) | **cross**: clang (or `gcc-aarch64-linux-gnu`) on the host, `--target=aarch64-linux-gnu`, `-fuse-ld=lld`, against a Debian 11 bullseye arm64 sysroot (the user's Pi runs bullseye, glibc 2.31) | `qemu-aarch64 -L <sysroot>` through `CMAKE_CROSSCOMPILING_EMULATOR`, plus the real Pi on request |
| `alpine-aarch64` (musl) | **cross** against an Alpine arm64 sysroot (`arm64v8/alpine` exported with the `-dev` list) | qemu-user |
| `termux-aarch64` | package list includes `openjpeg-tools` (the `openjpeg` CMake config needs it, 1.8); **cross** with a current Android NDK clang (`aarch64-linux-android24-clang`) against a Termux prefix sysroot, rpath `/data/data/com.termux/files/usr/lib` | the phone over ssh (`rt-sync.sh`); locally only the `termux-docker` arm64 image under qemu if it works (*unverified*) |
| `wasi`, `emscripten` | existing toolchain files | wasmtime / node |

qemu-user cannot run Android (bionic) binaries without the Android linker, so Termux is the one row whose
tests need the phone or the `termux-docker` image; its build is still fully local and gating.

### 4.4 The aarch64 cross toolchain

- **Toolchain files** `cmake/toolchains/<triple>.cmake`, parameterised by `-DQJS_SYSROOT=<dir>`:
  `CMAKE_SYSTEM_NAME Linux`, `CMAKE_SYSTEM_PROCESSOR aarch64`, `CMAKE_C_COMPILER_TARGET`,
  `CMAKE_SYSROOT`, `CMAKE_FIND_ROOT_PATH_MODE_{PROGRAM NEVER, LIBRARY/INCLUDE/PACKAGE ONLY}`,
  `CMAKE_CROSSCOMPILING_EMULATOR qemu-aarch64;-L;<sysroot>`. `Deps.cmake`'s `toolchain_divert()` and
  pkgcfg path map already point pkg-config at the sysroot; for a Debian-style sysroot
  `PKG_CONFIG_LIBDIR=<sysroot>/usr/lib/aarch64-linux-gnu/pkgconfig:<sysroot>/usr/lib/pkgconfig`, and for
  Termux the map rewrites `/data/data/com.termux/files/usr` to the sysroot's copy.
- **Host tools are built natively first.** `qjsc` (and any generator the build runs) must execute on the
  host. The cross configure builds them in a nested native configure (`ExternalProject`, host compiler,
  no sysroot) into `<build>/host-tools` and the main build calls those; `-DQJS_HOST_TOOLS=<dir>` skips
  that for a prebuilt set. This is the same need `BuildQuickJS.cmake` has today ("cross-compiling needs a
  host `qjsc` supplied"), solved once, in the engine's build, so the one-clone recipe works for a cross
  target too (2.0: cross adds only the toolchain file and the sysroot).
- **Sysroots are made by script, not by hand**, `ci/mk-sysroot.sh <row>`, from the row's package list
  `ci/rows/<row>.pkgs` (the same list the native container installs, so the documentation of
  prerequisites is one file per row):
  - Raspberry Pi OS / Debian arm64: `docker run --platform linux/arm64 arm64v8/debian:bullseye`
    (qemu-user does the work), `apt install` the list, `docker export` or `docker cp /usr /lib /etc` into
    `$CI_CACHE/sysroots/pi4-aarch64`. Slow once, then reused. Alternative without emulation:
    `debootstrap --foreign` + `qemu-debootstrap`, or rsync of `/usr /lib /etc/ld.so.conf*` from the real
    Pi (the site `pi-lab`), which is the ground truth for the libc and library versions.
  - Alpine arm64: the same with `arm64v8/alpine` and `apk add` of the list.
  - Termux: no emulation needed: read the Termux repository index (`Packages` for `aarch64`), resolve
    the dependencies of the listed `-dev` packages and extract the `.deb`s into
    `$CI_CACHE/sysroots/termux-aarch64/data/data/com.termux/files/usr`. Fallback: copy `$PREFIX/include`
    and `$PREFIX/lib` from the phone over the existing sshfs mount (`<mnt>/usr`).
  - The NDK: download a current release (r27 or newer, the pinned URL and hash in `ci/versions`) into
    `$CI_CACHE/ndk`, about 1.5 GB unpacked, only the `toolchains/llvm/prebuilt/linux-x86_64` part is
    kept; the Termux row uses its clang and its `sysroot` for bionic headers, and the Termux prefix
    for everything else.
- **Mind the libc**: link the Pi row against the same Debian release the Pi runs (**bullseye, glibc 2.31**,
  probed 2026-11-15; a bookworm sysroot would give binaries needing glibc 2.36), otherwise a binary may need a newer glibc than the Pi has; the `ldd`/`readelf -V` check of 2.6
  (max GLIBC symbol version against the row's declared minimum) is part of the row.
- **GUI libraries**: the Pi sysroot list includes the X11 and OpenGL `-dev` packages, so the cross build
  exercises the GUI modules the Pi can have; the Termux and musl lists do not, and target detection (2.4)
  turns those modules off, which the row asserts.

### 4.5 One command, many rows

```
ci/run-row.sh debian-x86_64                 # one row
ci/run-row.sh pi4-aarch64 --dirty           # same, from the working tree
ci/run-all.sh                               # every row that can run here, one after the other
ci/device-test.sh pi4-aarch64 | termux-aarch64   # push the staged install to the device, run the smoke tests
```

- Rows run **one at a time** with `-j$(nproc)`; qemu-user tests run with a timeout and a limited
  concurrency (the 8 cores are the budget, not parallel rows).
- The row exits non-zero on any failure and leaves `$CI_WORK/<row>/{build,logs,deps-summary.txt}`.
- `ci/run-all.sh --changed` runs only the rows a diff can affect (cmake files: all; one module's sources:
  one row of each libc) for the edit loop; the full set is for before a push.
- `device-test.sh` uses the site data of the remote-targets skill (alias `pi`, `termux`), copies the
  `cmake --install` staging dir, runs the per-module smoke tests of 2.8 item 5 there, and reports; it
  is never part of the gating set, and asks before touching the phone (sshd start, wake lock).

### 4.6 Disk, time and cache budget

| Item | Size (estimate) | Policy |
|---|---|---|
| docker images (debian, ubuntu, alpine, i386 x2, arm64v8 x2) | 3 to 4 GB | pinned tags; `docker image prune` of unpinned |
| sysroots (pi4, alpine-aarch64, termux) | 1.5 to 3 GB | rebuilt only when the row's `.pkgs` or the pinned release changes |
| NDK (toolchain part) | 1.5 GB | pinned |
| `ccache` | 5 GB cap | `CCACHE_DIR=$CI_CACHE/ccache`, per-row `CCACHE_BASEDIR` so paths do not defeat it |
| `DEPS_CACHE_DIR` (downloads, git mirrors) | 2 to 3 GB | content-addressed by hash |
| build trees | 1 to 3 GB each | deleted after a pass, one at a time |

About 15 to 20 GB at peak; the machine has 31 GB free, so the cache lives on a path that can move to
another disk (`CI_CACHE`, default `~/ci-cache`), and `ci/gc.sh` prunes to the caps. First runs are slow (sysroot
creation, OpenSSL and friends); later runs are ccache hits plus a cache of downloads. Rough order of
magnitude for a full cross row once warm is minutes, not the hours of a native Pi build (*unverified*).

### 4.7 Implementation steps for the local CI

1. **Inventory the host**: done 2026-11-15 (4.1), clang with lld is the Pi cross compiler. Nothing to install
   for the native rows beyond docker images.
2. **Native rows first**: `ci/run-row.sh` with `debian-x86_64`, `alpine-x86_64`, `*-i686`, running the
   2.0 recipe in a container from a credential-free clone. This is Step 0.0 of the plan and is runnable
   before any cmake change; it records what fails.
3. **Host-tools split** in the engine build (4.4): needed before any cross row.
4. **Pi4 cross row**: toolchain file, sysroot script, qemu test, then compare with the real Pi once.
5. **Alpine aarch64 cross row** (reuses 4: same toolchain file, other sysroot).
6. **Termux row**: NDK fetch, Termux sysroot from the repository index, build; then device test; try
   `termux-docker` under qemu for a local test.
7. **`run-all.sh`, `gc.sh`, `--changed`**, and the GitHub workflow that calls the same scripts.
8. Every step ends with its row green and the log kept; failures that are the build's fault (not the
   row's) become tasks in the plan of section 3.

## Open questions (waiting for the maintainer)

These decide details of the plan; none is assumed.

1. **Where this document and the CI live**: this file is in `quickjs/docs/` (the fork has `doc/` for the
   texinfo manual, no `docs/`). Is `quickjs/docs/` right, or should it sit in `qjs-modules/docs`?
2. **Way 3 direction**: is "qjs-modules is the top-level coordinator and quickjs never builds
   `qjs-modules`" acceptable to the fork's users who build quickjs alone with `MODULE_MODULES=ON`, or must
   that keep working as is?
3. **Vendored vs fetched default** (answered in 2.0: the configure populates the submodules it needs, by
   `git submodule update --init --depth 1` inside a checkout and by an archive of the pinned commit
   without git). Still open: may the configure write into the checkout's `third_party/` (a submodule
   update does) or must it always fetch into the build directory, and where does the manifest of
   commits and archive hashes live?
4. **Pinning**: tag or commit per library, kept where (in the declaration, in a lock file)?
5. **Which libraries are "must be buildable from source" on every row** (for the no-`-dev` second pass)
   and which may stay system-only (OpenGL, X11, ALSA, libcamera)?
6. **GUI default on Pi and Termux**: Pi OS desktop has X11, Termux does not by default; should GUI be ON on
   the Pi, OFF on Termux?
7. **Runner availability**: GitHub-hosted runners (x86_64 only, qemu-user for the rest, slow) or
   self-hosted aarch64? Decides the aarch64 rows.
8. **Test scope in CI**: the existing `DO_TESTS` suites only, or also a smoke run of each module
   (`import` + one call) per row?
9. **Renames**: may the option names be changed (e.g. `BUILD_SHARED` vs the older `BUILD_SHARED_MODULES`
   still found in some projects, `MODULE_` scoping), accepting that cached values of old names stop
   working?
10. **qjs-opencv**: in or out of the default CI matrix (OpenCV is large; `Debug` is its default build
    type)?
11. **Local CI shape (section 4)**: resolved: clang 22 with lld is the Pi cross compiler (nothing to install), the Pi
    runs Debian 11 bullseye so its sysroot comes from `arm64v8/debian:bullseye`, and `CI_CACHE` goes on
    `/mnt/data` (620 GB free). Still open: may the CI run natively on the Pi for a final check despite its
    1.8 GB RAM and the ADS-B services it runs (they must not be disturbed)?
12. **Termux testing**: is the phone available for device tests as a manual step only, and is it fine to
    try the `termux-docker` image under qemu-user for an automatic local test?
