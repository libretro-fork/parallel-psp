#!/usr/bin/env python3
"""Compare the Vulkan palette equations with a copy of what they were on an offscreen device.

The copy has all that a palette is looked up by in constants. Since then only which of
the shaders it is, is constant, and the rest are uniforms.

Requires a host g++/clang++, glslc, spirv-val and Vulkan headers/loader.
Set VK_ICD_FILENAMES to the lavapipe ICD for a CPU-only, windowless check.
The exact fragment shader bodies are wrapped in compute dispatches using only
mip level zero; no derivatives or other fragment-only operations are involved.
"""
import argparse
import concurrent.futures
import importlib.util
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location("vulkan_shader_bank", ROOT / "Tools/BuildVulkanShaderBank.py")
bank = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bank)

DUMP_MAIN = r'''
static FILE *manifest;
static int number;

static void dump(const DepalConfig *c)
{
	shader_writer_t w;
	DepalShader shader;
	DepalUniforms uniforms;
	int i;

	shader = depal_shader_choose(GLSL_VULKAN, c, &uniforms);
	begin(&w, SHADER_STAGE_FRAGMENT, 0);
	GenerateDepalFs(&w, shader);
	emit(code, "case_%d_new.frag", number);
	fprintf(manifest, "%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d", number, (int)c->bufferFormat, (int)c->textureFormat,
		c->shift, c->mask, c->startPos, c->smoothedDepal, c->depthUpperBits);
	for (i = 0; i < 4; i++)
		fprintf(manifest, "\t%.9g", uniforms.channel[i]);
	for (i = 0; i < 4; i++)
		fprintf(manifest, "\t%.9g", uniforms.values[i]);
	fprintf(manifest, "\n");
	number++;
}

int main(int argc, char **argv)
{
	static const int shifts[] = {0, 1, 4, 5, 8, 10, 11, 15, 16, 24, 31};
	static const int masks[] = {0, 1, 15, 31, 63, 255};
	char path[4096];
	DepalConfig c;
	int fmt, i;

	if (argc != 2)
		return 2;
	directory = argv[1];
	shader_language_init(&language, GLSL_VULKAN);
	snprintf(path, sizeof(path), "%s/cases.tsv", directory);
	manifest = fopen(path, "wb");
	for (fmt = 0; fmt < 6; fmt++)
		for (i = 0; i < 22; i++)
		{
			memset(&c, 0, sizeof(c));
			c.bufferFormat = (GEBufferFormat)fmt;
			c.textureFormat = GE_TFMT_CLUT32;
			c.shift = shifts[i % 11];
			c.mask = masks[(i + fmt) % 6];
			c.startPos = (i % 3) * 240;
			c.depthUpperBits = i % 2 ? 2 : 6;
			dump(&c);
		}
	for (i = 0; i < 22; i++)
	{
		memset(&c, 0, sizeof(c));
		c.bufferFormat = GE_FORMAT_5551;
		c.textureFormat = GE_TFMT_CLUT8;
		c.shift = shifts[i % 11];
		c.mask = masks[(i + 1) % 6];
		c.startPos = (i % 3) * 240;
		dump(&c);
	}
	for (fmt = 0; fmt < 2; fmt++)
		for (i = 0; i < 3; i++)
		{
			memset(&c, 0, sizeof(c));
			c.bufferFormat = (GEBufferFormat)fmt;
			c.smoothedDepal = true;
			c.shift = i == 0 ? 0 : (i == 1 ? 5 : (fmt == 0 ? 11 : 10));
			c.mask = fmt == 0 && i == 1 ? 63 : 31;
			dump(&c);
		}
	for (i = 0; i < 2; i++)
	{
		memset(&c, 0, sizeof(c));
		c.bufferFormat = GE_FORMAT_DEPTH16;
		c.textureFormat = GE_TFMT_5650;
		c.depthUpperBits = i == 0 ? 2 : 6;
		dump(&c);
	}
	fclose(manifest);
	printf("%d palette cases\n", number);
	return 0;
}
'''


REFERENCE = r'''#version 450
#extension GL_ARB_separate_shader_objects : enable
#extension GL_ARB_shading_language_420pack : enable
#extension GL_ARB_shader_image_load_store : enable
#define splat3(x) vec3(x)
#define DISCARD discard
precision highp float;
precision highp int;

layout(constant_id = 100) const uint psp_spec_100 = 0u;
layout(constant_id = 101) const uint psp_spec_101 = 0u;
layout(constant_id = 102) const uint psp_spec_102 = 0u;
layout(constant_id = 103) const uint psp_spec_103 = 0u;
layout(constant_id = 104) const uint psp_spec_104 = 0u;
layout(constant_id = 105) const uint psp_spec_105 = 0u;
layout(constant_id = 106) const uint psp_spec_106 = 0u;
layout(constant_id = 107) const uint psp_spec_107 = 0u;
layout(set = 0, binding = 1) uniform sampler2DArray tex;
layout(set = 0, binding = 2) uniform sampler2D pal;
precision highp float;
layout(std140, set = 0, binding = 0) uniform bufferVals {
vec2 texSize;
float scaleFactor;
};
layout(location = 0) highp in vec2 v_texcoord;  // TEXCOORD0
layout(location = 0, index = 0) out vec4 fragColor0;

void main() {

  vec2 texcoord = v_texcoord;
  if (psp_spec_100 == 4u && psp_spec_106 == 2u) {
    int x = int((texcoord.x / scaleFactor) * texSize.x);
    int xclear = x & 0x01F0;
    int temp = (x - xclear) | ((x >> 1) & 0xF0) | ((x << 4) & 0x100);
    texcoord.x = (float(temp) / texSize.x) * scaleFactor;
  }
  vec4 color = texture(tex, vec3(texcoord, 0.0));
  vec4 outColor;
  float coord;
  if (psp_spec_102 != 0u) {
    float multiplier = psp_spec_100 == 0u && psp_spec_103 == 5u ? 63.0 : 31.0;
    uint channel = psp_spec_103 == 0u ? 0u : (psp_spec_103 == 5u ? 1u : 2u);
    coord = (color[channel] * multiplier + 0.5) * 0.001953;
    outColor = texture(pal, vec2(coord, 0.0));
  } else if (psp_spec_100 == 1u && psp_spec_101 == 5u) {
    // Preserve the legacy floating-point SOCOM path rather than substituting
    // integer reconstruction, which rounds the blue channel differently.
    float lookup = color.r;
    float multiplier = 0.5;
    if (psp_spec_104 == 255u && psp_spec_103 == 0u) {
      lookup = floor(floor(color.a) * 128.0 + color.b * 64.0);
      multiplier = 0.001953;
    } else if ((psp_spec_104 & (psp_spec_104 + 1u)) == 0u && psp_spec_103 < 16u) {
      uint channel = psp_spec_103 / 5u;
      uint shift = psp_spec_103 % 5u;
      lookup = color[channel];
      if (shift == 0u && psp_spec_104 == 31u) {
        multiplier = 0.060547;
      } else if (psp_spec_103 == 15u && psp_spec_104 == 1u) {
        multiplier = 0.001953;
      } else {
        const float factors[5] = float[5](31.990000, 15.995000, 7.997500, 3.998750, 1.999375);
        lookup = mod(lookup * factors[shift], float(psp_spec_104 + 1u));
        multiplier = 0.001953;
      }
    }
    coord = lookup * multiplier + uintBitsToFloat(psp_spec_107);
    outColor = texture(pal, vec2(coord, 0.0));
  } else if (psp_spec_100 == 4u && psp_spec_101 == 0u) {
    uint depth = uint(clamp(color.x * 65535.0, 0.0, 65535.0));
    outColor = vec4(float(depth & 31u) / 31.0, float((depth >> 5u) & 63u) / 63.0,
                    float((depth >> 11u) & 31u) / 31.0, 1.0);
  } else {
    uint index = 0u;
    if (psp_spec_100 == 5u) {
      index = uint(color.r * 255.99);
    } else if (psp_spec_100 == 3u) {
      uvec4 rgba = uvec4(color * 255.99);
      index = rgba.r | (rgba.g << 8u) | (rgba.b << 16u) | (rgba.a << 24u);
    } else if (psp_spec_100 == 2u) {
      uvec4 rgba = uvec4(color * 15.99);
      index = rgba.r | (rgba.g << 4u) | (rgba.b << 8u) | (rgba.a << 12u);
    } else if (psp_spec_100 == 0u) {
      uvec3 rgb = uvec3(color.rgb * vec3(31.99, 63.99, 31.99));
      index = rgb.r | (rgb.g << 5u) | (rgb.b << 11u);
    } else if (psp_spec_100 == 1u) {
      uvec3 rgb = uvec3(color.rgb * 31.99);
      index = rgb.r | (rgb.g << 5u) | (rgb.b << 10u) | (uint(color.a) << 15u);
    } else if (psp_spec_100 == 4u) {
      index = uint(clamp(color.x * 65535.0, 0.0, 65535.0));
    }
    index = ((index >> psp_spec_103) & psp_spec_104) | psp_spec_105;
    coord = (float(index) + 0.5) * 0.001953;
    outColor = texture(pal, vec2(coord, 0.0));
  }
  fragColor0 = outColor;
}
'''


def write_cases(tmp):
    """The reference with each case's constants, and what is to be the same with its uniforms."""
    for line in (tmp / "cases.tsv").read_text().splitlines():
        fields = line.split("\t")
        number, buffer, texture, shift, mask, start, smoothed, upper = map(int, fields[:8])
        offset = struct.unpack("<I", struct.pack("<f", round((start + 0.5) / 512, 6)))[0]
        source = REFERENCE
        for spec, value in enumerate((buffer, texture, smoothed, shift, mask, start, upper, offset), 100):
            source = source.replace("psp_spec_%d = 0u;" % spec, "psp_spec_%d = %du;" % (spec, value))
        (tmp / ("case_%d_ref.frag" % number)).write_text(source, encoding="utf-8")
        path = tmp / ("case_%d_new.frag" % number)
        source = path.read_text(encoding="utf-8")
        for name, values in (("u_channel", fields[8:12]), ("u_values", fields[12:16])):
            source, count = re.subn(r"\nvec4 %s;" % name, "", source)
            if count != 1:
                raise RuntimeError("Palette uniforms changed; update this test")
            source = source.replace("void main() {", "const vec4 %s = vec4(%s);\nvoid main() {" % (name, ", ".join(values)), 1)
        path.write_text(source, encoding="utf-8")


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def main(args):
    with tempfile.TemporaryDirectory(prefix="psp-vulkan-depal-test-") as name:
        tmp = Path(name)
        bank.dump(args, tmp, bank.DUMP_PRELUDE + DUMP_MAIN)
        write_cases(tmp)

        def compile_kernel(source):
            code = source.read_text(encoding="utf-8")
            code, inputs = re.subn(r"layout\(location = 0\) highp in vec2 v_texcoord;[^\n]*", "vec2 v_texcoord;", code)
            code, outputs = re.subn(r"layout\(location = 0, index = 0\) out vec4 fragColor0;", "vec4 fragColor0;", code)
            if inputs != 1 or outputs != 1:
                raise RuntimeError("Fragment interface changed; update the compute wrapper")
            code = code.replace("void main() {", "void fragmentMain() {", 1)
            code += """
layout(local_size_x=8,local_size_y=8) in;
layout(std430,set=0,binding=3) buffer Output { vec4 pixels[]; } result;
void main() {
 uvec2 xy=gl_GlobalInvocationID.xy;
 v_texcoord=(vec2(xy)+vec2(0.5))/32.0;
 fragmentMain();
 result.pixels[xy.y*32u+xy.x]=fragColor0;
}
"""
            kernel = source.with_suffix(".comp")
            kernel.write_text(code, encoding="utf-8")
            run(args.glslc, "--target-env=vulkan1.0", "-O", kernel, "-o", source.with_suffix(".spv"))
            run(args.spirv_val, "--target-env", "vulkan1.0", source.with_suffix(".spv"))

        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as workers:
            list(workers.map(compile_kernel, sorted(tmp.glob("case_*.frag"))))
        run(args.cxx, "-std=c++17", "-O2", ROOT / "libretro/test/vkdepaltest.cpp", "-lvulkan", "-o", tmp / "compare")
        count = len((tmp / "cases.tsv").read_text().splitlines())
        for linear in (0, 1):
            run(tmp / "compare", tmp, count, linear)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--glslc", default="glslc")
    parser.add_argument("--spirv-val", default="spirv-val")
    main(parser.parse_args())
