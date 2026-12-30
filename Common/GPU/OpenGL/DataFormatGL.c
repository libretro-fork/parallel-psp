#include <retro_posix_source.h>

#include "Common/GPU/OpenGL/DataFormatGL.h"
#include "Common/GPU/OpenGL/GLFeatures.h"

/* TODO: Also output storage format (GL_RGBA8 etc) for modern GL usage. */
static const struct {
	DataFormat id;
	gl_format_t gl;
} gl_formats[] = {
	{ DATA_FORMAT_R8G8B8A8_UNORM,             { GL_RGBA,                                   GL_RGBA,            GL_UNSIGNED_BYTE } },
	{ DATA_FORMAT_R4G4B4A4_UNORM_PACK16,      { GL_RGBA,                                   GL_RGBA,            GL_UNSIGNED_SHORT_4_4_4_4 } },
	{ DATA_FORMAT_R5G6B5_UNORM_PACK16,        { GL_RGB,                                    GL_RGB,             GL_UNSIGNED_SHORT_5_6_5 } },
	{ DATA_FORMAT_R5G5B5A1_UNORM_PACK16,      { GL_RGBA,                                   GL_RGBA,            GL_UNSIGNED_SHORT_5_5_5_1 } },
	{ DATA_FORMAT_R8G8B8_UNORM,               { GL_RGB,                                    GL_RGB,             GL_UNSIGNED_BYTE } },
	{ DATA_FORMAT_R16_UNORM,                  { GL_RGBA,                                   GL_RED,             GL_UNSIGNED_SHORT } },
	{ DATA_FORMAT_R32G32B32A32_FLOAT,         { GL_RGBA32F,                                GL_RGBA,            GL_FLOAT } },
	{ DATA_FORMAT_D32F,                       { GL_DEPTH_COMPONENT,                        GL_DEPTH_COMPONENT, GL_FLOAT } },
#ifndef USING_GLES2
	{ DATA_FORMAT_S8,                         { GL_STENCIL_INDEX,                          GL_STENCIL_INDEX,   GL_UNSIGNED_BYTE } },
	{ DATA_FORMAT_BC1_RGBA_UNORM_BLOCK,       { GL_COMPRESSED_RGB_S3TC_DXT1_EXT,           GL_RGB,             GL_FLOAT } },
	{ DATA_FORMAT_BC2_UNORM_BLOCK,            { GL_COMPRESSED_RGBA_S3TC_DXT3_EXT,          GL_RGBA,            GL_FLOAT } },
	{ DATA_FORMAT_BC3_UNORM_BLOCK,            { GL_COMPRESSED_RGBA_S3TC_DXT5_EXT,          GL_RGBA,            GL_FLOAT } },
	{ DATA_FORMAT_BC4_UNORM_BLOCK,            { GL_COMPRESSED_RED_RGTC1,                   GL_RED,             GL_FLOAT } },
	{ DATA_FORMAT_BC5_UNORM_BLOCK,            { GL_COMPRESSED_RG_RGTC2,                    GL_RG,              GL_FLOAT } },
	{ DATA_FORMAT_BC7_UNORM_BLOCK,            { GL_COMPRESSED_RGBA_BPTC_UNORM,             GL_RGBA,            GL_FLOAT } },
#endif
	{ DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,    { GL_COMPRESSED_RGB8_ETC2,                   GL_RGB,             GL_FLOAT } },
	{ DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK,  { GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2, GL_RGBA,          GL_FLOAT } },
	{ DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,  { GL_COMPRESSED_RGBA8_ETC2_EAC,              GL_RGBA,            GL_FLOAT } },
#ifdef GL_COMPRESSED_RGBA_ASTC_4x4_KHR
	{ DATA_FORMAT_ASTC_4x4_UNORM_BLOCK,       { GL_COMPRESSED_RGBA_ASTC_4x4_KHR,           GL_RGBA,            GL_FLOAT } },
#endif
	/* It goes by the version. */
	{ DATA_FORMAT_R8_UNORM,                   { 0,                                         GL_RED,             GL_UNSIGNED_BYTE } }
};

gl_format_t gl_format_of(DataFormat format)
{
	static const gl_format_t none = { 0, 0, 0 };
	unsigned i;

	for (i = 0; i < sizeof(gl_formats) / sizeof(gl_formats[0]); i++)
	{
		if (gl_formats[i].id == format)
		{
			gl_format_t gl = gl_formats[i].gl;

			if (format == DATA_FORMAT_R8_UNORM)
			{
				if (gl_extensions.IsGLES)
					gl.internal_format = gl.format = GL_LUMINANCE;
				else
					gl.internal_format = gl_version_at_least(3, 0) ? GL_RED : GL_RGBA;
			}
			return gl;
		}
	}
	return none;
}
