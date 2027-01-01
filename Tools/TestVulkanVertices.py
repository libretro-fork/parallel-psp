#!/usr/bin/env python3
# Copyright (c) 2012- PPSSPP Project.
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 2 of the License, or
# (at your option) any later version.
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
# GNU General Public License for more details.
# You should have received a copy of the GNU General Public License
# along with this program. If not, see <https://www.gnu.org/licenses/>.
"""Compare legacy and bank vertex equations on an offscreen Vulkan device.

Uses the production generators, wrapped in compute dispatches. Requires a host
C++ compiler, glslc, spirv-val and Vulkan. No game or desktop window is opened.
This checks vertex math separately from graphics pipeline interface validation.
"""
import argparse
import concurrent.futures
import contextlib
import importlib.util
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location("bank", ROOT / "Tools/BuildVulkanShaderBank.py")
bank = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bank)


GAME_GENERATORS = [ROOT / name for name in (
    "GPU/Common/VertexShaderGenerator.c", "GPU/Common/ShaderId.c", "GPU/Common/GPUStateUtils.c")]

DUMP_MAIN = r'''
#include "Common/GPU/OpenGL/GLFeatures.h"
#include "GPU/GPUState.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/VertexShaderGenerator.h"

/* What it needs of the rest of the core: nothing is set but the flags. */
GLExtensions gl_extensions;
GEState gstate;
GPUStateCache gstate_c;

static uint64_t next_random(uint64_t *random)
{
	*random ^= *random << 13;
	*random ^= *random >> 7;
	*random ^= *random << 17;
	return *random;
}

int main(int argc, char **argv)
{
	uint64_t random = 0x123456789abcdefULL;
	int count = 0;
	int hw, n, compiled;

	if (argc != 2)
		return 2;
	directory = argv[1];
	shader_language_init(&language, GLSL_VULKAN);
	for (hw = 0; hw < 2; hw++)
		for (n = 0; n < 128; n++)
		{
			VShaderID id = next_random(&random) & (((uint64_t)1 << 52) - 1);
			uint32_t bugs = 0;

			shader_id_set_bit(&id, VS_BIT_USE_HW_TRANSFORM, hw);
			shader_id_set_bit(&id, VS_BIT_IS_THROUGH, !hw && n % 3 == 0);
			/* Exercise each UV source with and without supplied vertex attributes. */
			shader_id_set_bits(&id, VS_BIT_UVGEN_MODE, 2, n % 4);
			shader_id_set_bits(&id, VS_BIT_UVPROJ_MODE, 2, (n / 4) % 4);
			gstate_c.useFlags_ = (n & 1 ? GPU_USE_CLIP_DISTANCE : 0) | (n & 2 ? GPU_USE_CULL_DISTANCE : 0) |
				(n & 4 ? GPU_ROUND_DEPTH_TO_16BIT : 0) | (n & 8 ? GPU_USE_PRE_ROTATION : 0) |
				(n & 16 ? GPU_USE_NONBUFFERED_FLIP : 0);
			if (n % 7 == 0)
				bugs |= GPU_BUG_BROKEN_NAN_IN_CONDITIONAL;
			if (n % 11 == 0)
				bugs |= GPU_BUG_MALI_CONSTANT_LOAD_BUG;
			if (n % 13 == 0)
				bugs |= GPU_BUG_BROKEN_FLAT_IN_SHADER;
			for (compiled = 0; compiled < 2; compiled++)
			{
				uint32_t attributes, flags;
				uint64_t uniforms;

				if (GenerateVertexShader(id, code, &language, bugs, &attributes, &uniforms, &flags, compiled))
					abort();
				emit(code, "case_%d_%s.vert", count, compiled ? "new" : "ref");
			}
			count++;
		}
	printf("%d vertex cases\n", count);
	return 0;
}
'''


def kernel(code):
    code = code.replace("#extension GL_EXT_multiview : enable", "")
    uniform_source = (ROOT / "GPU/Common/ShaderUniforms.c").read_text()
    uniform_source = uniform_source[uniform_source.index("void shader_write_base_uniforms("):uniform_source.index("static INLINE float quiet_nan")]
    members = re.findall(r'"((?:[^"\\]|\\.)*)\\n"', uniform_source)
    uniforms = "layout(std140, set=0, binding=0) uniform Vars {\n" + "\n".join(members) + "\n};"
    code = re.sub(r"layout\s*\(std140, set = 0, binding = 3\) uniform \w+\s*\{(.*?)\};", lambda m: uniforms, code, flags=re.S)
    code = re.sub(r"layout\s*\(std140, set = 0, binding = 4\) uniform \w+\s*\{(.*?)\};", "", code, flags=re.S)
    inputs = []

    def interface(match):
        direction, typename, name = match.groups()
        if direction == "in":
            inputs.append((typename, name))
        return typename + " " + name + ";"

    code = re.sub(r"layout\s*\(\s*location = \d+\)\s*(?:flat\s+)?(in|out)\s+(?:(?:highp|lowp|mediump)\s+)?(vec[234]|float) (\w+);", interface, code)
    code = code.replace("invariant gl_Position;", "")
    code = code.replace("gl_Position", "test_Position").replace("gl_ClipDistance", "test_Clip").replace("gl_CullDistance", "test_Cull")
    code = code.replace("gl_ViewIndex", "int(gl_GlobalInvocationID.x & 1u)")
    declarations = "vec4 test_Position; float test_Clip[3]; float test_Cull[2];\n"
    code = code.replace("void main() {", declarations + "void vertexMain() {", 1)
    original_zw = "v_zw" in code
    original_secondary = "v_color1" in code
    if not original_zw:
        code += "vec2 v_zw;\n"
    if not original_secondary:
        code += "vec3 v_color1;\n"
    # Don't compare varyings unused by the original interface.
    zw_read = "v_zw" if original_zw else "vec2(0.0)"
    secondary_read = "v_color1" if original_secondary else "vec3(0.0)"
    code += r'''
layout(local_size_x=8,local_size_y=8) in;
layout(std430,set=0,binding=3) buffer Output { vec4 pixels[]; } result;
void main() {
 uint x=gl_GlobalInvocationID.x, y=gl_GlobalInvocationID.y;
 float a=float(x)/31.0, b=float(y)/31.0;
 test_Clip[0]=1.0; test_Clip[1]=1.0; test_Clip[2]=1.0;
 test_Cull[0]=1.0; test_Cull[1]=1.0;
 v_color1=vec3(0.0); v_zw=vec2(0.0);
'''
    values = {
        "position": {"vec3": "vec3((a-0.5)*4.0,(b-0.5)*4.0,a+b-1.0)", "vec4": "vec4(a*5000.0,b*5000.0,a*65535.0, b<0.1 ? -2.0 : 1.0+a)"},
        "normal": {"vec3": "x%7u==0u ? vec3(0.0) : vec3(a-0.5,b-0.5,0.75)"},
        "texcoord": {"vec2": "vec2(a,b)", "vec3": "vec3(a,b,0.5+a)"},
        "fog": {"float": "a-b"}, "color0": {"vec4": "vec4(a,b,0.5,0.75)"},
        "color1": {"vec3": "vec3(b*0.1,a*0.2,0.01)"}}
    for typename, name in inputs:
        code += " " + name + "=" + values[name][typename] + ";\n"
    code += r'''
 vertexMain();
 vec4 value;
 switch (x%8u) {
 case 0u: value=test_Position; break;
 case 1u: value=v_color0; break;
 case 2u: value=vec4(SECONDARY,0.0); break;
 case 3u: value=vec4(v_texcoord,0.0); break;
 case 4u: value=vec4(v_fogdepth,ZW,0.0); break;
 case 5u: value=vec4(test_Clip[0],test_Clip[1],test_Clip[2],0.0); break;
 default: value=vec4(test_Cull[0],test_Cull[1],0.0,0.0); break;
 }
 result.pixels[y*32u+x]=value;
}
'''.replace("SECONDARY", secondary_read).replace("ZW", zw_read)
    return code


def uniforms():
    """What the shaders read at binding 0."""
    u = bytearray(944)

    def put(offset, *values):
        struct.pack_into("<%df" % len(values), u, offset * 4, *values)

    put(0, 1.1, 0.1, 0.0, 0.01, 0.0, 0.9, 0.1, 0.0, 0.1, 0.0, 0.8, 0.02, 0.0, 0.1, 0.3, 1.0)
    put(16, 0.8, 0.1, 0.0, 0.2, 0.0, 1.1, 0.2, 0.1, 0.1, 0.0, 0.9, 0.4)
    for offset in (28, 40):
        put(offset, 1.1, 0.2, 0.0, 0.1, 0.0, 1.0, 0.1, 0.2, 0.1, 0.0, 1.2, 0.3)
    put(52, 0.5, 0.25, 1.0 / 240.0, 1.0 / 136.0)
    put(56, 120.0, -68.0, 32767.0, float("nan"))
    put(60, 240.0, 136.0, 32767.0, 0.0)
    put(64, 0.25, 0.5, 2000.0, 61000.0)
    put(68, 0.75, 0.5, 0.125, 0.25)
    put(72, 0.2, 0.3, 0.4, 0.75)
    put(84, 0.1, 0.8)
    put(107, 1.0)
    put(108, 0.4, 0.3, 0.2, 0.9)
    put(112, 0.8, 0.7, 0.6)
    put(116, 0.6, 0.5, 0.4, 4.0)
    put(120, 0.1, 0.02, 0.03)
    struct.pack_into("<I", u, 123 * 4, 0x007a5a5f)
    for i in range(4):
        f = i + 1.0
        put(124 + 4 * i, 0.2 * f, 0.3, 0.8 / f)
        put(140 + 4 * i, 0.0, 0.0, 1.0)
        put(156 + 4 * i, 0.1, 0.2, 0.3)
        put(172 + 4 * i, -0.25, 0.0, 0.0, 0.0)
        put(188 + 4 * i, 0.02 * f, 0.01, 0.02)
        put(204 + 4 * i, 0.05, 0.02 * f, 0.03)
        put(220 + 4 * i, 0.03, 0.04, 0.02 * f)
    return bytes(u)


def main(args):
    run = bank.run
    if args.work_dir:
        Path(args.work_dir).mkdir(parents=True, exist_ok=True)
    with (contextlib.nullcontext(args.work_dir) if args.work_dir else tempfile.TemporaryDirectory(prefix="psp-vertex-compare-")) as folder:
        tmp = Path(folder)
        bank.dump(args, tmp, bank.DUMP_PRELUDE + DUMP_MAIN, GAME_GENERATORS)
        sources = sorted(tmp.glob("case_*.vert"))
        # Match the new superset outputs against only those used by the reference.
        for ref in tmp.glob("case_*_ref.vert"):
            new = ref.with_name(ref.name.replace("_ref", "_new"))
            reference = ref.read_text()
            candidate = new.read_text()
            if "v_zw" not in reference:
                candidate = candidate.replace("layout(location = 4) out highp vec2 v_zw;", "vec2 unused_zw;").replace("v_zw", "unused_zw")
            if "v_color1" not in reference:
                candidate = re.sub(r"layout\(location = 2\).*?out lowp vec3 v_color1;", "vec3 unused_color1;", candidate).replace("v_color1", "unused_color1")
            new.write_text(candidate)

        def compile_case(source):
            compiled = source.with_suffix(".comp")
            compiled.write_text(kernel(source.read_text()))
            run(args.glslc, "--target-env=vulkan1.0", "-O0", compiled, "-o", source.with_suffix(".spv"))
            run(args.spirv_val, "--target-env", "vulkan1.0", source.with_suffix(".spv"))

        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as workers:
            list(workers.map(compile_case, sources))
        # Reuse the bounded offscreen executor; unused image bindings are valid.
        (tmp / "uniforms.bin").write_bytes(uniforms())
        run(args.cc, "-O2", ROOT / "libretro/test/vkdepaltest.c", "-lvulkan", "-lm", "-o", tmp / "compare")
        run(tmp / "compare", tmp, len(sources) // 2, 0, "vertex")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--glslc", default="glslc")
    parser.add_argument("--spirv-val", default="spirv-val")
    parser.add_argument("--work-dir", help="Keep generated cases for diagnosis")
    main(parser.parse_args())
