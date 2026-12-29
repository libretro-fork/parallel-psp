#pragma once

/* What is common to the shaders of all backends */

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_inline.h>

#ifdef __cplusplus
extern "C" {
#endif

/* GLSL_1xx and GLSL_3xx each cover a lot of sub variants. All the little quirks
 * that differ are covered in ShaderLanguageDesc.
 * Bits, so that several can be told in one. */
typedef enum ShaderLanguage {
	GLSL_1xx = 1,
	GLSL_3xx = 2,
	GLSL_VULKAN = 4,
	D3D9_TOKENS = 8,  /* Not a language: Common/GPU/D3D9/D3D9ShaderCode.h writes the shaders. */
	HLSL_D3D11 = 16
} ShaderLanguage;

static INLINE bool ShaderLanguageIsOpenGL(ShaderLanguage lang)
{
	return lang == GLSL_1xx || lang == GLSL_3xx;
}

typedef enum ShaderStage {
	SHADER_STAGE_VERTEX,
	SHADER_STAGE_FRAGMENT,
	SHADER_STAGE_COMPUTE
} ShaderStage;

typedef enum Semantic {
	SEM_POSITION,
	SEM_COLOR0,
	SEM_COLOR1,
	SEM_TEXCOORD0,
	SEM_TEXCOORD1,
	SEM_NORMAL,
	SEM_TANGENT,
	SEM_BINORMAL,  /* really BITANGENT */
	SEM_MAX
} Semantic;

typedef struct ShaderLanguageDesc {
	int glslVersionNumber;
	ShaderLanguage shaderLanguage;
	const char *varying_fs;
	const char *varying_vs;
	const char *attribute;
	const char *fragColor0;
	const char *fragColor1;
	const char *texture;
	const char *texture3D;
	const char *texelFetch;
	const char *lastFragData;
	const char *framebufferFetchExtension;
	const char *vsOutPrefix;
	const char *viewportYSign;
	bool gles;
	bool depthMinusOneToOne;
	bool vertexIndex;
	bool glslES30;  /* really glslES30Features. */
	bool bitwiseOps;
	bool forceMatrix4x4;
	bool coefsFromBuffers;
	char driverInfo[256];  /* Really only GL uses this. */
} ShaderLanguageDesc;

void shader_language_init(ShaderLanguageDesc *desc, ShaderLanguage lang);

typedef enum UniformType {
	UNIFORM_FLOAT1,
	UNIFORM_FLOAT2,
	UNIFORM_FLOAT3,
	UNIFORM_FLOAT4,
	UNIFORM_MATRIX4X4
} UniformType;

/* Describe uniforms intricately enough that we can support them on all backends.
 * This will generate a uniform struct on the newer backends and individual uniforms on the older ones. */
typedef struct UniformDesc {
	const char *name;    /* For GL */
	int16_t vertexReg;   /* For D3D */
	int16_t fragmentReg; /* For D3D */
	int16_t type;        /* UniformType */
	int16_t offset;      /* in bytes */
} UniformDesc;

/* The uniforms are the caller's, and live as long as what is made of it. */
typedef struct UniformBufferDesc {
	size_t uniformBufferSize;
	const UniformDesc *uniforms;
	int numUniforms;
} UniformBufferDesc;

typedef struct UniformDef {
	const char *type;
	const char *name;
	int index;
} UniformDef;

typedef struct SamplerDef {
	int binding;  /* Might only be used by some backends. */
	const char *name;
	bool arrayOnVulkan;
} SamplerDef;

/* For passing error messages from shader compilation (and other critical issues) back to the host.
 * This can run on any thread - be aware! */
typedef void (*ErrorCallbackFn)(const char *shortDesc, const char *details, void *userdata);

#ifdef __cplusplus
}
#endif
