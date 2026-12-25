#!/usr/bin/env python3
"""Regenerate the deko3d shader banks from Vulkan's.

Every vertex and fragment module of Common/GPU/Vulkan/BuiltinShaders.inl becomes
DKSH, the GPU's own code, for each of the two consoles: Common/GPU/Deko3D/dksh1.inl
for the Switch by uam (github.com/devkitPro/uam) and dksh2.inl for the Switch 2,
whose GPU has other code, by uam2 (github.com/ouncebrew/uam2). The compilers are
given the GLSL that the bank keeps beside each module, with only the declarations
put as deko3d has them: no descriptor sets, the specialization constants the words
of a uniform block at binding 2 (Common/GPU/D3D12/D3D12ShaderBank.h numbers them),
and a vertex shader's y turned, deko3d's clip space going up where Vulkan's goes
down. Stereo (multiview) modules, those that write stencil and the compute modules
have no deko3d form: nothing asks for them there.

UAM and UAM2 name the compilers, else those of $DEVKITPRO/tools/bin or the path;
Tools/deko3d/build_uam.sh builds the uam the bank was made with. Without a compiler
its console's bank is left as it is. Needs the zstd tool. Only needed after the
Vulkan bank changes: core builds use the checked-in files.

  --check   writes nothing: fails unless both banks are of the Vulkan bank there is,
            and, where there is the compiler, what that makes of it
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
BANK = ROOT / "Common/GPU/Vulkan/BuiltinShaders.inl"
OUTPUT = ROOT / "Common/GPU/Deko3D"
CONSOLES = [("UAM", "uam", "dksh1.inl"), ("UAM2", "uam2", "dksh2.inl")]
VERTEX, FRAGMENT = 1, 16


def vulkan_bank():
    """The CRC-32 of the Vulkan bank's packed modules, and (stage, GLSL) of each."""
    text = BANK.read_text(encoding="utf-8")
    crc = 0
    for match in re.finditer(r"static const uint8_t builtin_(\d+)\[\] = \{(.*?)\};", text, re.S):
        crc = zlib.crc32(bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})", match.group(2))), crc)
    table = text[text.index("static const BuiltinShader builtinShaders[]"):]
    modules = []
    for match in re.finditer(r"\{ (\d+),\n(.*?)\n builtin_\d+, sizeof", table, re.S):
        literals = re.findall(r'"(?:[^"\\]|\\.)*"', match.group(2))
        modules.append((int(match.group(1)), "".join(json.loads(s) for s in literals).replace("\r\n", "\n")))
    if not modules or len(modules) != len(re.findall(r"static const uint8_t builtin_\d+\[\]", text)):
        raise RuntimeError("Vulkan bank layout changed; update this tool")
    return crc, modules


def spec_word(spec):
    for first, last, word in ((100, 107, 0), (200, 203, 8), (210, 213, 8), (220, 223, 12)):
        if first <= spec <= last:
            return word + spec - first
    raise RuntimeError("No word for specialization constant %d" % spec)


def deko3d_glsl(stage, source):
    """The text the compilers are given, or None for a module with no deko3d form."""
    if stage not in (VERTEX, FRAGMENT) or "GL_EXT_multiview" in source or "gl_FragStencilRefARB" in source:
        return None
    head = "#version 460\n"
    specs = [int(s) for s in re.findall(r"layout\(constant_id = (\d+)\)", source)]
    if specs:
        head += "layout(std140, binding = 2) uniform PspSpec { uvec4 psp_spec[4]; };\n"
        for spec in specs:
            word = spec_word(spec)
            head += "#define psp_spec_%d psp_spec[%d].%s\n" % (spec, word // 4, "xyzw"[word % 4])
        source = re.sub(r"layout\(constant_id = \d+\) const uint psp_spec_\d+ = \d+u;\n", "", source)
    if "set = 1" in source or "push_constant" in source or "constant_id" in source:
        raise RuntimeError("A declaration this tool does not know")
    source = re.sub(r"#version .*\n", "", source)
    source = re.sub(r"#extension .*\n", "", source)
    source = source.replace("set = 0, binding", "binding").replace("gl_VertexIndex", "gl_VertexID")
    if stage == VERTEX:
        # (uam2 refuses a precision between an output's qualifiers)
        source = re.sub(r"\bout highp\b", "out", source).replace("highp out", "out")
        source, mains = re.subn(r"void main\(\)", "void psp_main()", source)
        if mains != 1:
            raise RuntimeError("A vertex shader without its main")
        source += "\nvoid main() {\n\tpsp_main();\n\tgl_Position.y = -gl_Position.y;\n}\n"
    return head + source


def reads(stage, source):
    """A fragment shader's texture bindings that are arrays (of one layer), a bit each; and
    how many distances a vertex shader clips by, and culls by in the high four bits."""
    if stage == FRAGMENT:
        return sum(1 << int(b) for b in re.findall(r"binding = (\d+)\) uniform sampler2DArray", source))
    if stage != VERTEX:
        return 0
    clip, cull = (max([int(i) + 1 for i in re.findall(r"gl_%sDistance\[(\d+)\]" % kind, source)] or [0])
                  for kind in ("Clip", "Cull"))
    return clip | cull << 4


def compiler(variable, name):
    path = os.environ.get(variable)
    if path:
        return path
    kit = Path(os.environ.get("DEVKITPRO", "/opt/devkitpro")) / "tools/bin" / name
    return str(kit) if kit.exists() else shutil.which(name)


def compile_all(uam, modules, folder):
    def one(item):
        index, (stage, source) = item
        glsl = deko3d_glsl(stage, source)
        if glsl is None:
            return None
        text, out = folder / ("%03d.glsl" % index), folder / ("%03d.dksh" % index)
        text.write_text(glsl)
        run = subprocess.run([uam, "-s", "vert" if stage == VERTEX else "frag", "-o", str(out), str(text)],
                             capture_output=True, text=True)
        if run.returncode or not out.exists():
            raise RuntimeError("%s, module %d: %s" % (uam, index, run.stdout + run.stderr))
        return out.read_bytes()
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        return list(pool.map(one, enumerate(modules)))


def bank_text(crc, modules, blobs, folder):
    offsets, packed = [], b""
    for blob in blobs:
        offsets.append((len(packed), len(blob)) if blob else (0, 0))
        if blob:
            packed += blob + b"\0" * (-len(blob) % 256)
    (folder / "bank.bin").write_bytes(packed)
    subprocess.run(["zstd", "-q", "-f", "-19", "--no-check", folder / "bank.bin", "-o", folder / "bank.zst"], check=True)
    frame = (folder / "bank.zst").read_bytes()
    lines = ["/* Generated by Tools/BuildDeko3DShaderBank.py. Do not edit. */", "",
             "#define DKSH_BANK_ENTRIES %d" % len(modules),
             "#define DKSH_BANK_BYTES %d" % len(packed),
             "/* The CRC-32 of the Vulkan bank's packed modules this was made from. */",
             "#define DKSH_BANK_SOURCE_CRC 0x%08xu" % crc,
             "/* ...and of the unpacked bank. */",
             "#define DKSH_BANK_CRC 0x%08xu" % zlib.crc32(packed), "",
             "/* Where each module's DKSH is in the unpacked bank, and its size: 0 for a",
             " * module with none. In the order of the Vulkan bank. */",
             "static const uint32_t dksh_bank_blobs[DKSH_BANK_ENTRIES][2] = {"]
    for i in range(0, len(offsets), 6):
        lines.append("\t" + " ".join("{%d,%d}," % pair for pair in offsets[i:i + 6]))
    lines += ["};", "", "/* The modules' stages. */", "static const uint8_t dksh_bank_stages[DKSH_BANK_ENTRIES] = {"]
    for i in range(0, len(modules), 24):
        lines.append("\t" + ",".join("%d" % stage for stage, _ in modules[i:i + 24]) + ",")
    lines += ["};", "", "/* A pixel shader's texture bindings that are arrays (of one layer), a bit each; how",
              " * many distances a vertex shader clips by, and culls by in the high four bits. */",
              "static const uint8_t dksh_bank_bits[DKSH_BANK_ENTRIES] = {"]
    bits = [reads(stage, source) for stage, source in modules]
    for i in range(0, len(bits), 24):
        lines.append("\t" + ",".join("%d" % b for b in bits[i:i + 24]) + ",")
    lines += ["};", "", "/* One zstd frame. */", "static const uint8_t dksh_bank_frame[%d] = {" % len(frame)]
    for i in range(0, len(frame), 24):
        lines.append("\t" + ",".join("%d" % b for b in frame[i:i + 24]) + ",")
    lines += ["};", ""]
    return "\n".join(lines), zlib.crc32(packed)


def define(text, name):
    match = re.search(r"#define %s (\w+)" % name, text)
    return int(match.group(1).rstrip("u"), 0) if match else None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    crc, modules = vulkan_bank()
    failed = False
    for variable, name, output in CONSOLES:
        path = OUTPUT / output
        there = path.read_text() if path.exists() else ""
        uam = compiler(variable, name)
        if args.check and define(there, "DKSH_BANK_SOURCE_CRC") != crc:
            print("%s is not of the Vulkan shader bank there is: run Tools/BuildDeko3DShaderBank.py" % output)
            failed = True
            continue
        if not uam:
            print("%s: no %s: %s" % (output, name, "only its source checked" if args.check else "left as it is"))
            continue
        with tempfile.TemporaryDirectory(prefix="psp-dksh-") as folder:
            blobs = compile_all(uam, modules, Path(folder))
            text, packed_crc = bank_text(crc, modules, blobs, Path(folder))
        count = sum(1 for blob in blobs if blob)
        if args.check:
            same = define(there, "DKSH_BANK_CRC") == packed_crc
            print("%s: %d shaders, %s" % (output, count, "as the compiler makes them" if same else "NOT WHAT THE COMPILER MAKES"))
            failed = failed or not same
        else:
            path.write_text(text)
            print("%s: %d shaders of %d modules, %d bytes" % (output, count, len(modules), len(text)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
