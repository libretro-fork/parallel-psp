#!/usr/bin/env python3
"""Regenerate Vulkan's fixed shader bank using the core's own generators.

Requires a host C compiler, glslc and spirv-val. These tools are only needed
for regeneration, never to build or run a core using the checked-in bank.
Those that are in it stay as they are, unless --all: so --check needs no glslc.
Game shaders and custom texture shaders are not covered by this bank.
Shipped texture-scaling shaders are compiled from defaultshaders.ini.
"""
import argparse
import configparser
import contextlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import zlib

from CompileTextureShader import upload_wrapper

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "Common/GPU/Vulkan/BuiltinShaders.inl"


# What writes the shaders, as the core has it. A program that includes DUMP_PRELUDE is linked with it.
GENERATORS = [
    "Common/GPU/PresetShaders.c", "Common/GPU/Shader.c", "Common/GPU/ShaderWriter.c",
    "GPU/Common/DepalettizeShaderCommon.c", "GPU/Common/Draw2DShaders.c", "GPU/Common/ShaderUniforms.c",
    "GPU/Vulkan/SpecializedShaders.c",
    "libretro/libretro-common/compat/compat_strl.c",
]

DUMP_PRELUDE = r'''#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Common/GPU/GPUBugs.h"
#include "Common/GPU/PresetShaders.h"
#include "Common/GPU/ShaderWriter.h"
#include "GPU/Common/DepalettizeShaderCommon.h"
#include "GPU/Common/Draw2DShaders.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Vulkan/SpecializedShaders.h"

static const char *directory;
static char code[32768];
static ShaderLanguageDesc language;

/* Writes text to the file that the format names. */
static void emit(const char *text, const char *format, ...)
{
	char path[4096];
	size_t len;
	va_list args;
	FILE *f;

	snprintf(path, sizeof(path), "%s/", directory);
	len = strlen(path);
	va_start(args, format);
	vsnprintf(path + len, sizeof(path) - len, format, args);
	va_end(args);
	f = fopen(path, "wb");
	if (!f || fputs(text, f) < 0 || fclose(f) != 0)
		abort();
}

static void begin(shader_writer_t *w, ShaderStage stage, int stereo)
{
	shader_writer_init(w, code, &language, stage, NULL, 0, stereo ? SHADER_WRITER_FS_AUTO_STEREO : 0);
}

/* What the generators need of the rest of the core */
bool should_log_n_times(const char *identifier, int n) { (void)identifier; (void)n; return false; }
const char *GeBufferFormatToString(GEBufferFormat fmt) { (void)fmt; return ""; }
'''

DUMP_MAIN = r'''
int main(int argc, char **argv)
{
	static void (* const copies[])(shader_writer_t *, Draw2DPipelineInfo *) = {
		GenerateDraw2DCopyColorFs, GenerateDraw2DCopyColorRect2LinFs, GenerateDraw2DCopyDepthFs,
		GenerateDraw2DEncodeDepthFs, GenerateDraw2D565ToDepthFs, GenerateDraw2D565ToDepthDeswizzleFs,
	};
	static const char * const multiview = "#extension GL_EXT_multiview : enable";
	shader_writer_t w;
	Draw2DPipelineInfo info;
	int i, j, stereo, variant;

	if (argc != 2)
		return 2;
	directory = argv[1];
	shader_language_init(&language, GLSL_VULKAN);

	for (i = 0; i < VS_MAX_PRESET; i++)
		for (j = 0; j < 2; j++)
		{
			GeneratePresetVs(code, &language, (VertexShaderPreset)i, j);
			emit(code, "preset_%d_%d.vert", i, j);
		}
	for (i = 0; i < FS_MAX_PRESET; i++)
	{
		GeneratePresetFs(code, &language, (FragmentShaderPreset)i);
		emit(code, "preset_%d.frag", i);
	}

	begin(&w, SHADER_STAGE_VERTEX, 0);
	GenerateDepthDownloadVs(&w);
	emit(code, "depth_dl.vert");
	begin(&w, SHADER_STAGE_FRAGMENT, 0);
	GenerateDepthDownloadFs(&w);
	emit(code, "depth_dl.frag");

	GenerateStencilVs(code, &language);
	emit(code, "stencil.vert");
	for (variant = 0; variant < 4; variant++)
	{
		GenerateStencilFs(code, &language, variant & 1 ? GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_MALI : 0, (variant & 2) != 0);
		emit(code, "stencil_%d.frag", variant);
	}

	for (i = 0; i < 4; i++)
		for (j = 0; j < 4; j++)
			for (stereo = 0; stereo < 2; stereo++)
			{
				if (i == j)
					continue;
				begin(&w, SHADER_STAGE_FRAGMENT, stereo);
				GenerateReinterpretFragmentShader(&w, (GEBufferFormat)i, (GEBufferFormat)j, &info);
				emit(code, "reinterpret_%d_%d_%d.frag", i, j, stereo);
			}

	/* i: the kind of texture, j: with a palette */
	for (i = 0; i < 4; i++)
		for (j = 0; j < 2; j++)
		{
			if (j && (i == 0 || i == 2))
				continue;
			for (variant = 0; variant < 16; variant++)
			{
				int depth;

				for (depth = 0; depth < 3; depth++)
				{
					begin(&w, SHADER_STAGE_FRAGMENT, variant & 4);
					WriteGameVulkanFragmentShader(&w, i, j, (variant & 1) != 0, (variant & 2) != 0,
						(variant & 4) != 0, (variant & 8) != 0, depth, 0, 0, 0);
					emit(code, "game_%d_%d_%d_%d.frag", i, j, variant, depth);
				}
			}
		}
	for (variant = 0; variant < 16; variant++)
	{
		shader_writer_init(&w, code, &language, SHADER_STAGE_VERTEX, &multiview, variant & 8 ? 1 : 0, 0);
		WriteHardwareVulkanVertexShader(&w, (variant & 1) != 0, (variant & 2) != 0, (variant & 4) != 0, (variant & 8) != 0, 0, 0, 0, 0);
		emit(code, "hardware_%d.vert", variant);

		begin(&w, SHADER_STAGE_VERTEX, 0);
		WriteSoftwareVulkanVertexShader(&w, (variant & 1) != 0, (variant & 2) != 0, (variant & 4) != 0, (variant & 8) != 0, 0);
		emit(code, "software_%d.vert", variant);
	}

	begin(&w, SHADER_STAGE_VERTEX, 0);
	GenerateDraw2DVS(&w);
	emit(code, "draw2d.vert");
	for (stereo = 0; stereo < 2; stereo++)
	{
		for (i = 0; i < 6; i++)
		{
			begin(&w, SHADER_STAGE_FRAGMENT, stereo);
			copies[i](&w, &info);
			emit(code, "draw2d_%d_%d.frag", i, stereo);
		}
		begin(&w, SHADER_STAGE_FRAGMENT, stereo);
		GenerateDepalFs(&w, DEPAL_565);
		emit(code, "depal_%d.frag", stereo);
	}
	return 0;
}
'''


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def dump(args, tmp, source, extra=()):
    """Builds the C program source with the core's generators, and runs it on the folder tmp."""
    (tmp / "dump.c").write_text(source, encoding="utf-8")
    exe = tmp / ("dump.exe" if os.name == "nt" else "dump")
    run(args.cc, "-std=gnu89", "-O2", "-ffunction-sections", "-fdata-sections", "-DNDEBUG", "-DMAX_LOGLEVEL=0",
        "-I" + str(ROOT), "-I" + str(ROOT / "libretro/libretro-common/include"), tmp / "dump.c",
        *[ROOT / name for name in GENERATORS], *extra, "-Wl,--gc-sections", "-lm", "-o", exe)
    run(exe, tmp)


def texture_sources():
    directory = ROOT / "assets/shaders"
    config = configparser.ConfigParser(interpolation=None, strict=False)
    config.read(directory / "defaultshaders.ini", encoding="utf-8")
    before, after = upload_wrapper()
    for section in config.values():
        if section.get("Type", "").lower() != "texture":
            continue
        files = [section[key] for key in ("Compute", "Compute2", "Compute3", "Compute4") if key in section]
        for filename in files:
            path = directory / filename
            if path.resolve().parent != directory.resolve():
                raise RuntimeError("Texture shader must be in assets/shaders")
            shader = path.read_text(encoding="utf-8")
            yield before + shader + after if len(files) == 1 else shader


SPEC_DEFAULT = re.compile(r"layout\(constant_id = (\d+)\) const uint psp_spec_(\d+) = (\d+)u;\n")


def canonical_source(source):
    seen = set()
    def zero(match):
        spec_id, name_id, value = map(int, match.groups())
        if spec_id != name_id or spec_id in seen or value > 0xffffffff:
            raise RuntimeError("Invalid specialization declaration")
        seen.add(spec_id)
        return "layout(constant_id = %d) const uint psp_spec_%d = 0u;\n" % (spec_id, spec_id)
    return SPEC_DEFAULT.sub(zero, source)


def specialization_words(words):
    # OpDecorate SpecId connects the API constant ID to the SPIR-V result ID.
    ids, constants, types = {}, {}, {}
    pos = 5
    while pos < len(words):
        count, opcode = words[pos] >> 16, words[pos] & 0xffff
        if not count or pos + count > len(words):
            raise RuntimeError("Malformed generated SPIR-V")
        if opcode == 71 and count == 4 and words[pos+2] == 1:
            ids[words[pos+1]] = words[pos+3]
        elif opcode == 21 and count == 4:
            types[words[pos+1]] = (words[pos+2], words[pos+3])
        elif opcode == 50 and count == 4:
            constants[words[pos+2]] = (words[pos+1], pos+3)
        pos += count
    result = []
    for result_id, spec_id in ids.items():
        type_id, offset = constants[result_id]
        if types.get(type_id) != (32, 0):
            raise RuntimeError("Only uint32 specialization defaults are supported")
        result.append((spec_id, offset))
    return sorted(result)


def xxh64(data):
    """XXH64 without a seed, what the core looks a source up by."""
    mask = 0xffffffffffffffff
    p1, p2, p3, p4, p5 = (0x9e3779b185ebca87, 0xc2b2ae3d27d4eb4f, 0x165667b19e3779f9, 0x85ebca77c2b2ae63, 0x27d4eb2f165667c5)
    def rotate(x, r):
        return ((x << r) | (x >> (64 - r))) & mask
    def mix(acc, lane):
        return rotate((acc + lane * p2) & mask, 31) * p1 & mask
    pos = len(data) // 32 * 32
    if pos:
        acc = [(p1 + p2) & mask, p2, 0, -p1 & mask]
        for i, lane in enumerate(struct.unpack("<%dQ" % (pos // 8), data[:pos])):
            acc[i & 3] = mix(acc[i & 3], lane)
        h = sum(rotate(a, r) for a, r in zip(acc, (1, 7, 12, 18))) & mask
        for a in acc:
            h = ((h ^ mix(0, a)) * p1 + p4) & mask
    else:
        h = p5
    h = (h + len(data)) & mask
    while pos + 8 <= len(data):
        h = (rotate(h ^ mix(0, struct.unpack_from("<Q", data, pos)[0]), 27) * p1 + p4) & mask
        pos += 8
    if pos + 4 <= len(data):
        h = (rotate(h ^ struct.unpack_from("<I", data, pos)[0] * p1 & mask, 23) * p2 + p3) & mask
        pos += 4
    for byte in data[pos:]:
        h = rotate(h ^ byte * p5 & mask, 11) * p1 & mask
    h = (h ^ h >> 33) * p2 & mask
    h = (h ^ h >> 29) * p3 & mask
    return h ^ h >> 32


def checked_in():
    """The SPIR-V of the bank there is, by stage and source."""
    text = OUTPUT.read_text(encoding="utf-8")
    arrays = {match.group(1): bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})", match.group(2)))
              for match in re.finditer(r"static const uint8_t builtin_(\d+)\[\] = \{(.*?)\};", text, re.S)}
    table = text[text.index("static const BuiltinShader builtinShaders[]"):]
    modules = {}
    for stage, source, array in re.findall(r"\{ (\d+),\n(.*?)\n builtin_(\d+), sizeof", table, re.S):
        literals = re.findall(r'"(?:[^"\\]|\\.)*"', source)
        modules[int(stage), "".join(json.loads(s) for s in literals)] = zlib.decompress(arrays[array], wbits=-15)
    return modules


def generate(args):
    before = checked_in() if OUTPUT.exists() else {}
    there = {} if args.all else before
    if args.work_dir:
        Path(args.work_dir).mkdir(parents=True, exist_ok=True)
    with (contextlib.nullcontext(args.work_dir) if args.work_dir else tempfile.TemporaryDirectory(prefix="psp-vulkan-shaders-")) as folder:
        tmp = Path(folder)
        dump(args, tmp, DUMP_PRELUDE + DUMP_MAIN)
        for i, shader in enumerate(texture_sources()):
            (tmp / ("texture_%02d.comp" % i)).write_text(shader, encoding="utf-8")
        entries = {}
        for source in sorted(tmp.glob("*.vert")) + sorted(tmp.glob("*.frag")) + sorted(tmp.glob("*.comp")):
            stage = {".vert": 1, ".frag": 16, ".comp": 32}[source.suffix]  # Vulkan stage bits.
            text = canonical_source(source.read_text(encoding="utf-8"))
            source.write_text(text, encoding="utf-8")
            key = stage, text
            if key in entries:
                continue
            data = there.get(key)
            if data is None:
                binary = tmp / "shader.spv"
                # Keep game arithmetic aligned with the runtime glslang path. An
                # additional offline optimization pass changes depth rounding near
                # quantization boundaries even when the GLSL equations are equal.
                optimization = "-O0" if source.name.startswith(("software_", "hardware_", "game_")) else "-O"
                run(args.glslc, "--target-env=vulkan1.0", optimization, source, "-o", binary)
                try:
                    run(args.spirv_val, "--target-env", "vulkan1.0", binary)
                except subprocess.CalledProcessError as error:
                    raise RuntimeError("Invalid SPIR-V generated for " + source.name) from error
                data = binary.read_bytes()
            words = struct.unpack("<%dI" % (len(data) // 4), data)
            entries[key] = (words, specialization_words(words))
        # New ones come last, so that the others keep their numbers and the diff is small.
        place = {key: i for i, key in enumerate(before)}
        entries = dict(sorted(entries.items(), key=lambda entry: place.get(entry[0], len(place))))
        lines = ["/* Generated by Tools/BuildVulkanShaderBank.py. Do not edit.",
                 " * Sources retain their original license notices embedded below. */", ""]
        for i, ((stage, source), (words, specs)) in enumerate(entries.items()):
            raw = struct.pack("<%dI" % len(words), *words)
            compressed = zlib.compress(raw, level=9, wbits=-15)
            lines.append("static const uint8_t builtin_%d[] = {" % i)
            for j in range(0, len(compressed), 16):
                lines.append("\t" + ", ".join("0x%02x" % b for b in compressed[j:j+16]) + ",")
            lines.append("};")
            if specs:
                lines.append("static const BuiltinSpecialization builtin_specs_%d[] = {" % i)
                lines.extend("\t{ %d, %d }," % pair for pair in specs)
                lines.append("};")
        lines.append("static const BuiltinShader builtinShaders[] = {")
        for i, ((stage, source), (words, specs)) in enumerate(entries.items()):
            # Keep individual literals small enough for MSVC as well as GCC.
            literal = "\n".join("\t" + json.dumps(source[k:k+2048], ensure_ascii=True)
                                for k in range(0, len(source), 2048))
            spec_array = "builtin_specs_%d" % i if specs else "NULL"
            data = source.encode()
            digest = xxh64(data)
            lines.append("{ %d,\nSOURCE(\n%s)\n 0x%08xu, 0x%08xu, %d,\n builtin_%d, sizeof(builtin_%d), %d, %s, %d }," % (
                stage, literal, digest >> 32, digest & 0xffffffff, len(data), i, i, len(words), spec_array, len(specs)))
        lines[-1] = lines[-1][:-1]
        lines.append("};\n")
        result = "\n".join(lines).encode()
        if args.check:
            if not OUTPUT.exists() or OUTPUT.read_bytes().replace(b"\r\n", b"\n") != result:
                raise SystemExit("Shader bank differs; regenerate it with the same toolchain")
        else:
            OUTPUT.write_bytes(result)
        print("Validated %d distinct precompiled Vulkan shaders" % len(entries))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--glslc", default="glslc")
    parser.add_argument("--spirv-val", default="spirv-val")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--all", action="store_true",
                        help="Compile the shaders whose source is in the bank already as well")
    parser.add_argument("--work-dir", help="Keep generated sources for diagnosis")
    generate(parser.parse_args())
