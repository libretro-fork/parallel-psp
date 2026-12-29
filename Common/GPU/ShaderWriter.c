#include <retro_posix_source.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <retro_miscellaneous.h>

#include "Common/GPU/ShaderWriter.h"

static const char *const vulkan_glsl_preamble_fs =
	"#extension GL_ARB_separate_shader_objects : enable\n"
	"#extension GL_ARB_shading_language_420pack : enable\n"
	"#extension GL_ARB_shader_image_load_store : enable\n"
	"#define splat3(x) vec3(x)\n"
	"#define DISCARD discard\n"
	"precision highp float;\n"
	"precision highp int;\n"
	"\n";

static const char *const hlsl_preamble_fs =
	"#define vec2 float2\n"
	"#define vec3 float3\n"
	"#define vec4 float4\n"
	"#define uvec3 uint3\n"
	"#define uvec4 uint4\n"
	"#define ivec2 int2\n"
	"#define ivec3 int3\n"
	"#define ivec4 int4\n"
	"#define mat4 float4x4\n"
	"#define mat3x4 float4x3\n" /* note how the conventions are backwards */
	"#define lowp\n"
	"#define mediump\n"
	"#define highp\n"
	"#define splat3(x) float3(x, x, x)\n"
	"#define mix lerp\n"
	"#define fract frac\n"
	"#define mod(x, y) fmod(x, y)\n"
	"#define inversesqrt rsqrt\n"
	"#define floatBitsToUint asuint\n"
	"#define uintBitsToFloat asfloat\n"
	"#define floatBitsToInt asint\n"
	"#define intBitsToFloat asfloat\n"
	"\n";

static const char *const hlsl_d3d11_preamble_fs =
	"#define DISCARD discard\n"
	"#define DISCARD_BELOW(x) clip(x);\n"
	"\n";

static const char *const vulkan_glsl_preamble_vs =
	"#extension GL_ARB_separate_shader_objects : enable\n"
	"#extension GL_ARB_shading_language_420pack : enable\n"
	"#define mul(x, y) ((x) * (y))\n"
	"#define splat3(x) vec3(x)\n"
	"precision highp float;\n"
	"\n";

static const char *const hlsl_preamble_vs =
	"#define vec2 float2\n"
	"#define vec3 float3\n"
	"#define vec4 float4\n"
	"#define ivec2 int2\n"
	"#define ivec4 int4\n"
	"#define mat2 float2x2\n"
	"#define mat4 float4x4\n"
	"#define mat3x4 float4x3\n" /* note how the conventions are backwards */
	"#define lowp\n"
	"#define mediump\n"
	"#define highp\n"
	"#define splat3(x) float3(x, x, x)\n"
	"#define mix lerp\n"
	"#define fract frac\n"
	"#define mod(x, y) fmod(x, y)\n"
	"#define inversesqrt rsqrt\n"
	"#define floatBitsToUint asuint\n"
	"#define uintBitsToFloat asfloat\n"
	"#define floatBitsToInt asint\n"
	"#define intBitsToFloat asfloat\n"
	"\n";

static const char *const semanticNames[] = {
	"POSITION",
	"COLOR0",
	"COLOR1",
	"TEXCOORD0",
	"TEXCOORD1",
	"NORMAL",
	"TANGENT",
	"BINORMAL",
};
typedef char missing_semantic[ARRAY_SIZE(semanticNames) == SEM_MAX ? 1 : -1];

void shader_writef(shader_writer_t *w, const char *format, ...)
{
	va_list args;

	if (!w->p)
		return;
	va_start(args, format);
	w->p += vsprintf(w->p, format, args);
	va_end(args);
}

static void write_preamble(shader_writer_t *w, const char *const *extensions, int numExtensions)
{
	int i;

	switch (w->lang->shaderLanguage)
	{
	case GLSL_VULKAN:
		shader_write(w, "#version 450\n");
		if (w->flags & SHADER_WRITER_FS_AUTO_STEREO)
			shader_write(w, "#extension GL_EXT_multiview : enable\n");
		/* IMPORTANT! Extensions must be the first thing after #version. */
		for (i = 0; i < numExtensions; i++)
			shader_writef(w, "%s\n", extensions[i]);
		switch (w->stage)
		{
		case SHADER_STAGE_VERTEX:
			shader_write(w, vulkan_glsl_preamble_vs);
			break;
		case SHADER_STAGE_FRAGMENT:
			shader_write(w, vulkan_glsl_preamble_fs);
			break;
		default:
			break;
		}
		break;
	case HLSL_D3D11:
		switch (w->stage)
		{
		case SHADER_STAGE_VERTEX:
			shader_write(w, hlsl_preamble_vs);
			break;
		case SHADER_STAGE_FRAGMENT:
			shader_write(w, hlsl_preamble_fs);
			shader_write(w, hlsl_d3d11_preamble_fs);
			break;
		default:
			break;
		}
		break;
	case D3D9_TOKENS:
		/* (all that is written is the line that names the shader: D3D9ShaderCode.h) */
		break;
	default: /* OpenGL */
		shader_writef(w, "#version %d%s\n", w->lang->glslVersionNumber, w->lang->gles && w->lang->glslES30 ? " es" : "");
		/* IMPORTANT! Extensions must be the first thing after #version. */
		for (i = 0; i < numExtensions; i++)
			shader_writef(w, "%s\n", extensions[i]);
		/* Print some system info - useful to gather information directly from screenshots. */
		if (w->lang->driverInfo[0])
			shader_writef(w, "// Driver: %s\n", w->lang->driverInfo);
		switch (w->stage)
		{
		case SHADER_STAGE_FRAGMENT:
			shader_write(w, "#define DISCARD discard\n");
			if (w->lang->gles)
			{
				shader_write(w, "precision lowp float;\n");
				if (w->lang->glslES30)
					shader_write(w, "precision highp int;\n");
			}
			break;
		case SHADER_STAGE_VERTEX:
			if (w->lang->gles)
				shader_write(w, "precision highp float;\n");
			shader_write(w, "#define gl_VertexIndex gl_VertexID\n");
			break;
		default:
			break;
		}
		if (!w->lang->gles)
		{
			shader_write(w, "#define lowp\n");
			shader_write(w, "#define mediump\n");
			shader_write(w, "#define highp\n");
		}
		shader_write(w, "#define splat3(x) vec3(x)\n");
		shader_write(w, "#define mul(x, y) ((x) * (y))\n");
		break;
	}
}

static void declare_uniforms(shader_writer_t *w, const UniformDef *uniforms, int numUniforms)
{
	int i;

	switch (w->lang->shaderLanguage)
	{
	case HLSL_D3D11:
		if (numUniforms)
		{
			shader_write(w, "cbuffer base : register(b0) {\n");

			for (i = 0; i < numUniforms; i++)
				shader_writef(w, "  %s %s;\n", uniforms[i].type, uniforms[i].name);

			shader_write(w, "};\n");
		}
		break;
	case GLSL_VULKAN:
		if (numUniforms)
		{
			shader_write(w, "layout(std140, set = 0, binding = 0) uniform bufferVals {\n");
			for (i = 0; i < numUniforms; i++)
				shader_writef(w, "%s %s;\n", uniforms[i].type, uniforms[i].name);
			shader_write(w, "};\n");
		}
		break;

	default: /* GLSL OpenGL */
		for (i = 0; i < numUniforms; i++)
			shader_writef(w, "uniform %s %s;\n", uniforms[i].type, uniforms[i].name);
		break;
	}
}

void shader_write_begin_vs(shader_writer_t *w, const InputDef *inputs, int numInputs,
	const UniformDef *uniforms, int numUniforms, const VaryingDef *varyings, int numVaryings)
{
	int i;

	declare_uniforms(w, uniforms, numUniforms);

	switch (w->lang->shaderLanguage)
	{
	case HLSL_D3D11:
	{
		shader_write(w, "struct VS_OUTPUT {\n");
		for (i = 0; i < numVaryings; i++)
			shader_writef(w, "  %s %s : %s;\n", varyings[i].type, varyings[i].name, semanticNames[varyings[i].semantic]);
		shader_write(w, "  vec4 pos : SV_Position;\n");
		shader_write(w, "};\n");

		shader_write(w, "VS_OUTPUT main(  "); /* 2 spaces for the rewind */
		shader_write(w, "uint gl_VertexIndex : SV_VertexID, ");
		/* List the inputs. */
		for (i = 0; i < numInputs; i++)
			shader_writef(w, "in %s %s : %s, ", inputs[i].type, inputs[i].name, semanticNames[inputs[i].semantic]);

		w->p -= 2; /* Get rid of the last comma. */
		shader_write(w, ") {\n");
		shader_write(w, "  vec4 gl_Position;\n");
		for (i = 0; i < numVaryings; i++)
			shader_writef(w, "  %s %s;  // %s\n", varyings[i].type, varyings[i].name, semanticNames[varyings[i].semantic]);
		break;
	}
	case GLSL_VULKAN:
	{
		for (i = 0; i < numInputs; i++)
			shader_writef(w, "layout(location = %d) in %s %s;\n", inputs[i].semantic /*index*/, inputs[i].type, inputs[i].name);
		for (i = 0; i < numVaryings; i++)
			shader_writef(w, "layout(location = %d) %s out %s %s;  // %s\n",
				varyings[i].index, "highp", varyings[i].type, varyings[i].name, semanticNames[varyings[i].semantic]);
		shader_write(w, "void main() {\n");
		break;
	}
	default: /* OpenGL */
		for (i = 0; i < numInputs; i++)
			shader_writef(w, "%s %s %s;\n", w->lang->attribute, inputs[i].type, inputs[i].name);
		for (i = 0; i < numVaryings; i++)
			shader_writef(w, "%s %s %s %s;  // %s (%d)\n", w->lang->varying_vs, varyings[i].precision ? varyings[i].precision : "", varyings[i].type, varyings[i].name, semanticNames[varyings[i].semantic], varyings[i].index);
		shader_write(w, "void main() {\n");
		break;
	}
}

void shader_write_begin_fs(shader_writer_t *w, const UniformDef *uniforms, int numUniforms,
	const VaryingDef *varyings, int numVaryings)
{
	int i;

	declare_uniforms(w, uniforms, numUniforms);
	switch (w->lang->shaderLanguage)
	{
	case HLSL_D3D11:
		if (w->flags & SHADER_WRITER_FS_WRITE_DEPTH)
			shader_write(w, "float gl_FragDepth;\n");

		shader_write(w, "struct PS_OUT {\n");
		shader_write(w, "  vec4 target : SV_Target0;\n");
		if (w->flags & SHADER_WRITER_FS_WRITE_DEPTH)
			shader_write(w, "  float depth : SV_Depth;\n");
		shader_write(w, "};\n");

		/* Let's do the varyings as parameters to main, no struct. */
		shader_write(w, "PS_OUT main(");
		for (i = 0; i < numVaryings; i++)
			shader_writef(w, "  %s %s : %s, ", varyings[i].type, varyings[i].name, semanticNames[varyings[i].semantic]);
		/* Erase the last comma */
		w->p -= 2;

		shader_write(w, ") {\n");
		shader_write(w, "  PS_OUT ps_out;\n");
		if (w->flags & SHADER_WRITER_FS_WRITE_DEPTH)
			shader_write(w, "  float gl_FragDepth;\n");
		break;
	case GLSL_VULKAN:
		for (i = 0; i < numVaryings; i++)
			shader_writef(w, "layout(location = %d) %s in %s %s;  // %s\n", varyings[i].index, "highp", varyings[i].type, varyings[i].name, semanticNames[varyings[i].semantic]);
		shader_write(w, "layout(location = 0, index = 0) out vec4 fragColor0;\n");
		shader_write(w, "\nvoid main() {\n");
		break;

	default: /* GLSL OpenGL */
		for (i = 0; i < numVaryings; i++)
			shader_writef(w, "%s %s %s %s;  // %s\n", w->lang->varying_fs, varyings[i].precision ? varyings[i].precision : "", varyings[i].type, varyings[i].name, semanticNames[varyings[i].semantic]);
		if (!strcmp(w->lang->fragColor0, "fragColor0"))
			shader_write(w, "out vec4 fragColor0;\n");
		shader_write(w, "\nvoid main() {\n");
		break;
	}
}

void shader_write_end_vs(shader_writer_t *w, const VaryingDef *varyings, int numVaryings)
{
	int i;

	switch (w->lang->shaderLanguage)
	{
	case HLSL_D3D11:
		shader_write(w, "  VS_OUTPUT vs_out;\n");
		if (w->lang->viewportYSign[0])
			shader_writef(w, "  gl_Position.y *= %s1.0;\n", w->lang->viewportYSign);
		if (w->lang->depthMinusOneToOne)
			shader_write(w, "  gl_Position.z = gl_Position.z * 2.0 - gl_Position.w;\n"); /* homogenous math... looks confusing. */
		shader_write(w, "  vs_out.pos = gl_Position;\n");
		for (i = 0; i < numVaryings; i++)
			shader_writef(w, "  vs_out.%s = %s;\n", varyings[i].name, varyings[i].name);
		shader_write(w, "  return vs_out;\n");
		break;
	case GLSL_VULKAN:
	default: /* OpenGL */
		break;
	}
	shader_write(w, "}\n");
}

void shader_write_end_fs(shader_writer_t *w, const char *vec4ColorVariable)
{
	switch (w->lang->shaderLanguage)
	{
	case HLSL_D3D11:
		shader_writef(w, "  ps_out.target = %s;\n", vec4ColorVariable);
		if (w->flags & SHADER_WRITER_FS_WRITE_DEPTH)
			shader_write(w, "  ps_out.depth = gl_FragDepth;\n");
		shader_write(w, "  return ps_out;\n");
		break;
	case GLSL_VULKAN:
	default: /* OpenGL */
		shader_writef(w, "  %s = %s;\n", w->lang->fragColor0, vec4ColorVariable);
		break;
	}
	shader_write(w, "}\n");
}

void shader_write_highp_float(shader_writer_t *w)
{
	if ((ShaderLanguageIsOpenGL(w->lang->shaderLanguage) && w->lang->gles) || w->lang->shaderLanguage == GLSL_VULKAN)
		shader_write(w, "precision highp float;\n");
}

static void declare_texture(shader_writer_t *w, const SamplerDef *def)
{
	switch (w->lang->shaderLanguage)
	{
	case HLSL_D3D11:
		shader_writef(w, "Texture2D<float4> %s : register(t%d);\n", def->name, def->binding);
		break;
	case GLSL_VULKAN:
		/* In the thin3d descriptor set layout they start at 1. */
		if (def->arrayOnVulkan)
			shader_writef(w, "layout(set = 0, binding = %d) uniform sampler2DArray %s;\n", def->binding + 1, def->name);
		else
			shader_writef(w, "layout(set = 0, binding = %d) uniform sampler2D %s;\n", def->binding + 1, def->name);
		break;
	default:
		shader_writef(w, "uniform sampler2D %s;\n", def->name);
		break;
	}
}

static void declare_sampler(shader_writer_t *w, const SamplerDef *def)
{
	/* We only use separate samplers in HLSL D3D11, where we have no choice. */
	switch (w->lang->shaderLanguage)
	{
	case HLSL_D3D11:
		shader_writef(w, "SamplerState %sSamp : register(s%d);\n", def->name, def->binding);
		break;
	default:
		break;
	}
}

static bool is_array(const shader_writer_t *w, const char *name)
{
	int i;

	if (w->lang->shaderLanguage != GLSL_VULKAN)
		return false;
	for (i = 0; i < w->numSamplers; i++)
		if (!strcmp(w->samplers[i].name, name))
			return w->samplers[i].arrayOnVulkan;
	return false;
}

void shader_write_sample(shader_writer_t *w, const char *sampName, const char *uv)
{
	switch (w->lang->shaderLanguage)
	{
	case HLSL_D3D11:
		shader_writef(w, "%s.Sample(%sSamp, %s)", sampName, sampName, uv);
		break;
	default:
		/* Note: we ignore the sampler. make sure you bound samplers to the textures correctly. */
		if (is_array(w, sampName))
		{
			const char *index = (w->flags & SHADER_WRITER_FS_AUTO_STEREO) ? "float(gl_ViewIndex)" : "0.0";

			shader_writef(w, "%s(%s, vec3(%s, %s))", w->lang->texture, sampName, uv, index);
		}
		else
		{
			shader_writef(w, "%s(%s, %s)", w->lang->texture, sampName, uv);
		}
		break;
	}
}

void shader_write_sample_offset(shader_writer_t *w, const char *sampName, const char *uv, int offX, int offY)
{
	switch (w->lang->shaderLanguage)
	{
	case HLSL_D3D11:
		shader_writef(w, "%s.Sample(%sSamp, %s, int2(%d, %d))", sampName, sampName, uv, offX, offY);
		break;
	default:
		/* Note: we ignore the sampler. make sure you bound samplers to the textures correctly. */
		if (is_array(w, sampName))
		{
			const char *index = (w->flags & SHADER_WRITER_FS_AUTO_STEREO) ? "float(gl_ViewIndex)" : "0.0";

			shader_writef(w, "%sOffset(%s, vec3(%s, %s), ivec2(%d, %d))", w->lang->texture, sampName, uv, index, offX, offY);
		}
		else
		{
			shader_writef(w, "%sOffset(%s, %s, ivec2(%d, %d))", w->lang->texture, sampName, uv, offX, offY);
		}
		break;
	}
}

void shader_write_load(shader_writer_t *w, const char *sampName, const char *uv, int level)
{
	switch (w->lang->shaderLanguage)
	{
	case HLSL_D3D11:
		shader_writef(w, "%s.Load(ivec3(%s, %d))", sampName, uv, level);
		break;
	default:
		/* Note: we ignore the sampler. make sure you bound samplers to the textures correctly. */
		if (is_array(w, sampName))
		{
			const char *index = (w->flags & SHADER_WRITER_FS_AUTO_STEREO) ? "gl_ViewIndex" : "0";

			shader_writef(w, "texelFetch(%s, vec3(%s, %s), %d)", sampName, uv, index, level);
		}
		else
		{
			shader_writef(w, "texelFetch(%s, %s, %d)", sampName, uv, level);
		}
		break;
	}
}

void shader_write_samplers(shader_writer_t *w, const SamplerDef *samplers, int numSamplers)
{
	int i;

	for (i = 0; i < numSamplers; i++)
	{
		declare_texture(w, &samplers[i]);
		declare_sampler(w, &samplers[i]);
	}
	w->samplers = samplers;
	w->numSamplers = numSamplers;
}

void shader_write(shader_writer_t *w, const char *text)
{
	size_t len;

	if (!w->p)
		return;
	len = strlen(text);
	memcpy(w->p, text, len + 1);
	w->p += len;
}

void shader_writer_init(shader_writer_t *w, char *buffer, const ShaderLanguageDesc *lang, ShaderStage stage,
	const char * const *extensions, int numExtensions, uint32_t flags)
{
	w->p = buffer;
	w->lang = lang;
	w->samplers = NULL;
	w->numSamplers = 0;
	w->stage = stage;
	w->flags = flags;
	if (!buffer)
		return;
	buffer[0] = '\0';
	write_preamble(w, extensions, numExtensions);
}
