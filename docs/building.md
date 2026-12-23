# Building the libretro core

The sole runtime target is `ppsspp_libretro`. Configure with CMake and build that target,
or use `make -C libretro` with the appropriate `platform` setting.

For development tests, configure with `-DUNITTEST=ON`, build `PPSSPPUnitTest`,
and run `PPSSPPUnitTest all`. Game fixtures must run through a libretro frontend.
The in-game PSP keyboard and PSP timing remain part of the core.

## Precompiled Vulkan shaders

Normal core builds use the checked-in `Common/GPU/Vulkan/BuiltinShaders.inl`.
No GLSL compiler is built into or loaded by the core. CMake and the libretro
Makefile do not need the former glslang submodule.

The libretro Makefile build needs no submodules at all. The checks fetch their
test programs and frame dumps themselves (`libretro/test/fetch.sh`).

Regenerate the bank after changing its generators, uniforms, ShaderWriter or
shipped texture scalers with `python3 Tools/BuildVulkanShaderBank.py`.
Regeneration needs a host C++ compiler, `glslc` and `spirv-val`; `--check` checks
reproducibility with the same toolchain. Utility, presentation, stencil,
framebuffer reinterpretation, palette, shipped compute and game shaders are
covered. Game state uses uint32 specialization defaults patched into the bank.
Interface variants cover texture targets, dual-source blending, depth outputs,
clip/cull distance, flat interpolation and stereo. Hardware vertex inputs absent
from a decoded format receive bounded placeholder fetches; specialized programs
never consume them. Lighting uses constant UBO indices.

The temporal upscaler's motion vector pass (`GPU/Vulkan/shaders/motion.vert`, `motion.frag`) is
checked in as `GPU/Vulkan/MotionPassShaders.h`; after changing those shaders run
`python3 Tools/BuildMotionShaders.py` (glslc and spirv-val; `--check` verifies the header).

## Direct3D 12 shader bank

`Common/GPU/D3D12/D3D12ShaderBank.inl` holds every module of the Vulkan bank as signed DXIL: no HLSL,
and nothing is translated at run time. After regenerating the Vulkan bank run
`python3 Tools/BuildD3D12ShaderBank.py`, which inlines each module (spirv-opt), turns its specialization
constants into words of a constant block (`Tools/d3d12/spv_lower.c`) and translates it with Mesa's
spirv2dxil (`Tools/d3d12/build_mesa.sh` builds it; `SPIRV2DXIL=<path>` uses one already built). It also
needs spirv-val and the zstd tool. `PPSSPPUnitTest D3D12ShaderBank` fails when the checked-in file was
not made from the checked-in Vulkan bank, when a container is not signed, or when a pixel shader's
inputs are not where its family's vertex shaders leave them. `sh Tools/d3d12/bank_test.sh` makes a
pipeline state of every container on a Direct3D 12 device.

`sh Tools/d3d12/check.sh [core.dll]` runs every Direct3D 12 check: that one, the device core by
itself (`core_test.sh`), and a frame dump through the core with a headless Direct3D 12 frontend
(`d3d12host.sh`) - software and hardware rendering, a context loss, pipeline states made at load on
the second run, both versions of the hand-over and a temporal upscaler's inputs. In MSYS2 the
programs run on the machine's own Direct3D 12 (WARP without a GPU), which is how CI runs them;
elsewhere they are built with MinGW and run under wine on vkd3d-proton (`Tools/d3d12/env.sh`).

Custom texture scalers need a `.spv` sidecar beside each compute source. Run
`python3 Tools/CompileTextureShader.py path/to/scaler.glsl` for a single-pass
scaler, or add `--multipass` for each complete compute stage of a multipass
scaler. Recompile the sidecar when changing its source. Shipped scalers use the
bank directly. Missing sidecars produce a diagnostic and leave that scaler
unavailable, rather than invoking a runtime compiler.

Shader syntax unit tests invoke the external `glslangValidator` executable on
PATH; it is only a development dependency. Core builds do not need it.
`PPSSPPUnitTest all` additionally checks bank lookup, specialization, interface
variants and the absence of RelaxedPrecision in game shader modules.

`Tools/TestVulkanVertices.py`, `Tools/TestVulkanFragments.py` and
`Tools/TestVulkanDepal.py` compare the legacy and bank equations through offscreen
Vulkan compute wrappers. They require a host C++ compiler, glslc, spirv-val and
Vulkan headers/loader. Set `VK_ICD_FILENAMES` to a lavapipe ICD and
`LP_NUM_THREADS=4` for windowless software execution. The fragment test also
checks byte unpacking and bilinear palette filtering against independent oracles. These tests
check math; graphics pipelines, derivatives, multiview and game presentation
still need frontend tests.

Vulkan shader calculations use full precision to avoid extra host FP16 rounding.
Explicit GE depth truncation, lighting-power approximation, color-test rounding
and palette-channel reconstruction remain. Stereo eye offsets preserve their
float32 bits. CLUT8 extraction from RGBA recovers normalized bytes with 255.99;
the former 254.99 scale incorrectly decremented nonzero bytes.
`Tools/TestVulkanPacking.py` checks the shared color-packing fallback against
the Vulkan builtin for every byte at several fractional offsets. The fallback
rounds to nearest rather than truncating; exact half-way ties are excluded
because the GLSL packing specification leaves tie breaking unspecified.

## Delayed framebuffer readback

Only callers using `ReadbackMode::OLD_DATA_OK` can use cached pixels. OpenGL 3.2+
and GLES 3 use two pixel-pack buffers with zero-timeout fence checks; completed
copies reach the emulation thread through a bounded atomic mailbox. D3D11 uses two staging
textures and `D3D11_MAP_FLAG_DO_NOT_WAIT`. Each framebuffer keeps its own cache.
The first read of a rectangle fetches current pixels synchronously. Later reads
reuse the latest completed copy and skip a new submission if both slots are busy.
Current-data, depth/stencil and unsupported GL paths keep synchronous semantics.
GL allocation, fence or mapping failures fall back to synchronous reads.

Vulkan delayed staging keys include the framebuffer, rectangle and aspect.
Before submission, repeated delayed copies to the same staging buffer coalesce
to the last copy. Synchronous consumers remain ordering boundaries. A delayed
read with no framebuffer falls back to a synchronous backbuffer copy.

D3D9 reuses its system-memory readback surface across compatible requests.
For non-MSAA rectangles smaller than half the target, it first tries a GPU crop
into a reusable render target. Only the crop is downloaded. Unsupported crop or
download operations retry the original full-target path. The download still
blocks; this reduces transfer size, not the number of waits.

Set `PPSSPP_READBACK_STATS=1` before launching a frontend for per-context,
per-tag stdout summaries on shutdown for Vulkan, GL, D3D11 and D3D9. Normal operation
does not sample a timer or allocate statistics rows. `requested_bytes` counts
logical destination bytes; it does not imply a completed GPU transfer.
`blocking_requests` counts explicit BLOCK requests, excluding implicit bootstrap
or fallback stalls. `elapsed_ms` includes host waiting, conversion and copying,
not isolated GPU execution time. `coalesced` counts removed Vulkan copy steps.
`download_attempt_bytes` is tracked for D3D9 color downloads only, including
failed attempts; zero on other backends means untracked. Caller tags distinguish
first-frame, compatibility, full framebuffer and block-transfer reads where the
shared path forwards them. `PPSSPPUnitTest VulkanReadbackPlan` checks queue
coalescing boundaries and independent rectangle/aspect cache keys.

On Windows, `PPSSPPUnitTest D3D11Readback D3D9Readback GLReadback` exercises the
native backends without showing a game window. The D3D11 check uses WARP; the D3D9
and desktop GL checks require a driver. Their device-unavailable cases report a
skip. The tests cover delayed/current results, rectangle changes, padded rows,
format conversion, depth/stencil staging, PBO publication and resource cleanup.
No savestate layout or shader cache key changes are involved.

## Deferred FMV readback

The experimental frontend H.264 interface supports version 2. Its version-1
prefix and eager callbacks remain compatible, and the core retries a version-1
query on older frontends. Extended decode/drain calls can return metadata with
deferred CPU planes; get_frame performs the existing GPU readback once, only
when those pixels are needed. It may synchronize with the decoder. All output
expires on the next decode/drain/close call.

PSMF catch-up and seeking discard output without downloading it. Reference
pictures still decode normally. A busy backend retains the same access unit
and timestamp for a later HLE call; catch-up and seek loops yield rather than
polling or consuming new input. One extra pending-output GPU slot is reserved
when supported. Backends without that capacity retain eager hardware readback.

Displayed frames still become CPU planes, convert to PSP pixels and enter guest
memory. This does not make displayed FMVs zero-copy. A GPU-resident display path
also needs guest-memory coherency and texture/display integration.

`PPSSPPUnitTest DeferredVideoDecode` checks materialization, legacy fallback,
readback failures and PSMF retry/discard behavior. In RetroArch, run
`python3 tools/test_video_decode_interface.py --sanitize` for real callback,
version-1 allocation-canary and version-2 backpressure checks; the standalone
rh264 hardware sample also verifies readback counts and reference ordering.
