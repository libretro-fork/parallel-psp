#!/usr/bin/env python3
"""Compare legacy and precompiled Vulkan palette equations on an offscreen device.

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
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location("vulkan_shader_bank", ROOT / "Tools/BuildVulkanShaderBank.py")
bank = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bank)

DUMP_MAIN = r'''
void ReferenceDepalFs(shader_writer_t *writer, const DepalConfig *config);

static FILE *manifest;
static int number;

static void dump(const DepalConfig *c)
{
	shader_writer_t w;

	begin(&w, SHADER_STAGE_FRAGMENT, 0);
	ReferenceDepalFs(&w, c);
	emit(code, "case_%d_ref.frag", number);
	begin(&w, SHADER_STAGE_FRAGMENT, 0);
	GenerateDepalFs(&w, c);
	emit(code, "case_%d_new.frag", number);
	fprintf(manifest, "%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n", number, (int)c->bufferFormat, (int)c->textureFormat,
		c->shift, c->mask, c->startPos, c->smoothedDepal, c->depthUpperBits);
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


def reference_source():
    """The generator as it is for other languages, made to write Vulkan's GLSL too."""
    source = (ROOT / "GPU/Common/DepalettizeShaderCommon.c").read_text(encoding="utf-8")
    route = """\tif (writer->lang->shaderLanguage == GLSL_VULKAN)
\t{
\t\tGenerateVulkanDepalFs(writer, config);
\t\treturn;
\t}
"""
    if source.count(route) != 1 or source.count("void GenerateDepalFs(") != 1:
        raise RuntimeError("Palette generator interface changed; update the reference wrapper")
    return source.replace(route, "").replace("void GenerateDepalFs(", "void ReferenceDepalFs(")


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def main(args):
    with tempfile.TemporaryDirectory(prefix="psp-vulkan-depal-test-") as name:
        tmp = Path(name)
        (tmp / "reference.c").write_text(reference_source(), encoding="utf-8")
        bank.dump(args, tmp, bank.DUMP_PRELUDE + DUMP_MAIN, [tmp / "reference.c"])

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
