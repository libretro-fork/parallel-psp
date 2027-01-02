> This repository now builds only the libretro runtime. Headless, command-line and WebSocket tooling described in older guidance below has been removed. Use `PPSSPPUnitTest all` for development checks and a libretro frontend for game fixtures.

# PPSSPP Agent instructions

These rules apply to this repository by default.

## Detailed guides

The rules below are the short version. These docs hold the detail, look them up when the task calls
for it:

| Doc | When you need it |
|---|---|
| [docs/building.md](docs/building.md) | Build commands for the libretro core and the headless tools, unit tests, pspautotests |
| [docs/HLEModules.md](docs/HLEModules.md) | Adding an HLE module or function, and the seven build files a new source file goes in |
| [docs/translations.md](docs/translations.md) | Translating UI strings with Tools/langtool |
| [docs/pspautotests.md](docs/pspautotests.md) | Workflow for improving PPSSPP using pspautotests |
| [docs/pspautotests-hardware.md](docs/pspautotests-hardware.md) | Writing a new pspautotest, and running it on a real PSP over PSPLink to record its `.expected` |
| [docs/frametest.md](docs/frametest.md) | Framedump rendering tests, and replaying a dump on a real PSP |
| [docs/sceGe.md](docs/sceGe.md) | How the firmware queues display lists, what SIGNAL and FINISH interrupts do and in which order, and how `ProcessDLQueue()` keeps that order |
| [docs/sceAudio.md](docs/sceAudio.md) | How the audio output calls block, how deep they buffer, and what each error means |
| [docs/reverse-engineering.md](docs/reverse-engineering.md) | Disassembling a firmware PRX with `--re-module`, to find out what the hardware actually does |
| [docs/command-line.md](docs/command-line.md) | Adding a command-line option - the `g_autoParams` table, per-mode options, `ApplyToConfig()` |
| [docs/patching-files.md](docs/patching-files.md) | Editing files from a script without wrecking the diff: line endings, and heredoc backslash escaping |
| [docs/VSHBootInvestigation.md](docs/VSHBootInvestigation.md) | Booting the PSP's Visual Shell with `--vsh` against a real firmware dump |
| [docs/PsarFileFormat.md](docs/PsarFileFormat.md) | The PSAR archive inside a firmware updater - the format `Core/Util/Updater.c` walks |
| [docs/pkg_notes.md](docs/pkg_notes.md) | The NPDRM `.pkg` format PSP game updates ship in, and how PPSSPP installs them |
| [docs/kernel-hle-review.md](docs/kernel-hle-review.md) | Findings from a review pass over `Core/HLE/sceKernel*.cpp`, and what was verified clean |
| [docs/d3d9.md](docs/d3d9.md) | The Direct3D 9 renderer: its shaders, which are written as bytecode for shader models 2 and 3, and what a model 2 device goes without |
| [docs/deko3d.md](docs/deko3d.md) | The deko3d renderer of the Switch and the Switch 2: its parts, its shader banks, its checks, what it lacks |
| [docs/metal-backend.md](docs/metal-backend.md) | What a native Metal backend would take, and why programmable blending is the reason to want one |

## General instructions

1. Keep style changes minimal unless requested. Follow existing code patterns and conventions.
2. Keep cross-platform parity in mind when changing shared code. See below for more multiplatform tips
3. **Commit freely, push only when asked.** Once a change is done and tested, commit it on its
   branch without waiting to be told. Never `git push` (to any remote) without the user's explicit
   approval.
4. **Don't write code on `master`.** When asked to make a code change while on `master`, create an
   appropriately named branch first (`git checkout -b some-descriptive-name`) and do the work there.
   If you're already on a topic branch, just keep working on it.
5. **Never assume a file's line endings - preserve whatever is on disk.** Which ending a file has
   depends on where it was checked out: on Windows everything is auto-checked-out as CRLF, while a
   Linux checkout leaves files as they are stored, so the same file (`libretro/Makefile.common`, this
   file, much of the source) is CRLF in one working copy and LF in another. Don't hardcode either, and don't "fix" a file's endings to match
   what a doc claims. If you patch one with a script, read *and* write with `newline=''`, which keeps
   whatever was there; reading with Python's default universal-newline translation and writing with
   `newline=''` silently converts the whole file, turning a two-line addition into a 5000-line diff.
   Check `git diff --stat` before committing - a whole-file rewrite is obvious there and invisible in
   the editor. Prefer the Edit tool, which does exact string replacement and can't do this.

   **Don't verify this with `grep -c $'\r$'`** - Git Bash's grep normalises line endings, so it counts
   a bare-LF line as having a CR and reports any file as clean. The opposite mistake to a whole-file
   rewrite is inserting a handful of LF lines into a CRLF file (a Python `"""..."""` block written with
   `newline=''` does exactly this), and that shows in `--stat` only as the lines you meant to add. Check
   the bytes instead, e.g. `python -c "d=open(F,'rb').read(); print(d.count(b'\r\n'), d.count(b'\n'))"`,
   and treat git's "LF will be replaced by CRLF the next time Git touches it" as the warning it is
   rather than autocrlf noise.
6. **Don't feed Python to `bash -c` via a heredoc when the code needs a literal backslash in its
   *output*.** Git Bash strips one level of escaping on the way in even with a quoted delimiter
   (`<<'PY'`), so `"\\n"` reaches Python as `"\n"` and writes a real newline into the file - no error,
   just a patch that quietly did nothing. Use the Edit tool, or write the script to a file and run it.
   Details and the other two failure shapes: [docs/patching-files.md](docs/patching-files.md).

7. **NEVER run more than one PSP hardware operation at a time.** There is one PSP. Every
   `gentest.py`, `pspsh` or other PSPLink call gets its own message, containing that one tool call
   and nothing else, and the next one starts only after the previous one has returned. Never put two
   of them in the same message as parallel tool calls, never background one and start another, and
   never loop over tests in one shell command. Re-recording a directory means one test, wait,
   the next test. Concurrent runs collide in PSPLink and `host0:`: they time out, their results are
   garbage, and the PSP wedges until someone resets it by hand. This has happened repeatedly; there
   is no case where it is acceptable.

## Core Safety Checks

1. For HLE, CPU, GPU, timing, threading, and memory changes, call out regression risks explicitly.
2. Consider savestate compatibility when changing serialized state.
3. **Never insert an entry into the middle of an `HLEFunction` array.** A savestate stores the
   syscall opcode, which encodes the entry's *index* in that array - so inserting anywhere but the
   end silently repoints every later entry, and old savestates start calling the wrong function.
   This applies to adding a *single* function to an *existing* module, which is when it is easiest
   to forget: put it last in the array even when alphabetical or NID order would put it elsewhere,
   and even when the array is otherwise tidily sorted. The same rule governs the order of
   `Register_*()` calls in `Core/HLE/HLETables.c` - new modules go at the very end.
4. **Changing a shader cache key means bumping `CACHE_VERSION`, in both the OpenGL and Vulkan
   caches** (`GPU/GLES/ShaderManagerGLES.c` and `GPU/Vulkan/PipelineManagerVulkan.c`). Their
   on-disk caches store raw key bits with nothing to tell an old layout from a new one. OpenGL
   stores `VShaderID`/`FShaderID`, and Vulkan stores those plus `VulkanPipelineKey` (the raster
   state key and the decoded vertex format ID). So adding, removing, moving or reinterpreting any
   of those bits needs the bump, or an old cache precompiles shaders for keys that now mean
   something else, including combinations the generators assert on. D3D11 doesn't store shader IDs
   on disk. Keys that only live in memory, like `SamplerCacheKey`, don't need a bump.
5. **"As on hardware" needs a hardware test behind it.** A commit message or comment that says the
   PSP does something names the pspautotests test that shows it, recorded before the change. And the
   test has to reach the code path the change is about: when the HLE code handles the same call
   differently by dialog type, mode or size, cover each of those. A dialog fix once claimed
   hardware behaviour that the test recorded an hour later contradicted, and the test ran a message
   dialog, which took a different branch from the savedata dialog that then hung Freak Out.
6. **No locks, no sleeps.** Code built into the core and the headless tools uses no mutexes,
   condition variables, spinlocks, semaphores, `std::atomic`, `std::thread` or `volatile` for
   synchronization, and never sleeps or polls on a timer. Use `retro_atomic.h`, and in
   `Common/Thread/`: `Workers.h` (thread pools and `parallel_range`) and `Parking.h` for blocking waits.
   What any thread pushes and one drains is an `mpsc_stack` (libretro-common). Prefer giving state a single owning thread and sending it messages.
   The PSP filesystem, sceIo and the utility dialogs belong to the emulation thread.
   Whatever lets a waiter go on (a count reaching zero, a notify) is the last thing a thread does
   with the object waited for: the waiter may free it at once. `libretro/test/tsan.sh` runs the
   core under ThreadSanitizer on all three renderers; a new report is fixed, not added to
   `tsan.supp`. What a worker thread is handed does not change while it may be working on it
   (the software renderer's states: the binner keeps its own notes beside them), and a worker
   reads nothing of the CPU or the timing: the emulation thread passes what it needs.
   `libretro/test/asan.sh` runs every pspautotests program with the core under ASan, UBSan and
   the leak checker, and demos on OpenGL and Vulkan. Arithmetic on what a game passes wraps as
   unsigned, never overflows as signed; what a load makes, an unload frees.
   Consoles in one room (the PSP's wireless LAN over a frontend's link bus,
   `libretro/libretro_link.c`): a frame is all the time there is. What a console sends in a
   frame goes out at that frame's end and is heard in the next, so no console waits for
   another. While others are in the air every `retro_run` is a frame, and nothing the link
   does may depend on the host's clock or threads. `Core/HLE/adhoc_link.c` has the ad hoc
   sockets and groups on it, where the relay and the ad hoc server are otherwise. A console's
   save state holds all of this (`Core/HLE/AdhocState.c`), so that a room goes on from its
   states as if nothing had happened: what the ad hoc libraries come to keep goes in there too.
   RetroArch gives the consoles of a session the same options and user name: their folders for
   saves tell them apart (`NameLinkedConsole`). A console sends 16 KB a frame at most, what
   RetroArch's run-ahead and rewind keep room for, and the rest waits for the next frames.
   A state is the console and nothing of the process it was saved in: no host clock (the calendar
   is the frontend's, `libretro/libretro_clock.c`), no byte that nobody set (a structure saved
   whole has its padding named), no count of saves. `libretro/test/states.sh` holds every
   pspautotests program to it. On a link bus the boot is over before the first run.
   `libretro/test/link.sh` runs consoles on RetroArch's own bus, with a PSP program of our own
   (`libretro/test/psp`, built by clang and lld), and `tsan.sh` and `asan.sh` run some of it.
   The messages are written down in RetroArch's `libretro-common/link/PROTOCOLS.md`
   (`psp-adhoc`): one that changes takes a new protocol id.
7. **Renderers: nothing compiled, allocated or copied twice on the draw path.** A pipeline state,
   shader or program whose need can be known earlier is made earlier: at device creation (the
   motion vector passes, thin3d's presets) or at load from the keys kept per game (the Vulkan and
   Direct3D 12 pipeline caches). A Direct3D 12 key met for the first time goes to the device
   core's workers; its draws are held in order and the frame is shown when they are drawn, so the
   draw path neither makes the state nor waits for it. On Vulkan a host frame whose end would wait
   for the compile thread stays open over the next runs (libretro's EmuFrame), up to 16 of them.
   On OpenGL the run leaves a frame whose programs the driver is still making for the next ones, as
   many (`KHR_parallel_shader_compile`, `glr_thread_frame()`).
   A run that would begin a frame only to wait for the queue (Direct3D 12: every command
   allocator still in use) returns instead and the frontend shows the last picture.
   Vertices, indices and texels are decoded or generated into the
   memory they are drawn from, not into a buffer and copied; storage is sized at start or load and
   reused, with none allocated during play. A texture the cache drops leaves its image behind for
   the next one that matches (`GPU/Common/TextureRecycler.h` on Vulkan and OpenGL, the device
   core's own holder on Direct3D 12), so a palette or texture that changes every frame makes no
   image. Direct3D 12 takes its shaders from the DXIL bank only
   (no HLSL, no compiler at run time), and its device core is C89. After touching a renderer run
   its host: `libretro/test/run.sh` covers OpenGL and Vulkan, `sh Tools/d3d12/check.sh` Direct3D 12,
   `sh Tools/deko3d/check.sh` deko3d (the Direct3D 12 renderer on a device core of its own),
   `sh libretro/test/lrd3d9test.sh` Direct3D 9 (its shaders are written as bytecode, with no
   compiler either: [docs/d3d9.md](docs/d3d9.md)).
   All draw the pictures of `Tools/MakeTestDumps.py`, whose pixels are known: a change to how some
   render state, texture function or light is drawn gets a cell there.
8. **The core reports through the log and carries on.** Nothing in it writes to stdout or stderr,
   ends the process, raises a trap or opens a dialog: no `printf`, `abort`, `exit`, `assert`,
   `Crash()` or `MessageBox`. A check that fails is an `ERROR_LOG` and a return the caller can
   live with. `_dbg_assert_` is the one exception, and compiles to nothing outside a debug build.
   `Tools/CheckNoTraps.py` scans for the calls and is run by `libretro/test/run.sh`, which also
   fails when the built core imports `abort`, `exit` or `printf`: the bundled libraries count.
9. **A running game takes nothing from the heap.** Storage is sized at start or load and reused.
   A list the emulated kernel pushes to every frame keeps its buffer (`array/rbuf.h`), scratch for a draw is kept between draws, and a log
   line is formatted on the stack. `libretro/test/run.sh` runs three demos with `LRTEST_ALLOCS`
   and fails on a single allocation in the second half of each; file I/O the game asks for is
   the exception. What a game makes and drops as it goes (kernel objects and their lists, movies) is
   from `Common/Data/Collections/Pool.h`, and decoders that are closed are kept for the next sound.
   Loading a state is part of a running game too (run-ahead does it every frame): it takes nothing
   from the heap, a host file that is open stays open, and the save dialog's list is read again only if
   something was written. `run.sh` counts that as well.
   A large read of a compressed disc is decompressed by the workers along with the emulation thread
   (`Core/FileSystems/BlockDevices.c`); only the thread that asks reads the file.
   What `sceIoRead` asks a disc for is read next to the emulation, into the game's memory, and waited
   for when the game is told of it (`Core/FileSystems/DiscReads.c`). Whatever else needs it there, or
   uses the disc, waits first: states, video memory (`__IoFinishReadsAt()`) and every other read.
10. **C89.** The core and its tests are the C89 that MSVC takes
   (`-std=c89 -pedantic`, declarations first, `/* */` comments). There is no C++, and builds need no compiler
   for it: `Tools/CheckSource.py`, run by `libretro/test/run.sh`, fails on a C++ file, on `__cplusplus`, and on C that isn't C89.
   What nothing calls is removed. A file
   keeps the copyright notice of the one it was. The C version gives what the C++ gave,
   is not slower, and allocates less: `libretro/test/leaftest.c` holds digests made with both,
   and `libretro/test/expected.sh` what the pspautotests programs print against what a PSP
   printed. `libretro/test/irtest.c` and
   `libretro/test/jittest.c` run random code in the IR and in the recompilers and compare with the
   interpreter: what a recompiler can't do exactly like it goes to it (`DISABLE`).
   `libretro/test/vertextest.c` does that with the compiled vertex decoders, and `libretro/test/armemittest.c`
   and `libretro/test/nativeemittest.c` have what GNU as makes of the instructions that the emitters for ARM,
   RISC-V and LoongArch write. RISC-V and LoongArch share their recompiler (`Core/MIPS/IR/IRNative*.c`,
   `GPU/Common/VertexDecoderNative.c`), written in RISC-V's instructions, which `Common/NativeEmitter.h`
   makes LoongArch's: only what differs is in the folder of the CPU. `libretro/test/kerneltest.c` runs kernel modules against threads, a clock and
   interrupts of its own, for what no PSP program gets into, and
   `libretro/test/fstest.c` the devices of the PSP on directories of the host, `libretro/test/iotest.c` sceIo
   on those, and `libretro/test/nettest.c` sceNetInet and sceHttp against sockets of the host. What blocks on a
   network makes the guest's thread wait (`Core/HLE/NetWaits.h`), never the emulator. A system call module in C includes `Core/HLE/HLEC.h`: the guest's memory
   (`Core/MemMapC.h`), the log (`LOG_HLE`), save states (`state_section`), the
   `hleLog*` macros and `HLE_WRAPn`, which take the arguments out of the guest's registers. What
   has a SceUID starts with a `KernelObject` (`Core/HLE/KernelObject.h`), and the threads that
   wait on it are in a `wait_list_t` (`Core/HLE/KernelWait.h`). A call back into the game is a
   `hleEnqueueCall` (`Core/HLE/HLECalls.h`), with what is to be done after it as a few `u32`.
11. **No clocks.** Nothing asks the host what time it is: ages and budgets count frames or bytes,
   the console's calendar is the frontend's, and statistics count things rather than time them.
   `Common/HostClock.h` is for sockets on a real network only; `Tools/CheckSource.py` has the list
   of who may.

## Build and validation

- The libretro core: `make -C libretro -j32` (see `libretro/Makefile` for `platform=`), or
  `./b.sh --libretro`.
- The headless tools: `./b.sh --headless --unittest PPSSPPHeadless PPSSPPUnitTest`; after that,
  `cd build ; make -j32; cd ..`.
- **A stale binary lies consistently.** The libretro Makefile tracks C/C++ header dependencies.
  Build clean when changing toolchains/flags, or when migrating old objects without dependency
  sidecars; when bisecting a behavioural change, confirm the binary actually changed.
- **If a savestate fails to load, first suspect the branch, not the loader.** Either your branch is
  behind the build that made the state (rebase it on `origin/master` and rebuild), or the state was
  made on a branch that hasn't been merged yet. Only once you've ruled out both is it a savestate
  compatibility bug.

## Testing

After a chunk of work (not after every edit), run both suites:

- Unit tests: configure with `-DUNITTEST=ON` and run `build/PPSSPPUnitTest all`. Tests are listed in
  `tests` in `unittest/UnitTest.c`; pass names instead of `all` to run a subset.
- pspautotests (HLE coverage) - run them **exactly the way CI does**:

```bash
python test.py -g --graphics=software
```

  **The `-g` matters**: without it you also get `tests_next`, the expected-to-fail to-do list, and
  around a hundred failures that mean nothing is wrong. The only meaningful result is `0 tests failed`.
  (The debug-CRT "Detected memory leaks!" dump after the summary line is normal, not a failure.)

When the thing under test is a commercial game rather than a suite, headless needs `--log` before it prints
anything (to stderr), and defaults its memory stick to `<exe dir>/memstick` rather than the app's - so the
firmware you installed in the app isn't there. Pass `--memstick=<the app's memstick>` for any run that is
meant to exercise a real firmware module. Without it, a library whose HLE the config has disabled has
nothing left to resolve against, and the game does not fall back to our HLE - it gets unresolved imports and
dies. The tell is a single line early on, `sceMpeg HLE is disabled, but flash0:/kd/mpeg.prx isn't in the
firmware and the game didn't bring its own`, followed by a run that logs happily for its whole timeout with
zero `sceDisplaySetFramebuf` calls and a handful of cached textures. Count flips before concluding anything
about a game's behaviour. A run configured
differently from what you asked for, or one that never reached the code, produces the same all-zero counts as
a clean one, so assert the exit code and a positive "we got here" counter before believing any error count.

Unresolved-import errors early in a game run, for `scePsmfPlayer` in particular, are expected and not a
problem: many games ship libpsmfplayer (and similar libraries) on the disc, and the imports resolve when the
game loads the module. Don't change the setup (dropping `--memstick`, turning HLE back on) to make them go
away; a run should be as close to a real one as possible, with firmware modules running as LLE.

Keep game runs short and fast, so nobody has to watch them: always pass `--timeout-wall=30` (alongside any
`--timeout-emulated`) unless there's a real reason for longer, use `--graphics=vulkan` rather than
`--graphics=software` (if Vulkan doesn't work in headless, fix that), prefer a Release build, and leave out
debug-level `--log` unless you need it. Each of those can cost an order of magnitude: Outrun loading a state
took minutes with a Debug build, software rendering and a 300MB log, and about a second without them. To
check that a game renders, `--screenshot-save=FILE.png` beats grepping the log. (pspautotests through
`test.py` are different: they have their own per-test timeouts and use `--graphics=software` like CI.)

New unit tests are added to `tests` in `unittest/UnitTest.c`; large ones go in their own file in `unittest/`, listed in
`CMakeLists.txt`.

## Multiplatform considerations

The libretro core is the frontend; the headless tools are the test and debugging hosts. The core
builds for many platforms through `libretro/Makefile` and `libretro/Makefile.common`, so compile for
more than the one you're on, and let CI handle the rest.

System_-prefixed wrapper functions implement a platform wrapper for some functionality, and are
implemented in `libretro/libretro.c` and `unittest/UnitTest.c`. If we change one, we need to change both.

## Reverse-engineering the firmware

When a question about hardware behaviour can't be settled from the docs or from JPCSP - what a field in
a codec context means, what a library returns when a buffer runs dry - read the firmware.
`PPSSPPHeadless --re-module flash0:/kd/libmp3.prx --re-out DIR` loads one PRX standalone and writes an
annotated disassembly, the export/import tables with NIDs resolved, and a call graph. It needs a
firmware dump (`--memstick` pointing at one; `--unpack-updater` can produce one).

Two things to know before trusting what you read there:

- **Don't infer a function's arity from the registers it reads.** MIPS code routinely leaves an
  argument untouched for a callee to pick up, so a function that reads only `a0` may well take
  three. The per-function register evidence block flags this as `FORWARDED`; follow the callees.
- **Record how you know.** A comment saying which module and function a fact came from is worth
  more than the fact alone, since the next person can re-derive it. Behavioural findings belong
  in the tree; bulk transcriptions of Sony's code do not.

## Command-line parsing

All command-line parsing for both the main app and headless builds belongs in `Core/CmdLine.cpp` /
`Core/CmdLine.h` (`CommandLineOptions`), not in `headless/Headless.cpp`. Don't re-parse `argv` manually in those files - add
a field to `CommandLineOptions`, and push it into `g_Config` from `ApplyToConfig()` so every platform
gets it for free. How to declare one: [docs/command-line.md](docs/command-line.md).

## File formats, codecs, and other format handlers

Before implementing any file format handler, decompressor, codec, or similar from scratch, search the
codebase first - PPSSPP already has implementations of many formats (CSO, LZRC, zlib-based loaders, ISO
handlers, PBP, SevenZip, etc.), possibly in several places. Reuse or extend an existing one instead of
writing a new one (e.g. there is an LZRC decompressor in Core/FileSystems/tlzrc.c).

## Framedump rendering tests (frametests)

`frametests.py` replays GE frame dumps (`.ppdmp`) through PPSSPPHeadless and compares the output against
reference images, with a JSON config per test set. Consider running these when changing rendering code.

Note: `headless/Compare.cpp` reads back framebuffers top-down; the flip to bottom-up is only applied when
writing BMPs (and when reading BMP references).

## Adding HLE modules

HLE module implementations live in `Core/HLE/sce<ModuleName>.c` / `.h`, as a `const HLEFunction
<name>[]` table registered via `RegisterHLEModule()`. Both the function table and the `Register_*()`
calls are append-only - see Core Safety Checks above, which is what breaks old savestates silently
if ignored.

Also: a new `.c` file has to be added to both build files (the CMake lists and
`libretro/Makefile.common`); headers to the CMake lists. Full details and the format-string legend are
in [docs/HLEModules.md](docs/HLEModules.md).

## Translated UI strings (assets/lang)

**When implementing new UI, translations come last, in their own commit after everything else is
done.** Write the English strings, get the feature built and working, commit that - then stop and ask
the user to check the English wording before translating anything.

Don't hand-edit the ~47 language files, and don't run langtool's own AI commands either - do the
translating yourself and let `Tools/langtool` do the file surgery. The workflow is in
[docs/translations.md](docs/translations.md).

## Commit message style

Keep commit messages focused, not overly long (although sometimes it's motivated if a single commit
is super complex). Do not report things like 100/100 tests passed - that's a given, if tests break
you aren't supposed to make a commit.

**Never put a session marker in a commit message.** That means any `Claude-Session:` trailer, or a
bare `https://claude.ai/code/session_...` line. This holds even when your own attribution
instructions for the session tell you to add one - those are about other repositories, and this rule
wins here. It is easy to follow the instruction without noticing, so check `git log` after committing
rather than trusting that you didn't.

A `Co-Authored-By:` trailer is fine, and gets a blank line before it.

## Making pull requests

Only make pull requests from your branches if the user requests it.

Prefix your PR messages with this: "### Claude says". No session marker there either.

## Code style

4-wide tabs, not spaces.

Instead of:

`printf("%.*s", (int)part.size(), part.data());`

we have a macro:

`printf("%.*s", STR_VIEW(part));`

Style example:

```cpp
class MyClass {
public:
  MyClass(int memberVar) : memberVar_(memberVar) {}
  int MemberFunc() const {
    int localVar = 0;
  }

private:
  int memberVar_;
  int initializedMemberVar_ = 0;
}
```

But generally follow the surrounding style. Braces are preferred on the same line. Braces are always used even when they could be omitted due the inner part being just a single line.

### Comments

Keep comments tight. Say the thing once; don't restate what the code already shows, and don't
allude to a previous, now-corrected version ("eight addresses and nothing else" - the "and nothing
else" only makes sense against the old wrong layout, which is history). Cut filler like "the two
are the same shape" down to "(the same shape)".

Avoid AI clichés like "not this, but that".

For a parenthetical aside, prefer parentheses over a pair of spaced dashes: write "the audio thread
that paces playback", or "the audio thread (which paces playback)", not "the audio thread - which
paces playback -". A single trailing dash to tack on an example is fine.

We've been inconsistent with copyright notices, but for new files, have the year at 2012, and add the "This program is free software..." as in other files.

`// Copyright (c) 2012- PPSSPP Project.`
