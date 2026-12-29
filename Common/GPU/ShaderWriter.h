#pragma once

/* Helps generate a shader compatible with all backends.
 *
 * Can use the uniform buffer support in thin3d.
 *
 * Using #defines and magic in here, we partially define our own shader language that basically looks
 * like GLSL, but has a few little oddities like splat3. */

#include "Common/CommonFuncs.h"
#include "Common/GPU/Shader.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct InputDef {
	const char *type;
	const char *name;
	int semantic;
} InputDef;

typedef struct VaryingDef {
	const char *type;
	const char *name;
	int semantic;
	int index;
	const char *precision;
} VaryingDef;

enum {
	SHADER_WRITER_FS_WRITE_DEPTH = 1,
	SHADER_WRITER_FS_AUTO_STEREO = 2  /* Indexes samplers that are arrays by gl_ViewIndex. Useful for stereo rendering. */
};

/* Nothing checks the size of the buffer: it is the caller's to have a big one.
 * The language and the samplers must live as long as the writer.
 * Without a buffer nothing is written. */
typedef struct shader_writer {
	char *p;
	const ShaderLanguageDesc *lang;
	const SamplerDef *samplers;
	int numSamplers;
	ShaderStage stage;
	uint32_t flags;
} shader_writer_t;

/* Extensions are supported for both OpenGL ES and Vulkan (though of course, they're different). */
void shader_writer_init(shader_writer_t *w, char *buffer, const ShaderLanguageDesc *lang, ShaderStage stage,
	const char * const *extensions, int numExtensions, uint32_t flags);

void shader_write(shader_writer_t *w, const char *text);
void shader_writef(shader_writer_t *w, MSVC_FORMAT_PRINTF const char *format, ...) ATTR_FORMAT_PRINTF(2, 3);

/* Useful for fragment shaders in GLES. We always default integers to high precision. */
void shader_write_highp_float(shader_writer_t *w);
void shader_write_samplers(shader_writer_t *w, const SamplerDef *samplers, int numSamplers);

void shader_write_sample(shader_writer_t *w, const char *texName, const char *uv);
void shader_write_sample_offset(shader_writer_t *w, const char *texName, const char *uv, int offX, int offY);
void shader_write_load(shader_writer_t *w, const char *texName, const char *integerUV, int level);

/* Simple shaders with no special tricks. */
void shader_write_begin_vs(shader_writer_t *w, const InputDef *inputs, int numInputs,
	const UniformDef *uniforms, int numUniforms, const VaryingDef *varyings, int numVaryings);
void shader_write_begin_fs(shader_writer_t *w, const UniformDef *uniforms, int numUniforms,
	const VaryingDef *varyings, int numVaryings);
void shader_write_end_vs(shader_writer_t *w, const VaryingDef *varyings, int numVaryings);
/* For simple shaders that output a single color, we can deal with this generically. */
void shader_write_end_fs(shader_writer_t *w, const char *vec4ColorVariable);

#ifdef __cplusplus
}
#endif
