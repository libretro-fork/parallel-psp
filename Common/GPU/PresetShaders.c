#include "Common/GPU/PresetShaders.h"

static const InputDef g_inputs[] = {
	{ "vec3", "Position", SEM_POSITION },
	{ "vec4", "Color0", SEM_COLOR0 },
	{ "vec2", "TexCoord0", SEM_TEXCOORD0 },
};

/* The second is of textured ones only. */
static const VaryingDef g_varyings[] = {
	{ "vec4", "oColor0", SEM_COLOR0, 0, "lowp" },
	{ "vec2", "oTexCoord0", SEM_TEXCOORD0, 1, "highp" },
};

static const SamplerDef g_samplers[] = {
	{ 0, "tex", false },
};

static const UniformDef g_uniforms[] = {
	{ "mat4", "WorldViewProj", 0 },
	{ "vec2", "TintSaturation", 1 },
};

void GeneratePresetVs(char *code, const ShaderLanguageDesc *lang, VertexShaderPreset preset, bool tintSupported)
{
	shader_writer_t writer;
	shader_writer_t *w = &writer;

	const bool texCoords = preset != VS_COLOR_2D;
	const bool tint = tintSupported && (preset == VS_TEXTURE_COLOR_2D || preset == VS_COLOR_2D);

	shader_writer_init(w, code, lang, SHADER_STAGE_VERTEX, NULL, 0, 0);
	if (lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_writef(w, "preset %d %d", texCoords, tint);
	}
	else
	{
		if (tint)
		{
			shader_write(w, "\n"
				"vec3 rgb2hsv(vec3 c) {\n"
				"	vec4 K = vec4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);\n"
				"	vec4 p = mix(vec4(c.bg, K.wz), vec4(c.gb, K.xy), step(c.b, c.g));\n"
				"	vec4 q = mix(vec4(p.xyw, c.r), vec4(c.r, p.yzx), step(p.x, c.r));\n"
				"	float d = q.x - min(q.w, q.y);\n"
				"	float e = 1.0e-10;\n"
				"	return vec3(abs(q.z + (q.w - q.y) / (6.0 * d + e)), d / (q.x + e), q.x);\n"
				"}\n"
				"vec3 hsv2rgb(vec3 c) {\n"
				"	vec4 K = vec4(1.0, 2.0 / 3.0, 1.0 / 3.0, 3.0);\n"
				"	vec3 p = abs(fract(c.xxx + K.xyz) * 6.0 - K.www);\n");
			shader_write(w, "	return c.z * mix(K.xxx, clamp(p - K.xxx, 0.0, 1.0), c.y);\n"
				"}\n");
		}

		shader_write_begin_vs(w, g_inputs, 3, g_uniforms, 2, g_varyings, texCoords ? 2 : 1);
		shader_write(w, "gl_Position = mul(WorldViewProj, vec4(Position, 1.0));\n");
		if (tint)
			shader_write(w, "\n"
							"		vec3 hsv = rgb2hsv(Color0.xyz);\n"
							"		hsv.x += TintSaturation.x;\n"
							"		hsv.y *= TintSaturation.y;\n"
							"		oColor0 = vec4(hsv2rgb(hsv), Color0.w);\n");
		else
			shader_write(w, "oColor0 = Color0;\n");
		if (texCoords)
			shader_write(w, "oTexCoord0 = TexCoord0;\n");
		shader_write_end_vs(w, g_varyings, texCoords ? 2 : 1);
	}
}

void GeneratePresetFs(char *code, const ShaderLanguageDesc *lang, FragmentShaderPreset preset)
{
	shader_writer_t writer;
	shader_writer_t *w = &writer;

	const bool texturing = preset != FS_COLOR_2D;
	const bool rbSwizzle = preset == FS_TEXTURE_COLOR_2D_RB_SWIZZLE;

	static const char * const lines[FS_MAX_PRESET] = { "color", "texture", "texture_swizzled", "texture_alpha" };
	shader_writer_init(w, code, lang, SHADER_STAGE_FRAGMENT, NULL, 0, 0);
	if (lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(w, lines[preset]);
	}
	else
	{
		shader_write_samplers(w, g_samplers, 1);

		/* NOTE (first argument): We do not declare the uniforms here, as they aren't used in any of the preset shaders.
		 * Declaring them currently causes a precision clash with some GLSL compilers, see issue #21904.
		 * So if we need them in the future, that needs to be dealt with. */
		shader_write_begin_fs(w, NULL, 0, g_varyings, texturing ? 2 : 1);
		if (texturing)
		{
			shader_write(w, "vec4 col = ");
			shader_write_sample(w, "tex", "oTexCoord0");
			if (rbSwizzle)
				shader_write(w, ".zyxw * oColor0;\n");
			else
				shader_write(w, " * oColor0;\n");
			if (preset == FS_TEXTURE_COLOR_2D_ALPHA_TO_GRAY)
				shader_write(w, "col.rgb = splat3(col.a);\n");
		}
		else
		{
			shader_write(w, "vec4 col = oColor0;\n");
		}
		shader_write(w, "col.rgb *= oColor0.a;\n"); /* premultiply alpha */
		shader_write_end_fs(w, "col");
	}
}
