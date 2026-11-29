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

The image bundles the setup tools and their dependencies. The local compiler comes
from Apple's Command Line Tools. This build targets Apple Silicon with macOS 27.2
or later and uses an ad-hoc signature.

To reproduce the image, run these commands in the packaging checkout. The tools
root is the developer checkout with the native translator, hactool, Python 3.12
toolchain, Python packages, VMA and the pinned AMD FidelityFX headers.

```sh
python3 tools/make_launcher_macos.py --tools-root "$TOOLS_ROOT" --out "build/launcher-release/Astral Chain Launcher.app"
hdiutil create -fs HFS+ -format UDZO -volname "Astral Chain Launcher" -srcfolder build/launcher-release "build/Astral Chain Launcher.dmg"
hdiutil verify "build/Astral Chain Launcher.dmg"
```

Keep the image source directory dedicated to the public launcher. The personal
app described below contains the owner's extracted game and belongs outside it.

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
