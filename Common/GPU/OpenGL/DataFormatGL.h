/* What OpenGL calls the formats of pixels. */

#pragma once

#include "Common/GPU/DataFormat.h"
#include "Common/GPU/OpenGL/GLCommon.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gl_format {
	GLenum internal_format;
	GLenum format;
	GLenum type;
} gl_format_t;

/* All 0 for what it can't do. */
gl_format_t gl_format_of(DataFormat format);

#ifdef __cplusplus
}
#endif
