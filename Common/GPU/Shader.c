#include <string.h>

#include "Common/GPU/Shader.h"

void shader_language_init(ShaderLanguageDesc *desc, ShaderLanguage lang)
{
	memset(desc, 0, sizeof(*desc));
	desc->shaderLanguage = lang;
	desc->vsOutPrefix = "";
	desc->viewportYSign = "";

	switch (lang)
	{
	case GLSL_1xx:  /* Just used in the shader test, and as a basis for the others in DetectShaderLanguage. */  /* The real OpenGL initialization happens in thin3d_gl.cpp. */
		desc->glslVersionNumber = 110;
		desc->attribute = "attribute";
		desc->varying_vs = "varying";
		desc->varying_fs = "varying";
		desc->fragColor0 = "gl_FragColor";
		desc->fragColor1 = "fragColor1";
		desc->texture = "texture2D";
		desc->texture3D = "texture3D";
		desc->forceMatrix4x4 = true;
		desc->depthMinusOneToOne = true;
		break;
	case GLSL_3xx:  /* Just used in the shader test. */
		desc->glslVersionNumber = 300;  /* GLSL ES 3.0 */
		desc->varying_vs = "out";
		desc->varying_fs = "in";
		desc->attribute = "in";
		desc->fragColor0 = "fragColor0";
		desc->fragColor1 = "fragColor1";
		desc->texture = "texture";
		desc->texture3D = "texture";
		desc->texelFetch = "texelFetch";
		desc->bitwiseOps = true;
		desc->gles = true;
		desc->forceMatrix4x4 = true;
		desc->glslES30 = true;
		desc->depthMinusOneToOne = true;
		break;
	case GLSL_VULKAN:
		desc->fragColor0 = "fragColor0";
		desc->fragColor1 = "fragColor1";
		desc->varying_fs = "in";
		desc->varying_vs = "out";
		desc->attribute = "in";
		desc->bitwiseOps = true;
		desc->glslES30 = true;
		desc->glslVersionNumber = 450;
		desc->texture = "texture";
		desc->texture3D = "texture";
		desc->texelFetch = "texelFetch";
		desc->coefsFromBuffers = true;
		desc->vertexIndex = true;
		break;
	case D3D9_TOKENS:
		break;
	case HLSL_D3D11:
		desc->fragColor0 = "outfragment.target";
		desc->fragColor1 = "outfragment.target1";
		desc->vertexIndex = true;  /* if declared as a semantic input */
		desc->varying_fs = "in";
		desc->varying_vs = "out";
		desc->attribute = "in";
		desc->bitwiseOps = true;
		desc->glslES30 = true;
		desc->glslVersionNumber = 0;
		desc->texture = "texture";
		desc->texture3D = "texture";
		desc->texelFetch = "texelFetch";
		desc->coefsFromBuffers = true;
		desc->vsOutPrefix = "Out.";
		desc->viewportYSign = "-";
		break;
	}
}
