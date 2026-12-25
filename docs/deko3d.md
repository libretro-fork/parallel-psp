# deko3d

The hardware renderer of the Nintendo Switch (deko3d) and the Switch 2 (drako3d,
which has the same API). RetroArch's deko3d driver gives the core its device and
shows its pictures (`libretro_deko3d.h`). Core option: Backend, `deko3d`.

**Nothing here has run on a console yet.**

## Parts

| Where | What |
|---|---|
| `GPU/D3D12/*.cpp`, `Common/GPU/D3D12/thin3d_d3d12.cpp`, `libretro/LibretroD3D12Context.cpp` | The Direct3D 12 renderer, shared as it is. `HAVE_DEKO3D` picks what it runs on |
| `Common/GPU/Deko3D/psp_deko3d.c` | The device core: `psp_d3d12.h` on deko3d. C89 |
| `Common/GPU/Deko3D/dksh_bank.c`, `dksh1.inl`, `dksh2.inl` | The shader bank: `D3D12ShaderBank.h`, as DKSH |
| `Tools/BuildDeko3DShaderBank.py` | Makes the banks |
| `Tools/deko3d/` | The checks |

A build has the Switch's shaders or the Switch 2's, never both: the GPUs have
different machine code. All 199 are in the GPU's memory once the context is up.
There are no pipeline states to make, so no draw is held and there is no cache file.

## Building

    make -C libretro platform=libnx
    make -C libretro platform=libounce
    make -C libretro platform=libounce HAVE_DYNAMIC=1

The first two make an archive for a RetroArch linked with one core, the last the
`.nro` for one with dynamic cores. The deko3d library is the frontend's: the core
has weak references to it, and with a frontend that lacks it uses the software
renderer. There is no OpenGL or Vulkan renderer on these consoles.

## Shader banks

Made from the GLSL in the Vulkan bank, so after that changes:

    UAM=$(sh Tools/deko3d/build_uam.sh) UAM2=<uam2> python3 Tools/BuildDeko3DShaderBank.py

`--check` fails if the banks are of another Vulkan bank. Specialization constants
are words of a uniform block, as in the DXIL bank.

## What deko3d does otherwise

- Its release library ends the process on an error. Memory is allocated by the core
  and handed over, and room for a command is made sure of before it is recorded.
- It has all eight clip distances on, whatever the shader writes, and treats cull
  distances as clip distances. The device core sets both registers (0x1510, 0x1940)
  for each shader.
- deko3d 0.5.0 gives alpha the colour's destination factor. The register (0x1e18) is
  written again after it. The Switch only.
- `dkCmdBufClear()` loses all but the last pieces of a long list: a list is given to
  the GPU after 48 of them.
- The picture handed over stays the frontend's until its sync index comes round. On a
  change of size the old pictures are kept until then, and the context is not made anew.

## Checks

    make -C libretro HAVE_DEKO3D=1 DEKO3D_INCLUDE="$PWD/Tools/deko3d/include"
    sh Tools/deko3d/check.sh

On Linux, with no console: a stand-in for the library that runs the Switch's machine
code (`gm20b.c`) and counts what the API, the GPU or the frontend's interface does
not allow. `dk_host` draws any frame dump. Nothing runs the Switch 2's code.

## Memory

`Common/SwitchMemory.c` has what the system must be asked for.

- Code is written at one address and run at another, and has to be published before it
  is run: the Switch 2's loader copies it. `FlushIcacheSection()` does that. Without
  memory for code the core uses the IR interpreter.
- The guest's memory is mapped at each of its mirrors, in 4 GB of reserved addresses.
  That takes system calls that not every loader gives a program. Without them no content
  loads, and the log says so.

`sh Tools/switchmem/run.sh` checks both on Linux, on a system of its own, and with a
core for 64-bit ARM runs the pspautotests programs through the recompiler on it.

## Not there

- A temporal upscaler's inputs: RetroArch's deko3d driver has no such interface.
- Compressed depth.
