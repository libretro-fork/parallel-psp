#pragma once

/* The shaders that every backend has from the start */

#include "Common/GPU/ShaderWriter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Enough for one, in any language */
#define PRESET_SHADER_SIZE 3072

typedef enum VertexShaderPreset {
	VS_COLOR_2D,
	VS_TEXTURE_COLOR_2D,
	VS_TEXTURE_COLOR_2D_NO_TINT,
	VS_MAX_PRESET
} VertexShaderPreset;

typedef enum FragmentShaderPreset {
	FS_COLOR_2D,
	FS_TEXTURE_COLOR_2D,
	FS_TEXTURE_COLOR_2D_RB_SWIZZLE,
	FS_TEXTURE_COLOR_2D_ALPHA_TO_GRAY,
	FS_MAX_PRESET
} FragmentShaderPreset;

void GeneratePresetVs(char *code, const ShaderLanguageDesc *lang, VertexShaderPreset preset, bool tintSupported);
void GeneratePresetFs(char *code, const ShaderLanguageDesc *lang, FragmentShaderPreset preset);

#ifdef __cplusplus
}
#endif
