# macOS port work

Status: boots. Native Apple Silicon, the existing Vulkan renderer through MoltenVK,
game version 1.0.1. On 2026-11-28 a 90-second run on an M6 Mac mini reached the
game's start screen ("ZL + ZR"), rendered correctly: 5,377 frames at a mean of
58-60 fps with the 60 fps patch, 12 million NVN calls, none unimplemented, and
no reported shader failures. The new-game sequence plays to the motorway chase.

Build and run (Apple clang from the Xcode tools; Homebrew: ninja, sdl3, vulkan-loader,
molten-vk, opus, libvpx, zstd; the shader translator as below):

```sh
.venv/bin/python tools/build_game.py            # build/v101/astralchain
cd build/v101 && ./astralchain --seconds 90 --shot ../shot.png
```

The new-game sequence (title, opening movie skipped, character creation, the
motorway) runs by itself on an empty profile:

```sh
.venv/bin/python tools/run_game.py build/v101 --fresh --script tools/input/new_game.txt \
    --seconds 90 --tag new-game --shot build/new-game.png
```

At commit `7aceb91`, a fresh-profile repeat on the M6 with existing shader caches,
1920×1080 and the local 30 fps setting produced 2,701 presents in 91 seconds of
wall time. The final screenshot shows the rider on the motorway. The final
30.1 seconds averaged 30.0 fps with a 29.0 fps 1% low and zero frames over 50 ms.
The first minute had four frames over 50 ms, with the longest at 161 ms.
`--shot` disables asynchronous pipeline builds for the capture. Omit it to measure
the normal rendering path. `--fresh` clears the run's profile while the build's
`astralchain.ini` and renderer caches still apply.

With normal asynchronous pipeline builds, the same new-game script produced
these results at 1920×1080. Each run had a separate profile and exclusive use
of the benchmark runner.

| Frame limit | Measured interval | Mean fps | 1% low | Frames over 100 ms |
|---|---|---:|---:|---:|
| 30 fps | Second minute of a 120-second run | 29.9 | 29.2 | 1 |
| 60 fps | Last 30 seconds of a 90-second run | 59.4 | 57.1 | 1 |
| 60 fps, populated caches | Last 30 seconds on repeat | 60.0 | 57.1 | 0 |

Use `--quiet --env AC_FPS=60 --env AC_TRACE=perf` with the runner to repeat the
60 fps measurement. The first 60 fps pass hit a 336 ms frame around game time
85 s, with 174 ms in pipeline builds. Its trace counted 763 draws skipped while
pipelines were pending across the run, even though the boot summary printed zero
skipped draws. The repeat prewarmed 131 pipeline records, recorded zero pending
pipeline skips and spent 8.5 ms per frame on the GPU in the final interval.

The 120-second run committed `SlotData_0.dat` and `GameData.dat`. A new
process loaded a copy of that profile using `tools/input/load_save.txt` and
played the opening cinematic. Resuming an on-foot checkpoint and the 30-minute
combat session in checkpoint 5 remain unverified.

`tools/build_game.py` fetches VMA and AMD's FidelityFX files from GitHub on first
use. Where IPv6 to GitHub stalls, Python waits a long time on each address; fetch
over IPv4 (for example `curl -4`) or resolve IPv4 only for that run.

## Public launcher disk image

Open **Astral Chain Launcher.dmg**, copy **Astral Chain Launcher.app** to Applications,
and open it. First launch asks for your base NSP or XCI (1.0.0), update NSP (1.0.1),
console keys file, and a destination with 30 GiB free. The launcher verifies and
extracts your files, compiles the game and prepares shaders locally. Later launches
open the installed game. Installation progress and errors are in
`Astral Chain Local/setup.log` at the selected destination.

The image bundles the setup tools, the port's sources and the libraries the game
links. It contains no game code or data; `tools/make_release_macos.py` refuses to
finish if `tools/check_content.py` or its own filters find any. The local compiler
comes from Apple's Command Line Tools. The launcher requires Apple Silicon; its
minimum macOS version is the highest one any bundled binary declares, recorded in
the app's Info.plist and in `manifest.json`.

### Building the image

`tools/make_release_macos.py` builds the image from pinned inputs only, the same on
a developer Mac and on a GitHub Actions runner:

- downloads checked against their SHA-256: python-build-standalone 3.14, the sources
  of SDL3, Opus, libvpx, zstd, Vulkan-Headers and the Vulkan loader, the MoltenVK
  release library, ninja, VMA and licence texts;
- the native libraries compiled for arm64 with a macOS 14.4 deployment target,
  without Homebrew's libraries (the build stops if one links against them);
- the Python packages of `tools/requirements-installer.txt` as binary wheels;
- the translator (`tools/build_xlate.py`), hactool (`tools/build_hactool.py`) and
  the FSR 3 headers (`tools/ffx_sdk.py`).

The host needs the Xcode Command Line Tools, git, cmake, Microsoft's .NET 10 SDK (dotnet-install.sh; Homebrew's
source-built .NET links Homebrew's OpenSSL into the translator) and glslc,
spirv-dis and spirv-val (`brew install cmake shaderc spirv-tools`). Nothing from
Homebrew goes into the image.

```sh
python3 tools/make_release_macos.py --out build/release-macos
```

The release directory gets the app, the disk image, `SHA256SUMS` and
`manifest.json`, which records the commit, every pin, the tool versions and the
hash of every file in the kit. Downloads and the native builds are kept in
`build/macos-release-work` for the next run.

Without `--identity` everything is ad hoc signed, and macOS blocks the downloaded
app until the player allows it under System Settings → Privacy & Security. Testers
can clear the block with
`xattr -dr com.apple.quarantine "/Applications/Astral Chain Launcher.app"`.
Public releases are signed with a Developer ID and notarized.

### Continuous integration

`.github/workflows/macos-launcher.yml` runs the same build on a `macos-15` runner
for pushes and pull requests that touch the launcher, and on manual runs. It uses
no secrets. Its artifact, `macos-launcher-adhoc`, holds the ad hoc image, the
zipped app, `SHA256SUMS` and `manifest.json`.

### Signing a release

Signing happens on the maintainer's Mac, so the Developer ID certificate and the
notarization login stay in its keychain. Once, save the notarization login as a
keychain profile. The app-specific password comes from account.apple.com:

```sh
xcrun notarytool store-credentials astral --apple-id YOUR_APPLE_ID --team-id TEAMID
```

For each release, download the artifact of the workflow run for the release commit,
sign it and notarize it:

```sh
gh run download RUN_ID --repo OWNER/REPO --name macos-launcher-adhoc --dir ci-build
ditto -x -k "ci-build/Astral Chain Launcher.app.zip" ci-build
python3 tools/make_release_macos.py --resign ci-build \
    --identity "Developer ID Application: Name (TEAMID)" --out build/release-macos
NOTARY_PROFILE=astral tools/macos/notarize.sh "build/release-macos/Astral Chain Launcher.dmg"
```

`--resign` builds nothing. It checks that every file of the app other than its
executables and libraries still matches the build's `manifest.json`, then signs
everything with the hardened runtime and a timestamp and makes a new disk image.
`notarize.sh` submits the image to Apple, waits for the verdict, staples the ticket
to the image and rewrites `SHA256SUMS`. Publish the stapled
`Astral Chain Launcher.dmg` with its `SHA256SUMS` and `manifest.json`. Players
then see only the usual one-time question about an app downloaded from the
Internet.

`make_release_macos.py --identity` also signs a local build directly, without the
CI artifact.

Keep the release directory dedicated to the public launcher. The personal app
described below contains the owner's extracted game and belongs outside it.

## Packaging a personal macOS app

Start with a verified 1.0.1 extraction, the native shader translator and the
linked game from the steps above. The packager reads `build/extracted/v101`,
`build/xlate` and `build/v101`. Close the game so its shader recordings are
consistent, then run these commands from the repository root.

```sh
.venv-py314/bin/python tools/prepare_shaders.py build/v101
.venv/bin/python tools/package_macos.py
open "build/macos/Astral Chain.app"
```

Preparation translates a default variant for each unrecorded program and uses
recorded binding states when available. On the M6 one run took 43 seconds and
prepared 1,353 variants of 1,348 programs with zero translation failures.
MoltenVK built 70 compute pipelines. Full graphics pipelines depend on draw
state. The game warms the combinations in `pipeline-keys.bin` at startup and
learns more during play. A different GPU, translator or driver can require
additional work.

The app contains the personal game executable, ExeFS, RomFS, translations,
shader cache, translator, MoltenVK and its native library dependencies. The
packager assembles into a temporary directory, ad-hoc signs the result, verifies
it and moves it to the requested new `.app` path. Use `--out` to keep another
build. The minimum macOS version in the app's Info.plist comes from its actual
binaries. The November 2026 build requires Apple Silicon and macOS 27.2.

On first launch the app creates a writable runtime directory under
`~/Library/Application Support/Astral Chain Recomp/`. Saves live in the
shared `profile/` directory. Settings, logs and caches live in the
versioned runtime directory. Moving the app preserves those files. A package
with a different runtime starts a new settings and cache directory.

Keep the completed app on your own machines. For public distribution,
share the source and packaging tools so each player builds from their own
game. The local app has an ad-hoc signature and has not been notarized.

## Checkpoints

1. Query the actual GPU and test ARM64 instruction generation on synthetic inputs.
2. Add a Darwin platform backend, ARM64 floating-point/SIMD support, and native build
   and shader-translator targets. Verify memory, synchronization and fiber semantics.
3. Render synthetic scenes in an SDL window through MoltenVK. Validate shader
   translation, memory sharing and synchronization before booting the game.
4. Extract verified user inputs, lift the game, and reach character creation with
   graphics, audio and input.
5. Validate the motorcycle chase and early on-foot combat in a 30-minute session,
   including save/reload. Initial performance target: approximately 30 fps at
   720p/900p. This is an acceptance target, not a measured result.
6. Provide a repeatable build/launch workflow and document known limitations.

## GPU capability probe

`tools/macos_vk_probe.c` queries the required extensions and features currently
checked by `runtime/vk_device.c`. It needs no game files. Keep its requirement list
in sync with that runtime file. It checks capabilities only: it does not create a
logical device, open a window, exercise host-memory imports or validate rendering.

With Homebrew Vulkan headers/loader and MoltenVK installed:

```sh
mkdir -p build/macos-probes
clang -std=c11 -Wall -Wextra -Werror tools/macos_vk_probe.c \
  $(pkg-config --cflags --libs vulkan) -o build/macos-probes/vulkan
VK_DRIVER_FILES="$(brew --prefix molten-vk)/etc/vulkan/icd.d/MoltenVK_icd.json" \
  build/macos-probes/vulkan
```

Exit 0 means at least one device reports all current requirements, 1 means no
device meets them, and 2 means the probe failed. GPU access is required; a sandbox
that blocks Metal can fail at instance creation before any capabilities are read.

Observed on 2026-11-28: M6 Mac mini, 24 GB RAM, macOS 27.2.1, MoltenVK 1.4.2:

- Device reports Vulkan 1.3.357.
- All four required extensions are present, including external host memory.
- The probe exits 0. MoltenVK exposes `VK_KHR_portability_subset`, where the
  runtime treats `geometryShader` as optional. The M6 reports it absent.

## CPU and operating-system gaps

The shader translator now builds for `osx-arm64`. With Homebrew's .NET 10 SDK:

```sh
export PATH="$(brew --prefix dotnet@10)/bin:$PATH"
export DOTNET_ROOT="$(brew --prefix dotnet@10)/libexec"
# Homebrew's SDK links against its OpenSSL and Brotli libraries.
export LIBRARY_PATH="$(brew --prefix openssl@4)/lib:$(brew --prefix)/lib${LIBRARY_PATH:+:$LIBRARY_PATH}"
.venv/bin/python tools/build_xlate.py
.venv/bin/python tools/xlate_smoke.py
```

Verified locally: native ARM64 output, valid Vulkan 1.3 SPIR-V with and without
alpha discard, and service recovery after malformed input. This local Homebrew
build depends on installed libraries built for macOS 27; it is not a portable
release for earlier macOS versions. If restore stalls on unreachable IPv6 routes,
the process-local `DOTNET_SYSTEM_NET_DISABLEIPV6=1` setting allows an IPv4 retry.

CPU baseline on the M6 (Apple clang 21, 2026-11-28):

- `python tests/flags_check.py`: 2,000,484 operand pairs at each of `-O0` and
  `-O1`, zero mismatches.
- `python tests/diff/atomic.py --jobs 4`: all 198 instruction tests / 12,672
  cases pass against Unicorn. The harness uses Apple's linker on Darwin.
- `python tests/diff/simd.py --jobs 4`: 1,048,640 encoding-validity checks agree
  with Unicorn; 159,976 numerical cases across 20,000 encodings have no mismatches.
- `python tests/diff/lift.py --jobs 4`: 119,982 cases across 40,000 instructions
  sampled from the verified 1.0.1 modules have no mismatches.
- `python tests/diff/func.py --jobs 4`: 3,477 runnable cases across 537 functions
  have no mismatches; 5,799 attempted cases were skipped by the test harness.
- With `--abi-trust --ipa generated/v101/ipa.json`, the same function test passes
  3,316 runnable cases across 505 functions (5,072 skipped), covering the default
  build's register-analysis optimization.
- `tests/excl_mt.py` passes the changed-value and contention checks;
  `tests/excl_windows.py` finds no unsafe exclusive windows in either game module.
- `tests/jumptables_check.py` reports zero disagreements and zero unverified bases.
- `tests/vlocals_check.py` checks 175,592 synchronization points and 179 patch
  helper calls in the full generated output, with zero violations.

The existing C lowering now uses ARM64 FPCR control and NEON table lookups on
Apple Silicon, retaining the x86 implementation on x86 hosts. The 1.0.1 generator
emitted all 61,454 discovered functions with no unsupported instructions. All 123
generated chunks and both dispatch tables compile to Mach-O ARM64 objects at
`-O1`. The game runs above exercise the linked executable.

Runtime sources for arm64 macOS (`clang -target arm64-apple-macos14.4`, 2026-11-28):
all C files compile but `vk_ffxfg.c` and `vk_fsr3.c`, which need the SPIR-V headers
the build generates. Host-function tables use Mach-O sections (`__DATA,ac_ovr`,
bounded by ld64's `section$start$`/`section$end$` symbols; checked across object
files, with `-dead_strip`, and with no entries). `ov_libc.c` runs its SSE2 paths on
the nine AdvSIMD equivalents it needs (`movemask` checked against SSE2 on 200,000
random vectors).

Asynchronous preemption (`kern_ap_stub`) has an ARM64 version. An ARM64 detour
cannot jump back without a free register (compiled code may keep values in x16,
x17 and x30; Darwin reserves x18), so the stub restores everything and branches to
`plat_intr_continue`, whose `brk` the platform's SIGTRAP handler serves: it sets pc
to the address stored under the red zone, and `sigreturn` restores every register,
the flags and the FP state. `tests/macos_platform_test.c` interrupts an assembly
loop that checks x16, x17, x30, v31 and the flags every iteration: about 6,900
detours in 0.3 s with none corrupted; a stub that clobbers x16 fails at once.

`tools/build_game.py` builds on macOS (Homebrew's clang-compatible Apple clang,
ld64, Ninja, SDL3, Vulkan loader and MoltenVK, Opus, libvpx, zstd).

## Address space on Apple Silicon

Guest addresses equal host addresses and must stay below 2^39 (IPC buffer
descriptors encode 39 bits). On Apple Silicon a process gets little of that range.
XNU (`osfmk/vm/vm_map.c`, `vm_map_range_configure`; `osfmk/mach/arm/vm_param.h`)
fixes the layout:

- shared region from 6 GiB (on this Mac it reaches about 63 GiB);
- commpage at 63-64 GiB;
- GPU carve-out at 64-448 GiB (`MACH_VM_MIN/MAX_GPU_CARVEOUT_ADDRESS`), unusable:
  a fixed allocation there fails with `KERN_NO_SPACE`, even after deallocating;
- before `main` runs, libmalloc reserves about 24 GiB, plus a 20 MiB region, at a
  random place in the 64 GiB left at 448-512 GiB.

A Mach-O zero-fill segment at a fixed address cannot claim the space earlier, as
Wine does on x86: arm64 executables must be PIE, so every segment slides with the
image, and exec kills a process whose image spans the shared region.

The module window (from `0x70_0000_0000`, with RomFS at its fixed address in the
game), the kernel region and the host-function window are at 448-460 GiB already.
The stack and heap block (6 GiB) and the 64 GiB alias region do not fit below the
modules. So memory.c then reserves the block and an alias region right after it in
one free hole anywhere below 2^39, shrinking the alias region in 4 GiB steps down
to 8 GiB, as MacNativeGames does for TOTK on macOS 27. The game maps about 3.3 GiB
there. A process that finds no place re-executes itself (`reexec_or_fail`) and gets
libmalloc's reservation elsewhere. The ASLR region then starts at the modules, so
it still holds all guest memory. Windows and Linux keep their layout, since the
search below the modules succeeds there.

`tests/macos_memory_test.c` runs memory.c on the platform layer without the game:
layout, QueryMemory around the module window, kernel region and alias region, the
heap, physical memory, a freeze thawed by a write and a hold fetched by a read.
Observed on the M6, 2026-11-28: every run found a layout, with the stack at
448-500 GiB and an alias region of 8-16 GiB (44 GiB once, when libmalloc's
reservation came after the free space), in about 0.3 s. The memory test passes
26 checks, and the game reaches the motorway using this layout.

## Darwin platform backend

`runtime/platform/macos.c` (scheduling), `macos_mem.c` (memory and faults) and
`macos_posix.c` (files and processes) implement `platform.h` for Apple Silicon,
macOS 14.4 or newer (`os_sync_wait_on_address`). What differs from Linux:

- Locks and condition variables are linux.c's one-word futex design on
  `os_sync_wait_on_address`: zero-initialised, no allocation, nothing to destroy.
- Priorities are QoS classes, which also choose performance or efficiency cores.
  Another thread can only be raised, with a QoS override that ends when the thread
  next sets its own priority (vk_pipeline.c raises a worker a waiter depends on).
- Thread interruption suspends the thread through Mach; no handler runs on the
  game's fiber stack.
- Guest pages are 4 KiB and host pages 16 KiB. A host page takes the most
  permissive state of its 4 KiB pages, so nothing that should run faults; the
  4 KiB state is kept in software for `plat_mem_state`. `plat_mem_grain` tells the
  runtime the host page size.
- There is no GetWriteWatch or userfaultfd. A committed, clean, read-write host
  page of a watched reservation is kept read-only; its first write faults, copies
  the page into a snapshot slot and opens it. A query with reset arms it again,
  then compares each 4 KiB page with the snapshot and reports pages whose bytes
  changed. If the snapshot pool fills or the page cannot be read, the write watch
  reports the entire host page. This matters for Vulkan mirror synchronization,
  which can copy a reported neighbour over GPU results. Every protection change of a host
  page takes its lock bit, so a query's re-arm and a fault's disarm cannot
  interleave. A kernel write into an armed page fails instead of faulting, so
  `plat_file_pread` opens its destination first.
- `plat_mem_replace` moves the staging pages in with `mach_vm_remap`
  (`VM_FLAGS_OVERWRITE`), atomic like linux.c's `mremap`.
- Protection faults arrive as SIGBUS, and read, write or fetch comes from the
  exception syndrome (ESR) in the thread state.
- Data that must reach the disk uses `F_FULLFSYNC`; children get only the
  descriptors named in their file actions (`POSIX_SPAWN_CLOEXEC_DEFAULT`).

`tests/macos_platform_test.c` checks the semantics the runtime relies on, not just
the calls: fibers moving between host threads with their FP state, interruption,
4 KiB states inside a host page, read and write faults reaching the right hook at
the faulting byte, decommitted pages reading zero beside kept neighbours, replace,
and the write watch. Its stress part has four threads writing a watched range
while queries with reset run; a write that completed between two queries must be
in the second one's list. Build and run it as its header says.

Where the runtime needs a fault, it works in whole host pages, which changes
nothing where the grain is 4 KiB:

- memory.c refuses a hold that is not whole host pages; vk_memory.c holds the
  aligned middle of a range and copies the partial host pages at its ends back, as
  it does with any range it cannot hold.
- romfs.c's read-fault paging fills a whole host page. `ROMFS_BASE` is only 4 KiB
  aligned, so the image's first host page is shared with main's data and becomes
  accessible once main is committed: its RomFS pages are filled at start.
- libc_probe.c puts its inaccessible guard after a host page.

Observed on the M6, 2026-11-28: 124 checks pass; the stress part ran about 110,000
faulting writes against 6,000 queries with none missed. Removing the host-page
lock from the fault handler makes it report about 10 million missed writes, so the
stress part does detect that race.

## References

These are research sources; their reported results have not been reproduced here.
Pin source revisions and preserve per-file licenses and notices before adapting code.

- [MacNativeGames Astral Chain](https://github.com/ly05010419/MacNativeGames/tree/main/games/alc):
  1.0.1, native ARM64 with Metal. Its game-specific README and changelog report
  several chapters playable, including input, audio and saves. Its top-level status
  summary is older. Useful for service behavior, Apple memory handling and renderer
  workarounds; its execution architecture differs from this static C recompilation.
- [AC-Recomp](https://github.com/swaymun/AC-Recomp): 1.0.0, native ARM64 and MoltenVK.
  Reports the opening and motorcycle chase working, with incomplete gameplay and
  untested saves. Useful for MoltenVK-specific fixes; its patches are for another
  runtime and cannot be applied directly here.
- [LASRecomp](https://github.com/peiikai/LASRecomp): a source ancestor with an Apple
  Silicon/Metal target, useful for instruction lowering and platform design.
- [MoltenVK runtime guide](https://github.com/KhronosGroup/MoltenVK/blob/main/Docs/MoltenVK_Runtime_UserGuide.md):
  portability enumeration, extension support and deployment details.

## Runtime probes on the M6 (2026-11-28)

Pass: `--selftest`, `--probe-kernel`, `--probe-loader`, `--probe-libc` (40,017
checks), `--probe-fs`, `--probe-ipc`, `--probe-services`, `--probe-dlc`,
`--probe-nvn`, `--probe-nvn-tex`, `--probe-vkdevice`, `--probe-vkmem` (write watch exact,
file reads into watched pages seen), `--probe-window` (300
frames, vsync 60.0 Hz), `--boot`.

Three additional probes passed with the following setup:

```sh
.venv-py314/bin/python tools/shader_census.py --version v101
(cd build/v101 && ./astralchain --probe-shader && ./astralchain --probe-vkexec)
(cd build/v101 && AC_ASTC=gpu ./astralchain --probe-astc)
```

The census found 1,348 shaders. The shader probe translated its 32 samples and
read all 32 from cache on its second pass. The Vulkan replay probe passed its
draw, compute, synchronization and readback checks. It skipped the graphics
pipeline library and mirror-mode subtests on the default M6 configuration.
A separate `AC_MEMORY=mirror` run passed the mirror readback checks with lazy
write-back disabled.
The ASTC probe needs the compute decoder selected to exercise BC1 and BC3.
Both encoders passed all 28 cases each. Normal gameplay uses native ASTC.
The Vulkan loader reported that the Khronos validation layer was unavailable
on this machine, so layer validation remains unverified.

## MetalFX upscaling (`runtime/vk_metalfx.mm`)

Native Apple MetalFX Temporal scaling runs inside the existing Vulkan/MoltenVK
backend via `VK_EXT_metal_objects` (`upscaling = metalfx`, or `upscaling = auto`
on macOS; live-switchable with `fsr3` in the menu):

- `vk_device.c` declares `METAL_DEVICE` and `METAL_COMMAND_QUEUE` export intent
  on `VkInstanceCreateInfo` and enables `VK_EXT_metal_objects` on the device.
- `vk_dlaa.c` marks its `out` (`RGBA16F`) and `mv` (`RG16F`) work images with
  `VK_EXPORT_METAL_OBJECT_TYPE_METAL_TEXTURE_BIT_EXT` so they export directly to
  `id<MTLTexture>` with zero copy.
- `vk_metalfx.mm` stages the scene color (`RGBA16F` blit) and depth aspect
  (`D32_SFLOAT(_S8_UINT)` -> `R32_SFLOAT`) into exportable Metal textures,
  splits the submission with `vk_sync_split_ex()` using a dedicated timeline
  `VkSemaphore` backed by an exported `MTLSharedEvent`, and encodes
  `MTLFXTemporalScaler` onto MoltenVK's `MTLCommandQueue` strictly between the
  pre- and post-upscaler Vulkan submissions.

## Apple Silicon performance investigation

The port inherited condition-variable polling intended for Linux frequency governors. On the M6, the motorway
CPU sample showed threads spending time in `cond_spin` and `sched_yield`. macOS now uses its thread QoS classes
with immediate condition-variable waits in `cpu_boost = auto`. `cpu_boost = 1` retains polling for A/B runs.

The tests used game version 1.0.1, macOS 27.2.1, MoltenVK 1.4.2 and a 240 Hz display. Each run started with an
empty profile, replayed the same inputs and used warmed shader and pipeline caches. The 1080p comparison used
native rendering, FIFO, a 60 fps cap and frame generation off. Compare the motorway from 63 to 83 seconds of
world time. Process CPU time was sampled with `ps -o time=` at frame log boundaries within 65 to 83 seconds, then
divided by the number of game frames elapsed.

| 1080p, two runs per setting | Process CPU ms/game frame | Game fps | Longest frame (ms) |
|---|---:|---:|---:|
| With polling | 25.75, 25.92 | 60.0, 60.0 | 19.12, 19.33 |
| Immediate waits | 14.77, 14.18 | 60.0, 60.0 | 18.79, 18.85 |

Immediate waits used 44% less process CPU time per game frame on average in this scene. The branch build with
`cpu_boost = auto` reproduced the result at 14.49 CPU ms per game frame and 60.0 fps.

```sh
python tools/run_game.py build/v101 --fresh --script tools/input/new_game.txt \
    --seconds 85 --quiet --tag wait-auto --env AC_TRACE=perf --env AC_CPU_BOOST=auto \
    --env AC_FPS=60 --env AC_VK_PRESENT=fifo --env AC_FULLSCREEN=0 \
    --env AC_WINDOW_SIZE=1920x1080 --env AC_OUTPUT_RES=1920x1080 \
    --env AC_UPSCALING=off --env AC_FRAME_GENERATION=off
```

Repeat with `--tag wait-poll` and `--env AC_CPU_BOOST=1` to measure polling on the same build.

One 4K comparison on the branch build used MetalFX upscaling from 1920x1080 and MetalFX 2x frame generation.
Process CPU time fell from 28.93 to 14.63 ms per game frame. Game fps was 35.43 with polling and 35.48 with
immediate waits. The last MetalFX timing window in each run reported about 9.9 ms of GPU time per generated
frame, including input preparation.

The build also supports `--lto thin` with Apple's linker and finds the selected Xcode toolchain's `llvm-profdata`
for `--pgo-use`. Enable both with `--release-opt`. [LLVM ThinLTO linker options](https://clang.llvm.org/docs/ThinLTO.html)

One `--release-opt` run with polling hit 60.0 fps and used 25.06 CPU ms per game frame. Apple clang discarded the
profile counts for 662 functions with control-flow hash mismatches. The first link took 33.6 s versus 0.1 s for
the ordinary build, and the executable grew from 42.9 to 51.0 MiB.

### GPU utilization in comparable ports

- **nxnative** submits work to Metal at pass boundaries, normally after 64 draws. It reports a Breath of the Wild
  scene falling from 60 to 30 fps with growing submission sizes because the GPU waited for the last parts to be
  encoded. It also defers inline uniform updates when later draws can read a safe snapshot, removing about 246
  render-pass breaks per frame in Metroid Dread. This branch already splits between passes. Its motorway trace
  shows about one uniform-update barrier per submission, so the same pass-break optimization has much less room
  here. [Submission sizing](https://github.com/seedds/nxnative/blob/main/docs/agents/04-graphics.md),
  [Uniform-update measurements](https://github.com/seedds/nxnative/blob/main/docs/development.md)
- **MacNativeGames** uses native Metal 4. In a Tears of the Kingdom shrine, it removed repeated attachment stores
  for decals by specializing fragment shaders to read the same pixel from tile memory. Ordinary texture samples
  still take the memory path. On our MoltenVK device the existing Vulkan attachment-feedback-loop path is unavailable.
  A local-read variant would require proving the same-pixel access in translated shaders and testing the relevant
  device features. The motorway counters show about one new pass on the previous pass's targets per submission and
  fewer than one feedback restart, so a scene with heavier attachment feedback would be a better test.
  [MacNativeGames graphics notes](https://github.com/ly05010419/MacNativeGames/blob/main/docs/how-it-works.md#decals-that-read-the-g-buffer-they-blend-into),
  [Apple's Metal porting sample](https://github.com/apple/game-porting-toolkit/blob/main/samples/StartingAGamePortWithMetal/08%20-%20MetalRendering/README.md)
- **TotK Recomp** keeps passes open across certain guest barriers and preserves them across uniform updates when
  the dependencies allow. It reports up to 3.6% shorter frames from the uniform-update change in scenes with many
  updates. Our renderer already elides or narrows some pass-start barriers and folds some clears into their passes.
  In three motorway samples, 138 of about 140 pass ends per submission were attributed to render-target changes,
  and about 19 whole-target clears remained standalone. An attachment lifetime analysis could identify where
  those clears can become load operations or stores can be omitted without changing later reads.
  [TotK Recomp settings](https://github.com/valentderah/totk-pc-recomp/blob/main/docs/settings.md),
  [TotK Recomp release measurements](https://github.com/valentderah/totk-pc-recomp/releases/tag/v0.3.12)
- **AC-Recomp** reports that warming decoded textures and pipelines improves hitches. Its faster Windows chase
  runs also combined resident resources, narrower write-back, frame overlap and smaller submissions. The combined
  settings stayed opt-in after a longer run hit the memory guard. Our macOS branch uses native ASTC, and shader
  and pipeline caches were already warm during these tests. Its shadow buffers accounted for about 4 GiB of
  allocations, with roughly 0.11 MiB uploaded and 0.01 MiB written back per motorway frame in this sample. Reducing
  the footprint could matter on lower-memory Macs, but these copy volumes give little reason to expect a large
  steady-state frame-rate gain here. [AC-Recomp's measurements](https://github.com/swaymun/AC-Recomp/blob/main/docs/ASTRAL_WINDOWS_PERF.md)

KosmicKrisp is another candidate for the Vulkan renderer on macOS 26 or later. The inspected Mesa revision lists
attachment feedback and local reads, which are relevant to the tile-memory experiments. Two compatibility checks
come first. The renderer currently requires `geometryShader` on non-portability drivers, and that feature is
absent from the inspected Mesa table. The branch also uses `VK_EXT_metal_objects` to export MetalFX textures,
queues and shared events. Mesa lists `VK_EXT_external_memory_metal`, which has a different interop interface.
[Khronos platform guidance](https://www.khronos.org/blog/from-portability-to-conformance-a-new-chapter-for-layered-vulkan-on-apple),
[KosmicKrisp extension table](https://chromium.googlesource.com/external/gitlab.freedesktop.org/mesa/mesa/+/e060f20717a311059ba2ccc34cd52516c1c8865d/src/kosmickrisp/vulkan/kk_physical_device.c)

### Replay submission sizes on the M6

All runs used the same executable at revision `42922c1` with the same 63 to 83 world-second window as above.
The test kept the scene at 1920x1080 and used MetalFX Performance to upscale to a 3840x2160 FIFO window.
It changed the replay's optional pass-boundary splits through `AC_SPLIT_DRAWS` and `AC_SPLIT_US`. The separate
splits required by MetalFX still ran. `AC_TRACE=perf,present` logged the timings and the generation of an extra
picture per game frame.

| Replay splits and MetalFX interpolation | Parts/submission | Game fps | Timed Vulkan GPU ms/game frame |
|---|---:|---:|---:|
| Default, 64 draws / 1000 µs, 2x, two runs | 2.01 | 35.12, 35.27 | 12.93, 12.88 |
| Earlier, 32 draws / 250 µs, 2x | 4.63 | 35.38 | 12.75 |
| Optional splits disabled, `AC_SPLIT_DRAWS=0`, 2x | 1.00 | 35.41 | 12.81 |
| Default splits, interpolation off | 2.01 | 59.94 | 11.83 |

Earlier splits more than doubled the reported parts per submission while frame rate moved by less than 1% across
all four runs. The first default run saw another game process during shutdown. Its measured window ended about
five seconds before that process started. The Vulkan timer covers the replay's timestamped commands, and
MetalFX reports interpolation separately. Keeping the upscaler and disabling interpolation reduced the render
thread's average fence wait from about 25 ms to 4.31 ms per game frame. The frame-generation preparation pass
and interpolator together took about 9.9 ms per generated frame in the default runs.

macOS `metalperftrace` corroborated the presentation cost over a 19-second window from each of the last two runs.
With interpolation, the `CAMetalLayer` reported 70.4 pictures/s and a 13.11 ms average next-drawable wait.
With interpolation off, it reported 59.9 pictures/s and a 0.25 ms average wait. These are per-drawable figures.
Both runs got three swapchain images. The game's fence-wait counter measures a different interval. The live
Instruments Metal System Trace stalled on save, so the aggregate measurements identify drawable waits while
individual queue dependencies remain unmeasured. The 4K result makes swapchain image availability and pacing
across both pictures in `gfx_present.c` worth measuring first. For the game render passes, trace attachment
lifetimes to find stores and standalone clears that can be eliminated safely.
[Apple's Metal performance traces](https://developer.apple.com/videos/play/wwdc2026/388/),
[Apple's drawable pool guidance](https://developer.apple.com/documentation/metal/synchronizing-cpu-and-gpu-work)

### Unused depth and stencil attachments

MoltenVK 1.4.2 translates `VK_ATTACHMENT_STORE_OP_NONE` to a regular Metal store. Vulkan replay can omit the
depth/stencil attachment itself when a color pass begins with both tests disabled and a bounded scan of the
guest commands finds a pass boundary before any depth or stencil use. The pass keeps its original render area
and sample count. Depth/stencil writes, clears and ambiguous command sequences use the normal attachment.
[MoltenVK's store action mapping](https://github.com/KhronosGroup/MoltenVK/blob/v1.4.2/MoltenVK/MoltenVK/Vulkan/mvk_datatypes.mm#L595-L610)

Run `--probe-vkexec` with `AC_OMIT_UNUSED_DEPTH=1` to check that the color result and previously initialized D32
texels survive an eligible draw. The probe also checks that enabling depth writes later in the same pass updates
the depth buffer.

On the same M6 motorway sequence at 1080p with frame generation off, the opt-in path omitted depth/stencil
for 3 out of about 140 passes per submission on average. Both runs held 60.0 fps. The replay GPU timer averaged 8.96 ms with the
regular attachments and 9.19 ms with omission. An alternating four-second A/B run also showed no improvement
(8.96 vs 9.57 ms across whole sampling windows). The option defaults to off. Set
`AC_OMIT_UNUSED_DEPTH=1` to enable it. `AC_TRACE=perf` reports the number of passes that omitted depth under
`depth omitted`.

Retaining eligible whole-target clears across guest barriers left the standalone clear count unchanged on
the motorway.

### Lossless render-target compression on Apple Silicon

Vulkan replay now supplies a format list for eligible color targets on Apple Silicon with MoltenVK. The list contains
the image's own format and its linear or sRGB twin, when one exists. MoltenVK can then omit Metal's
`pixelFormatView` usage, allowing lossless compression on eligible textures. A rendering view that needs another
format uses the existing fallback, which recreates the target and copies its contents. A guest pool texture retries
without the list when the compressed layout prevents it from binding to its original storage. Set
`AC_TARGET_COMPRESSION=0` to disable the default for comparison.
[MoltenVK image usage](https://github.com/KhronosGroup/MoltenVK/blob/v1.4.2/MoltenVK/MoltenVK/GPUObjects/MVKImage.mm#L1166-L1179),
[Metal texture compression](https://developer.apple.com/documentation/metal/optimizing-texture-data)

### Fragment shader arithmetic on Apple Silicon

With `fragment_contraction = auto`, MoltenVK on Apple Silicon lets the shader translator omit
`NoContraction` on eligible fragment arithmetic. Metal can then fuse a multiply and an add into a single
operation with one rounding. The translator still marks sensitive operations as precise, including small
biases before reciprocals. Vertex and compute shaders keep their existing arithmetic. Set
`fragment_contraction = 0` under `[performance]` or launch with `AC_FRAGMENT_CONTRACTION=0` for separate
rounding. Restart after changing the setting. The runtime keys the shader cache by arithmetic mode.
The first switch in this test translated 530 shaders in 10.9 seconds and built pipelines in another 9.4 seconds
during prewarm. Later launches reused the cache.

The M6 motorway benchmark used game version 1.0.1, MoltenVK 1.4.2, High AO from PR #161 at
`4e8484b`, lossless render-target compression, FIFO and a 60 fps target. The game rendered at 3840×2160
with render scale 100 and temporal upscaling and frame generation off. The presentation pass downscaled
to a 3840×1018 window and applied RCAS at 80. Each run started with a fresh profile and
`tools/input/new_game.txt`. Results use 60-frame reporting windows ending between 63 and 83 seconds of
world time. GPU time covers timestamped Vulkan replay work.

| Fragment arithmetic | Game fps | Replay GPU ms/frame |
|---|---:|---:|
| Separate rounding, baseline 1 | 37.39 | 26.14 |
| Separate rounding, baseline 2 | 36.99 | 26.42 |
| Contraction, run 1 | 60.00 | 11.12 |
| Contraction, run 2 | 60.00 | 11.12 |

Both arithmetic modes also rendered a 3840×2160 motorway capture at 73 seconds with a 30 fps target. The
character, lighting, tunnel, and subtitles appeared consistent. Animation and effects were at slightly
different positions, so the captures support a visual check only.

A phase-grouped AO gather measured 35.60 fps. Direct Metal resource binding measured 37.10 fps and a
vertical-only downscale shortcut measured 37.04 fps. All three experiments used the baseline arithmetic
and the same game settings.

### Presenting a 4K picture in a larger Retina window

With bilinear scaling, MoltenVK on Apple Silicon can hand the final stretch to Core Animation.
For a 3840×2160 game in a 6400×3600 window this keeps the swapchain at 3840×2160 and avoids
writing a 23-million-pixel presentation image each frame. The game and its HUD still render at
4K. The runtime settings overlay also renders at the fitted size. Switching scalers recomputes
the fit. FSR and pictures below 1080 pixels high retain the previous 1.5× limit.
Set `AC_PRESENT_FIT=0` to compare with a window-sized swapchain.

The File 03 Maison Forest Search test used slot A, native 4K, SMAA, High AO at half resolution,
4× shadows, bilinear scaling and a temporary 90 FPS ceiling. Run from the repository root with
a matching save. Repeat with `AC_PRESENT_FIT=0` and a different tag.

```sh
python3 tools/run_game.py build/v101 --quiet --seconds 59 --script tools/input/legatus.txt \
  --tag legatus-fit --env AC_TRACE=perf --env AC_FPS_UNLOCK=90 --env AC_PRESENT_FIT=1
```

Two runs per mode in opposite order gave these rates. Each rate is 1000 divided by the mean
frame interval in milliseconds for reporting windows ending in the indicated world-time range.

| Swapchain | Street, 40 to <46 s | Legatus map, 49 to <58 s |
|---|---:|---:|
| Window size | 72.56, 72.41 FPS | 60.82, 60.74 FPS |
| Fitted | 78.29, 78.81 FPS | 65.32, 65.46 FPS |

The map still adds about 2.5 ms of replay GPU work. Replay timestamps exclude presentation.
The fitted path saves about 1.16 ms of total frame time with the map open on this display.

### Optional Legatus effects

Under **F1 → Game → Reduce Legatus effects**, the renderer omits three tiled patterns and
two tinted copies of an atlas region. These translucent layers overlap much of the map.
The default is off. The equivalent setting is `legatus_reduced_effects = 1` under
`[display]`. The match uses the sprite shader pair, local quad positions and UV bounds.
Layouts that do not match retain their original effects.

Using the fitted benchmark above, compare the default with
`--env AC_LEGATUS_REDUCED_EFFECTS=1`. At native 4K the default measured 12.28 ms in the
street and 14.80 ms in Legatus. Reduced effects measured 12.32 and 14.28 ms respectively.
The additional replay GPU time fell from 2.51 to 1.96 ms using unrounded measurements.
Map performance rose from 65.58 to 68.00 FPS with the temporary 90 FPS ceiling.

For a live regression check, run the same script at 60 FPS for 76 seconds with
`--env 'AC_MENU_TEST_SET=3180:LEGATUS_REDUCED_EFFECTS=1;3900:LEGATUS_REDUCED_EFFECTS=0'`
and no environment override for reduced effects. Check the map before, during and after
the change. The faint patterns should disappear and return while labels, objectives,
icons and the map remain visible. This test does not save the temporary settings.
