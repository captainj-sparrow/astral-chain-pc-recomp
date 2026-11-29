# macOS port work

Status: boots. Native Apple Silicon, the existing Vulkan renderer through MoltenVK,
game version 1.0.1. On 2026-11-28 a 90-second run on an M6 Mac mini reached the
game's start screen ("ZL + ZR"), rendered correctly: 5,377 frames at a mean of
58-60 fps, 12 million NVN calls, none unimplemented, no shader failures and no
validation errors. The new-game sequence plays to the motorway chase (below).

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

On 2026-11-28 it reaches the motorway chase, rendered correctly, at 26-29 fps where
the game asks for 30 there.

`tools/build_game.py` fetches VMA and AMD's FidelityFX files from GitHub on first
use. Where IPv6 to GitHub stalls, Python waits a long time on each address; fetch
over IPv4 (for example `curl -4`) or resolve IPv4 only for that run.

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
- All queried required features are present except `geometryShader`.
- Probe returns 1, as intended for that missing feature.

Do not simply delete the geometry-shader requirement. Audit the translated shaders
and pipeline uses, then implement a supported path for any stages the game needs.
The presence of external host memory also does not establish alignment, coherence
or dirty-tracking correctness on this Mac.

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
`-O1`. This does not yet link a game executable or verify scheduling or gameplay.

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
reservation came after the free space), in about 0.3 s; 26 checks pass. Whether
Astral Chain itself accepts an alias region below 64 GiB is still to be verified
with the game.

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
  then compares each 4 KiB page with the snapshot, so it reports exactly the 4 KiB
  pages whose bytes changed, as Linux and Windows report written pages (the Vulkan
  back end's mirror sync copies reported pages over GPU results, so a neighbour
  reported by mistake would not be harmless). Every protection change of a host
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

Not passing, and why:

- `--probe-astc`: its BC encode checks need the ASTC-to-BC pipelines, which the
  runtime builds only for a GPU without native ASTC or short of video memory; the
  M6 samples ASTC natively.
- `--probe-shader`, `--probe-vkexec`: need `build/v101/shaders/jobs.json` from
  `tools/shader_census.py`.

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

## MetalFX frame generation (`runtime/vk_mfxfg.mm`)

`frame_generation = 2x` with `frame_generation_method = metalfx` (or `auto`, which takes
MetalFX on a Mac) makes one frame between two of the game's with Apple's
`MTLFXFrameInterpolator` (macOS 26 or newer). It is the third method of `vk_dlssg.c`, beside
NVIDIA DLSS and AMD FSR 3, and shares their inputs, pacing, HDR10 handling, menu and overlay:

- The present's blit is split where frame generation runs (`vk_present_split` in
  `gfx_present.c`). Its first half copies the pictures and runs our input pass, then
  signals a timeline semaphore exported as an `MTLSharedEvent`. An `MTLCommandBuffer`
  on MoltenVK's own queue waits for it, runs the interpolator and signals the value the
  second half (which shows the frame made) waits for. The interpolator's output is
  `vk_dlssg.c`'s generated image, made exportable, so nothing is copied after it.
- `shaders/mfxfg_prep.comp` writes what MetalFX reads: the HUD-less picture (this frame's
  and the last, in turn), the HUD alone (where the picture differs from the HUD-less one,
  with alpha 1; MetalFX lays it over the frame made, so the HUD stays still), the depth as
  `R32F`, and the motion vectors checked against the two pictures.
- The check is needed on the new game's motorway. The wet road's vectors beside the bike
  are about 450 scene pixels a frame, while its picture (reflections, motion blur) moves
  about a quarter of that. MetalFX moves every pixel along its vector, so the rear wheel
  was left as a second, blocky copy on the road. A vector that reads the wrong colour in
  the last picture gives way to the fraction of it (0 to 7/8) that reads the nearest one,
  as FSR 3's `ffxfg_check.comp` does with its optical flow. Over six dumped motorway
  frames each, still content off by over 8/255 in the frame made went from 8.1 % to 0.9 %,
  and pixels of the frame made found in neither game frame nearby from 1.7 % to 0.2 %.
- The motion vector scale is 1 (render pixels pointing to the last frame, MetalFX's own
  convention). Scales of 2 and 0.5 moved the ghost further and nearer, which is how the
  road's vectors were found to be the cause. Depth is not reversed.

Measured on the M6 (macOS 27.2.1, 240 Hz 5K display, FIFO), the new game's motorway, the
last 40 s of a 100 s run, game frame cap 60, MetalFX upscaling, 2026-11-29:

| Output, scene | Frame generation | Game fps (1% low) | Pictures/s | GPU per frame made |
|---|---|---|---|---|
| 3840x2160, 1920x1080 | off | 59.4 (50.0) | 59.4 | |
| 3840x2160, 1920x1080 | MetalFX 2x | 37.3 (32.3) | 74.7 | 10.0 ms (interpolator 8.7) |
| 3840x2160, 1920x1080 | FSR 3 2x | 36.2 (31.0) | 72.3 | 11.0 ms |
| 3840x2160, 1920x1080, cap 30 | MetalFX 2x | 29.9 (29.2) | 59.9 | 9.9 ms |
| 2560x1440, 1280x720 | off | 60.0 (56.3) | 60.0 | |
| 2560x1440, 1280x720 | MetalFX 2x | 56.5 (29.6) | 112.9 | 5.4 ms (interpolator 4.7) |
| 1920x1080 native, 5K fullscreen | off | 59.4 (48.2) | 59.4 | |
| 1920x1080 native, 5K fullscreen | MetalFX 2x | 39.3 (29.4) | 78.5 | 3.5 ms (interpolator 3.1) |
| 1920x1080 native, 1920x1080 window | off | 60.0 (51.9) | 60.0 | |
| 1920x1080 native, 1920x1080 window | MetalFX 2x | 58.2 (42.6) | 116.3 | 3.3 ms (interpolator 2.9) |

The interpolator's cost follows the output's pixels (about 1 ns each). Up to 1440p it fits
beside the game's frame. At 4K it takes the game from 59 to 37 fps. In 5K fullscreen the
present scales every picture to 5120x2880, and frame generation doubles those passes: at
1080p that alone took the game from 58 to 39 fps, where a 1080p window kept 58.
The 3840x2160 and 2560x1440 rows were measured with an earlier input pass that tested the HUD's
3x3 neighbourhood with 18 reads a pixel (1.3 ms at 3840x2160); the pass now shares those reads
across its workgroup (0.7 to 1.0 ms at 3840x2160, 0.34 ms at 1920x1080). A later rerun of the
3840x2160 pair was slower on both sides (50.6 fps without frame generation, 31.2 with it) after
about twenty runs back to back, so only rows from the same batch are compared above.
Not tested: HDR output (the 10-bit HDR10 pictures are created as `RGB10A2Unorm` textures
for MetalFX).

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
