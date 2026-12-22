#!/usr/bin/env python3
"""Regenerate the Direct3D 12 shader bank from Vulkan's.

Every module of Common/GPU/Vulkan/BuiltinShaders.inl becomes DXIL with no HLSL:
its entry point is inlined (spirv-opt), its specialization constants are turned
into reads of a constant block (Tools/d3d12/spv_lower.c), and Mesa's spirv2dxil
(Tools/d3d12/build_mesa.sh) translates it. Direct3D links a vertex and a pixel
shader register for register, so a pixel shader is translated beside a vertex
shader of its family, and a vertex shader once for each set of outputs the
family's pixel shaders read. The containers are signed (Tools/d3d12/dxil_sign.c)
and packed into one zstd frame in Common/GPU/D3D12/D3D12ShaderBank.inl.
Stereo (multiview) modules have no Direct3D 12 form and are left out.

Requires a C compiler, spirv-opt, spirv-val, the zstd tool and what
build_mesa.sh needs; SPIRV2DXIL=<path> uses a spirv2dxil already built. Only
needed after the Vulkan bank changes: core builds use the checked-in file, and
PPSSPPUnitTest checks it against the Vulkan bank.
"""
import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
BANK = ROOT / "Common/GPU/Vulkan/BuiltinShaders.inl"
OUTPUT = ROOT / "Common/GPU/D3D12/D3D12ShaderBank.inl"
TOOLS = ROOT / "Tools/d3d12"
STAGES = {1: "vertex", 16: "fragment", 32: "compute"}
CAPABILITY_MULTIVIEW = 4439


def run(*args):
    subprocess.run([str(a) for a in args], check=True, stdout=subprocess.DEVNULL)


def vulkan_bank():
    """The CRC-32 of the Vulkan bank's packed modules, and the modules in the order of
    builtinShaders[]: (stage, words)."""
    text = BANK.read_text(encoding="utf-8")
    arrays = {}
    for match in re.finditer(r"static const uint8_t builtin_(\d+)\[\] = \{(.*?)\};", text, re.S):
        arrays[int(match.group(1))] = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})", match.group(2)))
    table = text[text.index("static const BuiltinShader builtinShaders[]"):]
    entries = re.findall(r"\{ (\d+),\n.*?\n builtin_(\d+), sizeof", table, re.S)
    if len(entries) != len(arrays):
        raise RuntimeError("Vulkan bank layout changed; update this tool")
    crc = 0
    modules = []
    for index, (stage, array) in enumerate(entries):
        if int(array) != index:
            raise RuntimeError("Vulkan bank order changed; update this tool")
        crc = zlib.crc32(arrays[index], crc)
        modules.append((int(stage), zlib.decompress(arrays[index], wbits=-15)))
    return crc, modules


def interface(path):
    """A lowered module's capabilities, and its inputs and outputs by location:
    (component count, whether the entry point uses it)."""
    data = path.read_bytes()
    words = struct.unpack("<%dI" % (len(data) // 4), data)
    types, pointers, locations, variables = {}, {}, {}, {}
    capabilities, used, in_function = set(), set(), False
    pos = 5
    while pos < len(words):
        count, opcode = words[pos] >> 16, words[pos] & 0xffff
        if not count:
            raise RuntimeError("Malformed SPIR-V")
        if opcode == 17:
            capabilities.add(words[pos + 1])
        elif opcode == 71 and words[pos + 2] == 30:
            locations[words[pos + 1]] = words[pos + 3]
        elif opcode in (21, 22):
            types[words[pos + 1]] = 1
        elif opcode == 23:
            types[words[pos + 1]] = words[pos + 3]
        elif opcode == 32:
            pointers[words[pos + 1]] = words[pos + 3]
        elif opcode == 59 and not in_function:
            variables[words[pos + 2]] = (words[pos + 1], words[pos + 3])
        elif opcode == 54:
            in_function = True
        elif in_function:
            used.update(words[pos + 1:pos + count])
        pos += count
    inputs, outputs = {}, {}
    for variable, (pointer, storage) in variables.items():
        if variable in locations and storage in (1, 3):
            entry = (types.get(pointers[pointer], 0), variable in used)
            (inputs if storage == 1 else outputs)[locations[variable]] = entry
    return capabilities, inputs, outputs


def signature(container, part_name):
    """(semantic, index, register, mask) of a container's input or output elements."""
    count = struct.unpack_from("<I", container, 28)[0]
    for i in range(count):
        offset = struct.unpack_from("<I", container, 32 + 4 * i)[0]
        if container[offset:offset + 4] != part_name:
            continue
        part = container[offset + 8:offset + 8 + struct.unpack_from("<I", container, offset + 4)[0]]
        elements = []
        for k in range(struct.unpack_from("<I", part, 0)[0]):
            _, name, index, _, _, register, mask = struct.unpack_from("<IIIIIIB", part, 8 + k * 32)
            elements.append((part[name:part.index(b"\0", name)].decode(), index, register, mask))
        return elements
    return []


def generate(args):
    with tempfile.TemporaryDirectory(prefix="psp-d3d12-shaders-") as folder:
        tmp = Path(args.work_dir) if args.work_dir else Path(folder)
        tmp.mkdir(parents=True, exist_ok=True)
        flags = ["-std=c89", "-pedantic", "-Wall", "-Wno-long-long", "-Wno-unused-function", "-O2"]
        run(args.cc, *flags, "-o", tmp / "spv_lower", TOOLS / "spv_lower.c")
        run(args.cc, *flags, "-o", tmp / "dxil_sign", TOOLS / "dxil_sign.c")
        spirv2dxil = os.environ.get("SPIRV2DXIL") or subprocess.run(
            ["sh", str(TOOLS / "build_mesa.sh")], check=True, capture_output=True, text=True).stdout.strip()

        # Lowered modules, and what each takes from or gives to the other stage.
        modules = []
        source_crc, source = vulkan_bank()
        for index, (stage, raw) in enumerate(source):
            base = tmp / ("%03d" % index)
            module = {"stage": stage, "spv": Path(str(base) + ".spv"), "blobs": [], "masks": [], "family": 0}
            modules.append(module)
            Path(str(base) + ".raw.spv").write_bytes(raw)
            run(args.spirv_opt, "--merge-return", "--inline-entry-points-exhaustive", "--eliminate-dead-functions",
                str(base) + ".raw.spv", "-o", str(base) + ".in.spv")
            run(tmp / "spv_lower", str(base) + ".in.spv", module["spv"], str(base) + ".spec")
            run(args.spirv_val, "--target-env", "vulkan1.0", module["spv"])
            capabilities, inputs, outputs = interface(module["spv"])
            module["stereo"] = CAPABILITY_MULTIVIEW in capabilities
            if stage == 16:
                module["declared"] = tuple(sorted((loc, n) for loc, (n, _) in inputs.items()))
                module["mask"] = sum(1 << loc for loc, (_, use) in inputs.items() if use)
            elif stage == 1:
                module["declared"] = tuple(sorted((loc, n) for loc, (n, _) in outputs.items()))
            if any(loc > 7 for loc, _ in module.get("declared", ())):
                raise RuntimeError("A location past 7: the bank's masks are bytes")

        def translate(*stages):
            command = [spirv2dxil, "--yflip"]
            for name, source, output in stages:
                command += ["-s", name, "-o", output, source]
            run(*command)

        # A family: the vertex shaders that write the same locations, and the pixel
        # shaders that declare them.
        families = []
        for module in modules:
            if module["stage"] in (1, 16) and not module["stereo"]:
                if module["declared"] not in families:
                    families.append(module["declared"])
                module["family"] = families.index(module["declared"]) + 1
        blobs = []

        def add(path):
            run(tmp / "dxil_sign", path)
            blobs.append(Path(path).read_bytes())
            return len(blobs) - 1

        scratch = tmp / "other.dxil"
        for number, declared in enumerate(families, 1):
            vertex = [m for m in modules if m["stage"] == 1 and m["family"] == number]
            pixel = [m for m in modules if m["stage"] == 16 and m["family"] == number]
            if not vertex or not pixel:
                raise RuntimeError("A shader family with one stage only: %r" % (declared,))
            for module in pixel:
                out = str(module["spv"]) + ".dxil"
                translate(("vertex", vertex[0]["spv"], scratch), ("fragment", module["spv"], out))
                module["blobs"].append(add(out))
                module["masks"].append(module["mask"])
            masks = sorted({m["mask"] for m in pixel})
            if len(masks) > 2:
                raise RuntimeError("More than two sets of outputs read in a family; update the bank layout")
            for module in vertex:
                for mask in masks:
                    out = "%s.%02x.dxil" % (module["spv"], mask)
                    reader = next(m for m in pixel if m["mask"] == mask)
                    translate(("vertex", module["spv"], out), ("fragment", reader["spv"], scratch))
                    module["blobs"].append(add(out))
                    module["masks"].append(mask)
        for module in modules:
            if module["stage"] == 32:
                out = str(module["spv"]) + ".dxil"
                run(spirv2dxil, "-s", "compute", "-o", out, module["spv"])
                module["blobs"].append(add(out))
                module["masks"].append(0)

        # Every pixel shader's inputs must sit where every vertex shader of its
        # family, translated for what it reads, leaves them.
        checked = 0
        for pixel in (m for m in modules if m["stage"] == 16 and m["blobs"]):
            wanted = signature(blobs[pixel["blobs"][0]], b"ISG1")
            for vertex in (m for m in modules if m["stage"] == 1 and m["family"] == pixel["family"]):
                given = {(name, index): (register, mask) for name, index, register, mask in
                         signature(blobs[vertex["blobs"][vertex["masks"].index(pixel["mask"])]], b"OSG1")}
                for name, index, register, mask in wanted:
                    if given.get((name, index), (None, 0))[0] != register or mask & ~given[(name, index)][1]:
                        raise RuntimeError("Vertex and pixel shader signatures disagree")
                checked += 1

        offsets, packed = [], b""
        for blob in blobs:
            offsets.append((len(packed), len(blob)))
            packed += blob + b"\0" * (-len(blob) % 4)
        (tmp / "bank.bin").write_bytes(packed)
        run("zstd", "-q", "-f", "-19", "--no-check", tmp / "bank.bin", "-o", tmp / "bank.zst")
        frame = (tmp / "bank.zst").read_bytes()

        lines = ["/* Generated by Tools/BuildD3D12ShaderBank.py. Do not edit. */", "",
                 "#define D3D12_BANK_ENTRIES %d" % len(modules),
                 "#define D3D12_BANK_BLOBS %d" % len(blobs),
                 "#define D3D12_BANK_BYTES %d" % len(packed),
                 "/* The CRC-32 of the Vulkan bank's packed modules this was made from. */",
                 "#define D3D12_BANK_SOURCE_CRC 0x%08xu" % source_crc, "",
                 "/* Where each container is in the unpacked bank, and its size. */",
                 "static const uint32_t d3d12_bank_blobs[D3D12_BANK_BLOBS][2] = {"]
        for i in range(0, len(offsets), 6):
            lines.append("\t" + " ".join("{%d,%d}," % pair for pair in offsets[i:i + 6]))
        lines += ["};", "",
                  "/* One for each module of the Vulkan bank, in its order: { containers, the",
                  " * outputs each was translated for (a pixel shader: the inputs it reads), as bits",
                  " * by location, how many containers, stage, family }. */",
                  "static const d3d12_bank_entry_t d3d12_bank_entries[D3D12_BANK_ENTRIES] = {"]
        for module in modules:
            ids = module["blobs"] + [0] * (2 - len(module["blobs"]))
            masks = module["masks"] + [0] * (2 - len(module["masks"]))
            lines.append("\t{{%d,%d},{%d,%d},%d,%d,%d}," % (ids[0], ids[1], masks[0], masks[1],
                                                         len(module["blobs"]), module["stage"], module["family"]))
        lines += ["};", "", "/* The containers, one zstd frame. */",
                  "static const uint8_t d3d12_bank_frame[%d] = {" % len(frame)]
        for i in range(0, len(frame), 24):
            lines.append("\t" + ",".join("%d" % b for b in frame[i:i + 24]) + ",")
        lines += ["};", ""]
        OUTPUT.parent.mkdir(parents=True, exist_ok=True)
        OUTPUT.write_bytes("\n".join(lines).encode())
        print("Packed %d DXIL containers for %d of %d modules (%d bytes, %d packed); %d vertex/pixel links checked"
              % (len(blobs), sum(1 for m in modules if m["blobs"]), len(modules), len(packed), len(frame), checked))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--spirv-opt", default="spirv-opt")
    parser.add_argument("--spirv-val", default="spirv-val")
    parser.add_argument("--work-dir", help="Keep the intermediate files for diagnosis")
    generate(parser.parse_args())
