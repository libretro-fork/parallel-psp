/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/GPU/OpenGL/GLRenderManager.h"

#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/GPU/OpenGL/DataFormatGL.h"
#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"

#if PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)
#include "Common/CommonWindows.h"
#elif defined(__linux__) && !defined(__ANDROID__)
#include <dlfcn.h>
#endif

#ifndef GL_CONTEXT_FLAGS
#define GL_CONTEXT_FLAGS 0x821E
#endif
#ifndef GL_CONTEXT_FLAG_DEBUG_BIT
#define GL_CONTEXT_FLAG_DEBUG_BIT 0x00000002
#endif

/* These are the same value, alias for simplicity. */
#if defined(GL_CLIP_DISTANCE0_EXT) && !defined(GL_CLIP_DISTANCE0)
#define GL_CLIP_DISTANCE0 GL_CLIP_DISTANCE0_EXT
#elif !defined(GL_CLIP_DISTANCE0)
#define GL_CLIP_DISTANCE0 0x3000
#endif
#ifndef GL_DEPTH_STENCIL_TEXTURE_MODE
#define GL_DEPTH_STENCIL_TEXTURE_MODE 0x90EA
#endif
#ifndef GL_STENCIL_INDEX
#define GL_STENCIL_INDEX 0x1901
#endif

/* Set as appropriate by the frontend's side */
GLuint g_defaultFBO = 0;

#if (defined(__linux__) && !defined(__ANDROID__)) || (PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP))
static bool capture_tool_loaded(void)
{
#ifdef __linux__
	void *lib = dlopen("librenderdoc.so", RTLD_NOW | RTLD_NOLOAD);

	if (lib)
		dlclose(lib);
	return lib != NULL;
#else
	return GetModuleHandleA("renderdoc.dll") != NULL;
#endif
}
#else
#define capture_tool_loaded() false
#endif

void glr_runner_start(glr_runner_t *r)
{
	r->maxAnisotropy = 0.0f;
	if (r->caps.anisoSupported)
		glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &r->maxAnisotropy);
	if (gl_extensions.ARB_vertex_array_object)
		glGenVertexArrays(1, &r->vao);

#if !PPSSPP_ARCH(X86) /* Doesn't work on AMD for some reason. See issue #17787 */
	/* Every group costs the driver a string copy and allocations, so only push them when something reads them: a debug
	 * context or a capture tool in the process. */
	if (!gl_extensions.IsGLES && gl_version_at_least(4, 3))
	{
		GLint flags = 0;

		glGetIntegerv(GL_CONTEXT_FLAGS, &flags);
		r->debugGroups = (flags & GL_CONTEXT_FLAG_DEBUG_BIT) != 0 || capture_tool_loaded();
	}
#endif
}

void glr_runner_stop(glr_runner_t *r)
{
	if (r->vao)
		glDeleteVertexArrays(1, &r->vao);
	r->vao = 0;
	free(r->readback);
	r->readback = NULL;
	r->readbackSize = 0;
}

static void push_group(const glr_runner_t *r, GLuint id, const char *name)
{
#ifndef USING_GLES2
	if (r->debugGroups)
		glPushDebugGroup(GL_DEBUG_SOURCE_APPLICATION, id, -1, name ? name : "");
#endif
}

static void pop_group(const glr_runner_t *r)
{
#ifndef USING_GLES2
	if (r->debugGroups)
		glPopDebugGroup();
#endif
}

/* ---- Making objects ---- */

static void log_code(const char *code)
{
	int number = 1;

	while (*code)
	{
		const char *end = code + strcspn(code, "\n");

		ERROR_LOG(LOG_G3D, "%4d: %.*s", number++, (int)(end - code), code);
		code = *end ? end + 1 : end;
	}
}

static void log_messages(GLuint name, bool program)
{
	GLint size = 0;
	char *text;

	if (program)
		glGetProgramiv(name, GL_INFO_LOG_LENGTH, &size);
	else
		glGetShaderiv(name, GL_INFO_LOG_LENGTH, &size);
	if (size <= 0)
		size = 2048;
	text = (char *)calloc(1, (size_t)size + 1);
	if (!text)
		return;
	if (program)
		glGetProgramInfoLog(name, size, NULL, text);
	else
		glGetShaderInfoLog(name, size, NULL, text);
	ERROR_LOG(LOG_G3D, "%s", text[0] ? text : "(unknown reason)");
	free(text);
}

static void begin_shader(glr_shader_t *s)
{
	const char *code = s->code;

	s->shader = glCreateShader(s->stage);
	glShaderSource(s->shader, 1, &code, NULL);
	glCompileShader(s->shader);
}

/* This waits for the driver. */
static void finish_shader(glr_shader_t *s)
{
	GLint success = 0;

	glGetShaderiv(s->shader, GL_COMPILE_STATUS, &success);
	if (success)
		return;
	s->failed = true;
	ERROR_LOG(LOG_G3D, "Error in shader compilation for: %s", s->desc);
	log_messages(s->shader, false);
	log_code(s->code);
}

static void name_outputs(const glr_program_t *p)
{
#ifndef USING_GLES2
	if (p->desc.dualSource)
	{
		/* Dual source alpha */
		glBindFragDataLocationIndexed(p->program, 0, 0, "fragColor0");
		glBindFragDataLocationIndexed(p->program, 0, 1, "fragColor1");
	}
	else if (gl_version_at_least(3, 0))
		glBindFragDataLocation(p->program, 0, "fragColor0");
#elif !PPSSPP_PLATFORM(IOS)
	if (gl_extensions.GLES3 && p->desc.dualSource)
	{
		/* For GLES2, we use gl_SecondaryFragColorEXT as fragColor1. */
		glBindFragDataLocationIndexedEXT(p->program, 0, 0, "fragColor0");
		glBindFragDataLocationIndexedEXT(p->program, 0, 1, "fragColor1");
	}
#endif
}

static void begin_program(glr_program_t *p)
{
	const glr_program_desc_t *desc = &p->desc;
	int i;

	p->program = glCreateProgram();
	glAttachShader(p->program, desc->vs->shader);
	glAttachShader(p->program, desc->fs->shader);
	for (i = 0; i < desc->numSemantics; i++)
		glBindAttribLocation(p->program, desc->semantics[i].location, desc->semantics[i].name);
	name_outputs(p);
	glLinkProgram(p->program);
}

static void finish_program(glr_runner_t *r, glr_program_t *p)
{
	const glr_program_desc_t *desc = &p->desc;
	GLint status = GL_FALSE;
	int i;

	glGetProgramiv(p->program, GL_LINK_STATUS, &status);
	r->linked++;
	if (p->firstSight)
		r->linkedInFrame++;
	if (status != GL_TRUE)
	{
		if (!desc->vs->failed && !desc->fs->failed)
		{
			ERROR_LOG(LOG_G3D, "Could not link program:");
			log_messages(p->program, true);
		}
		ERROR_LOG(LOG_G3D, "VS%s: %s", desc->vs->failed ? " (failed)" : "", desc->vs->desc);
		log_code(desc->vs->code);
		ERROR_LOG(LOG_G3D, "FS%s: %s", desc->fs->failed ? " (failed)" : "", desc->fs->desc);
		log_code(desc->fs->code);
		return;
	}

	glUseProgram(p->program);
	for (i = 0; i < desc->numUniforms; i++)
	{
		const glr_uniform_t *uniform = &desc->uniforms[i];
		const GLint location = glGetUniformLocation(p->program, uniform->name);

		if (location < 0 && uniform->required)
			WARN_LOG(LOG_G3D, "Required uniform '%s' is missing", uniform->name);
		if (location >= 0 && uniform->slot >= 0)
			glUniform1i(location, uniform->slot);
		desc->locations[i] = location;
	}
}

static void set_wrap_and_filter(glr_texture_t *t, GLenum filter)
{
	t->wrapS = GL_CLAMP_TO_EDGE;
	t->wrapT = GL_CLAMP_TO_EDGE;
	t->magFilter = filter;
	t->minFilter = filter;
	glTexParameteri(t->target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(t->target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexParameteri(t->target, GL_TEXTURE_MAG_FILTER, filter);
	glTexParameteri(t->target, GL_TEXTURE_MIN_FILTER, filter);
}

static void fill_texture(const glr_init_t *init)
{
	glr_texture_t *t = init->u.image.texture;
	const gl_format_t gl = gl_format_of(init->u.image.format);
	const int width = init->u.image.width, height = init->u.image.height, depth = init->u.image.depth;
	const int level = init->u.image.level;
	int blockSize = 0;

	if (depth > 1)
		glTexImage3D(t->target, level, gl.internal_format, width, height, depth, 0, gl.format, gl.type, init->u.image.data);
	else if (DataFormatIsBlockCompressed(init->u.image.format, &blockSize))
		glCompressedTexImage2D(t->target, level, gl.internal_format, width, height, 0, ((width + 3) & ~3) * ((height + 3) & ~3) * blockSize / 16, init->u.image.data);
	else
		glTexImage2D(t->target, level, gl.internal_format, width, height, 0, gl.format, gl.type, init->u.image.data);
	if (init->u.image.owned)
		FreeAlignedMemory(init->u.image.data);

	set_wrap_and_filter(t, GL_NEAREST);
	if (depth > 1)
		glTexParameteri(t->target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
}

static void finish_texture(const glr_init_t *init)
{
	glr_texture_t *t = init->u.finish.texture;

	if ((!gl_extensions.IsGLES || gl_extensions.GLES3) && init->u.finish.levels > 1)
		glTexParameteri(t->target, GL_TEXTURE_MAX_LEVEL, init->u.finish.levels - 1);
	t->maxLod = (float)init->u.finish.levels - 1;
	if (init->u.finish.generateMips)
		glGenerateMipmap(t->target);
}

/* ---- Framebuffers ---- */

static void make_target_texture(const glr_framebuffer_t *fb, glr_texture_t *t, GLint internalFormat, GLenum format, GLenum type, GLenum filter)
{
	glGenTextures(1, &t->texture);
	t->maxLod = 0.0f;
	glBindTexture(GL_TEXTURE_2D, t->texture);
	glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, fb->width, fb->height, 0, format, type, NULL);
	set_wrap_and_filter(t, filter);
	if (!gl_extensions.IsGLES || gl_extensions.GLES3)
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
}

static GLuint make_renderbuffer(const glr_framebuffer_t *fb, GLenum format)
{
	GLuint buffer = 0;

	glGenRenderbuffers(1, &buffer);
	glBindRenderbuffer(GL_RENDERBUFFER, buffer);
	glRenderbufferStorage(GL_RENDERBUFFER, format, fb->width, fb->height);
	return buffer;
}

/* Bind it all together */
static void attach_color(const glr_framebuffer_t *fb)
{
	glBindFramebuffer(GL_FRAMEBUFFER, fb->handle);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fb->color_texture.texture, 0);
}

static void attach_buffers(const glr_framebuffer_t *fb, GLuint depth, GLuint stencil)
{
	attach_color(fb);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, stencil);
}

static void attach_depth_texture(glr_framebuffer_t *fb)
{
	const bool es2 = gl_extensions.IsGLES && !gl_extensions.GLES3;
	const GLuint *texture = &fb->z_stencil_texture.texture;

	make_target_texture(fb, &fb->z_stencil_texture, es2 ? GL_DEPTH_STENCIL : GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, GL_NEAREST);
	attach_color(fb);
	if (es2)
	{
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, *texture, 0);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_TEXTURE_2D, *texture, 0);
	}
	else
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, *texture, 0);
}

static void attach_depth_stencil(glr_framebuffer_t *fb)
{
	const char *how = "a DEPTH24_STENCIL8 texture";
	const bool es = gl_extensions.IsGLES;

	if (es ? gl_extensions.OES_packed_depth_stencil && (gl_extensions.OES_depth_texture || gl_extensions.GLES3) : gl_version_at_least(3, 0))
		attach_depth_texture(fb);
	else if (!es || gl_extensions.OES_packed_depth_stencil)
	{
		/* 24-bit Z, 8-bit stencil combined */
		how = "DEPTH24_STENCIL8";
		fb->z_stencil_buffer = make_renderbuffer(fb, es ? GL_DEPTH24_STENCIL8_OES : GL_DEPTH24_STENCIL8);
		attach_buffers(fb, fb->z_stencil_buffer, fb->z_stencil_buffer);
	}
	else
	{
		/* TEGRA: 16/24-bit Z, separate 8-bit stencil */
		how = "separate stencil";
		fb->z_buffer = make_renderbuffer(fb, gl_extensions.OES_depth24 ? GL_DEPTH_COMPONENT24 : GL_DEPTH_COMPONENT16);
		fb->stencil_buffer = make_renderbuffer(fb, GL_STENCIL_INDEX8);
		attach_buffers(fb, fb->z_buffer, fb->stencil_buffer);
	}
	INFO_LOG(LOG_G3D, "Creating %d x %d FBO using %s", fb->width, fb->height, how);
}

static void log_status(GLenum status)
{
	if (status == GL_FRAMEBUFFER_UNSUPPORTED)
		ERROR_LOG(LOG_G3D, "GL_FRAMEBUFFER_UNSUPPORTED");
	else if (status == GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT)
		ERROR_LOG(LOG_G3D, "GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT");
}

#ifndef USING_GLES2
/* Before GL 3.0 and without its extension */
static void make_framebuffer_ext(glr_framebuffer_t *fb)
{
	glGenFramebuffersEXT(1, &fb->handle);
	glGenTextures(1, &fb->color_texture.texture);
	glBindTexture(GL_TEXTURE_2D, fb->color_texture.texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, fb->width, fb->height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	fb->color_texture.maxLod = 0.0f;
	set_wrap_and_filter(&fb->color_texture, GL_LINEAR);

	/* 24-bit Z, 8-bit stencil */
	glGenRenderbuffersEXT(1, &fb->z_stencil_buffer);
	glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, fb->z_stencil_buffer);
	glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_STENCIL_EXT, fb->width, fb->height);

	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fb->handle);
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, fb->color_texture.texture, 0);
	glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, fb->z_stencil_buffer);
	glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_STENCIL_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, fb->z_stencil_buffer);
	log_status(glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT));
	glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, 0);
}
#endif

static void make_framebuffer(glr_runner_t *r, glr_framebuffer_t *fb)
{
#ifndef USING_GLES2
	if (!gl_extensions.ARB_framebuffer_object && !gl_extensions.IsGLES)
	{
		if (gl_extensions.EXT_framebuffer_object)
			make_framebuffer_ext(fb);
	}
	else
#endif
	{
		GLenum status;

		glGenFramebuffers(1, &fb->handle);
		make_target_texture(fb, &fb->color_texture, GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE, GL_LINEAR);
		if (fb->z_stencil)
			attach_depth_stencil(fb);
		else
		{
			INFO_LOG(LOG_G3D, "Creating %d x %d FBO using no depth", fb->width, fb->height);
			attach_buffers(fb, 0, 0);
		}
		status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		if (status != GL_FRAMEBUFFER_COMPLETE && !fb->z_stencil)
		{
			/* Uh oh, maybe we need a z/stencil.  Platforms sometimes, right? */
			fb->z_stencil = true;
			attach_depth_stencil(fb);
			status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		}
		log_status(status);
		glBindRenderbuffer(GL_RENDERBUFFER, 0);
	}
	glBindTexture(GL_TEXTURE_2D, 0);
	r->drawHandle = fb->handle;
	r->readHandle = fb->handle;
}

void glr_runner_begin_programs(const glr_init_t *inits, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++)
	{
		if (inits[i].type == GLR_INIT_SHADER)
			begin_shader(inits[i].u.shader);
		else if (inits[i].type == GLR_INIT_PROGRAM)
			begin_program(inits[i].u.program);
	}
}

#ifndef GL_COMPLETION_STATUS_KHR
#define GL_COMPLETION_STATUS_KHR 0x91B1
#endif

bool glr_runner_programs_done(const glr_init_t *inits, size_t count)
{
	size_t i;

	if (!gl_extensions.KHR_parallel_shader_compile && !gl_extensions.ARB_parallel_shader_compile)
		return true;
	for (i = 0; i < count; i++)
	{
		GLint done = GL_TRUE;

		if (inits[i].type == GLR_INIT_PROGRAM)
			glGetProgramiv(inits[i].u.program->program, GL_COMPLETION_STATUS_KHR, &done);
		if (!done)
			return false;
	}
	return true;
}

void glr_runner_inits(glr_runner_t *r, const glr_init_t *inits, size_t count)
{
	const glr_texture_t *bound = NULL;
	size_t i;

	if (!count)
		return;
	push_group(r, 1, "InitSteps");
	glActiveTexture(GL_TEXTURE0);
	for (i = 0; i < count; i++)
	{
		const glr_init_t *init = &inits[i];
		glr_texture_t *texture = NULL;

		if (init->type == GLR_INIT_TEXTURE)
		{
			texture = init->u.texture;
			glGenTextures(1, &texture->texture);
		}
		else if (init->type == GLR_INIT_TEXTURE_IMAGE)
			texture = init->u.image.texture;
		else if (init->type == GLR_INIT_TEXTURE_FINISH)
			texture = init->u.finish.texture;
		if (texture && texture != bound)
		{
			glBindTexture(texture->target, texture->texture);
			bound = texture;
		}

		switch (init->type)
		{
		case GLR_INIT_FRAMEBUFFER:
			bound = NULL;
			make_framebuffer(r, init->u.framebuffer);
			break;
		case GLR_INIT_SHADER:
			finish_shader(init->u.shader);
			break;
		case GLR_INIT_PROGRAM:
			finish_program(r, init->u.program);
			break;
		case GLR_INIT_TEXTURE_IMAGE:
			fill_texture(init);
			break;
		case GLR_INIT_TEXTURE_FINISH:
			finish_texture(init);
			break;
		default:
			break;
		}
	}
	pop_group(r);
}

/* ---- Which framebuffer is bound ---- */

static void bind_framebuffer(glr_runner_t *r, bool read, GLuint handle)
{
	const bool separate = gl_extensions.IsGLES ? gl_extensions.GLES3 || gl_extensions.NV_framebuffer_blit : gl_extensions.ARB_framebuffer_object;
	GLuint *bound = separate && read ? &r->readHandle : &r->drawHandle;
	/* These have the same value for all the extensions. */
	const GLenum target = !separate ? GL_FRAMEBUFFER : (read ? GL_READ_FRAMEBUFFER : GL_DRAW_FRAMEBUFFER);

	if (*bound == handle)
		return;
#ifndef USING_GLES2
	if (!gl_extensions.ARB_framebuffer_object && !gl_extensions.IsGLES)
		glBindFramebufferEXT(target, handle);
	else
#endif
		glBindFramebuffer(target, handle);
	*bound = handle;
}

static void bind_backbuffer(glr_runner_t *r)
{
#ifndef USING_GLES2
	if (!gl_extensions.ARB_framebuffer_object && !gl_extensions.IsGLES)
	{
		if (gl_extensions.EXT_framebuffer_object)
			glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, g_defaultFBO);
	}
	else
#endif
		glBindFramebuffer(GL_FRAMEBUFFER, g_defaultFBO);
	r->drawHandle = 0;
	r->readHandle = 0;
}

/* ---- Rendering ---- */

#define UNKNOWN 0xFFFFFFFFu

/* What GL is set to within a step, so that nothing is set twice */
typedef struct render_state
{
	const glr_program_t *program;
	int slot;
	int attributes; /* bits */
	GLuint arrayBuffer;
	GLuint elementBuffer;
	int clipDistances;

	bool depth;
	bool stencil;
	bool blend;
	bool logic;
	bool cull;
	bool dither;
	bool depthClamp;

	GLuint colorMask;
	GLuint depthMask;
	GLuint depthFunc;
	GLuint blendEqColor;
	GLuint blendEqAlpha;
	GLuint blendSrcColor;
	GLuint blendDstColor;
	GLuint blendSrcAlpha;
	GLuint blendDstAlpha;
	GLuint logicOp;
	GLuint stencilWriteMask;
	GLuint stencilFunc;
	GLuint stencilRef;
	GLuint stencilCompareMask;
	GLuint stencilSFail;
	GLuint stencilZFail;
	GLuint stencilPass;
	GLuint frontFace;
	GLuint cullFace;

	glr_texture_t *textures[GLR_TEXTURE_SLOTS];
	glr_viewport_t viewport;
	glr_rect_t scissor;
} render_state_t;

static void enable(bool *is, bool want, GLenum what)
{
	if (*is == want)
		return;
	if (want)
		glEnable(what);
	else
		glDisable(what);
	*is = want;
}

static void color_mask(GLuint mask)
{
	glColorMask(mask & 1, (mask >> 1) & 1, (mask >> 2) & 1, (mask >> 3) & 1);
}

static void depth_range(float minZ, float maxZ)
{
#ifndef USING_GLES2
	if (!gl_extensions.IsGLES)
		glDepthRange(minZ, maxZ);
	else
#endif
		glDepthRangef(minZ, maxZ);
}

static void clear_depth(float z)
{
#ifndef USING_GLES2
	if (!gl_extensions.IsGLES)
		glClearDepth(z);
	else
#endif
		glClearDepthf(z);
}

static void set_depth(render_state_t *s, const glr_command_t *c)
{
	enable(&s->depth, c->u.depth.enabled != 0, GL_DEPTH_TEST);
	if (!c->u.depth.enabled)
		return;
	if (c->u.depth.write != s->depthMask)
	{
		glDepthMask(c->u.depth.write);
		s->depthMask = c->u.depth.write;
	}
	if (c->u.depth.func != s->depthFunc)
	{
		glDepthFunc(c->u.depth.func);
		s->depthFunc = c->u.depth.func;
	}
}

static void set_stencil(render_state_t *s, const glr_command_t *c)
{
	enable(&s->stencil, c->u.stencil.enabled != 0, GL_STENCIL_TEST);
	if (!c->u.stencil.enabled)
		return;
	if (c->u.stencil.func != s->stencilFunc || c->u.stencil.ref != s->stencilRef || c->u.stencil.compareMask != s->stencilCompareMask)
	{
		glStencilFunc(c->u.stencil.func, c->u.stencil.ref, c->u.stencil.compareMask);
		s->stencilFunc = c->u.stencil.func;
		s->stencilRef = c->u.stencil.ref;
		s->stencilCompareMask = c->u.stencil.compareMask;
	}
	if (c->u.stencil.sFail != s->stencilSFail || c->u.stencil.zFail != s->stencilZFail || c->u.stencil.pass != s->stencilPass)
	{
		glStencilOp(c->u.stencil.sFail, c->u.stencil.zFail, c->u.stencil.pass);
		s->stencilSFail = c->u.stencil.sFail;
		s->stencilZFail = c->u.stencil.zFail;
		s->stencilPass = c->u.stencil.pass;
	}
	if (c->u.stencil.writeMask != s->stencilWriteMask)
	{
		glStencilMask(c->u.stencil.writeMask);
		s->stencilWriteMask = c->u.stencil.writeMask;
	}
}

static void set_blend(render_state_t *s, const glr_command_t *c)
{
	if (c->u.blend.mask != s->colorMask)
	{
		color_mask(c->u.blend.mask);
		s->colorMask = c->u.blend.mask;
	}
	enable(&s->blend, c->u.blend.enabled != 0, GL_BLEND);
	if (!c->u.blend.enabled)
		return;
	if (s->blendEqColor != c->u.blend.funcColor || s->blendEqAlpha != c->u.blend.funcAlpha)
	{
		glBlendEquationSeparate(c->u.blend.funcColor, c->u.blend.funcAlpha);
		s->blendEqColor = c->u.blend.funcColor;
		s->blendEqAlpha = c->u.blend.funcAlpha;
	}
	if (s->blendSrcColor != c->u.blend.srcColor || s->blendDstColor != c->u.blend.dstColor || s->blendSrcAlpha != c->u.blend.srcAlpha || s->blendDstAlpha != c->u.blend.dstAlpha)
	{
		glBlendFuncSeparate(c->u.blend.srcColor, c->u.blend.dstColor, c->u.blend.srcAlpha, c->u.blend.dstAlpha);
		s->blendSrcColor = c->u.blend.srcColor;
		s->blendDstColor = c->u.blend.dstColor;
		s->blendSrcAlpha = c->u.blend.srcAlpha;
		s->blendDstAlpha = c->u.blend.dstAlpha;
	}
}

static void set_raster(render_state_t *s, const glr_command_t *c)
{
	enable(&s->cull, c->u.raster.cull != 0, GL_CULL_FACE);
	if (c->u.raster.cull)
	{
		if (s->frontFace != c->u.raster.frontFace)
		{
			glFrontFace(c->u.raster.frontFace);
			s->frontFace = c->u.raster.frontFace;
		}
		if (s->cullFace != c->u.raster.cullFace)
		{
			glCullFace(c->u.raster.cullFace);
			s->cullFace = c->u.raster.cullFace;
		}
	}
	enable(&s->dither, c->u.raster.dither != 0, GL_DITHER);
#ifndef USING_GLES2
	enable(&s->depthClamp, c->u.raster.depthClamp != 0, GL_DEPTH_CLAMP);
#endif
}

static void set_viewport(render_state_t *s, const glr_runner_t *r, const glr_command_t *c)
{
	const glr_viewport_t *v = &c->u.viewport;
	const float y = r->framebuffer ? v->y : r->framebufferHeight - v->y - v->h;

	/* TODO: Support FP viewports through glViewportArrays */
	if (s->viewport.x != v->x || s->viewport.y != y || s->viewport.w != v->w || s->viewport.h != v->h)
		glViewport((GLint)v->x, (GLint)y, (GLsizei)v->w, (GLsizei)v->h);
	if (s->viewport.minZ != v->minZ || s->viewport.maxZ != v->maxZ)
		depth_range(v->minZ, v->maxZ);
	s->viewport = *v;
	s->viewport.y = y;
}

static void set_scissor(render_state_t *s, const glr_runner_t *r, const glr_command_t *c)
{
	const glr_rect_t *rect = &c->u.scissor;
	const int y = r->framebuffer ? rect->y : r->framebufferHeight - rect->y - rect->h;

	if (s->scissor.x == rect->x && s->scissor.y == y && s->scissor.w == rect->w && s->scissor.h == rect->h)
		return;
	glScissor(rect->x, y, rect->w, rect->h);
	s->scissor = *rect;
	s->scissor.y = y;
}

static void clear(render_state_t *s, const glr_command_t *c)
{
	const glr_rect_t *scissor = &c->u.clear.scissor;

	/* Scissor test is on, and should be on after this. */
	if (scissor->w == 0)
		glDisable(GL_SCISSOR_TEST);
	else
	{
		glScissor(scissor->x, scissor->y, scissor->w, scissor->h);
		s->scissor = *scissor;
	}
	if (c->u.clear.colorMask != s->colorMask)
		color_mask(c->u.clear.colorMask);
	if (c->u.clear.mask & GL_COLOR_BUFFER_BIT)
	{
		float color[4];

		Uint8x4ToFloat4(color, c->u.clear.color);
		glClearColor(color[0], color[1], color[2], color[3]);
	}
	/* The write masks hold for clears too. At the start of a step they are what the last draw of another one left. */
	if (c->u.clear.mask & GL_DEPTH_BUFFER_BIT)
	{
		clear_depth(c->u.clear.z);
		if (s->depthMask == UNKNOWN)
		{
			glDepthMask(GL_TRUE);
			s->depthMask = GL_TRUE;
		}
	}
	if (c->u.clear.mask & GL_STENCIL_BUFFER_BIT)
	{
		glClearStencil(c->u.clear.stencil);
		if (s->stencilWriteMask == UNKNOWN)
		{
			glStencilMask(0xFF);
			s->stencilWriteMask = 0xFF;
		}
	}
	glClear(c->u.clear.mask);
	if (c->u.clear.colorMask != s->colorMask)
		color_mask(s->colorMask);
	if (scissor->w == 0)
		glEnable(GL_SCISSOR_TEST);
}

static void set_uniform(const glr_command_t *c)
{
	const GLint location = *c->u.uniform.location;
	const float *f = c->u.uniform.v.f;

	if (location < 0)
		return;
	switch (c->u.uniform.count)
	{
	case 1:
		glUniform1f(location, f[0]);
		break;
	case 2:
		glUniform2fv(location, 1, f);
		break;
	case 3:
		glUniform3fv(location, 1, f);
		break;
	case 4:
		glUniform4fv(location, 1, f);
		break;
	default:
		break;
	}
}

static void activate(render_state_t *s, int slot)
{
	if (slot == s->slot)
		return;
	glActiveTexture(GL_TEXTURE0 + slot);
	s->slot = slot;
}

static void bind_texture(render_state_t *s, int slot, glr_texture_t *t)
{
	activate(s, slot);
	if (!t)
		glBindTexture(GL_TEXTURE_2D, 0); /* Which target? Well we only use this one anyway... */
	else if (s->textures[slot] != t)
		glBindTexture(t->target, t->texture);
	s->textures[slot] = t;
}

static void bind_framebuffer_texture(render_state_t *s, const glr_command_t *c)
{
	glr_framebuffer_t *fb = c->u.framebuffer.framebuffer;
	const int slot = c->u.framebuffer.slot;

	switch (c->u.framebuffer.aspect)
	{
	case GL_COLOR_BUFFER_BIT:
		bind_texture(s, slot, &fb->color_texture);
		break;
	case GL_DEPTH_BUFFER_BIT:
	case GL_STENCIL_BUFFER_BIT:
		bind_texture(s, slot, &fb->z_stencil_texture);
		/* This should be uncommon, so always set the mode. */
		glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, c->u.framebuffer.aspect == GL_DEPTH_BUFFER_BIT ? GL_DEPTH_COMPONENT : GL_STENCIL_INDEX);
		break;
	default:
		activate(s, slot);
		s->textures[slot] = NULL;
		break;
	}
}

static void set_parameter(const glr_texture_t *t, GLenum *is, GLenum want, GLenum what)
{
	if (*is == want)
		return;
	glTexParameteri(t->target, what, want);
	*is = want;
}

static void set_parameter_f(const glr_texture_t *t, float *is, float want, GLenum what)
{
	if (*is == want)
		return;
	glTexParameterf(t->target, what, want);
	*is = want;
}

static void set_sampler(render_state_t *s, const glr_runner_t *r, const glr_command_t *c)
{
	const float anisotropy = c->u.sampler.anisotropy;
	glr_texture_t *t = s->textures[c->u.sampler.slot];

	activate(s, c->u.sampler.slot);
	if (!t)
		return;
	set_parameter(t, &t->wrapS, c->u.sampler.wrapS, GL_TEXTURE_WRAP_S);
	set_parameter(t, &t->wrapT, c->u.sampler.wrapT, GL_TEXTURE_WRAP_T);
	set_parameter(t, &t->magFilter, c->u.sampler.magFilter, GL_TEXTURE_MAG_FILTER);
	set_parameter(t, &t->minFilter, c->u.sampler.minFilter, GL_TEXTURE_MIN_FILTER);
	/* 0.0f means "don't care", used by callers that never want anisotropy. Note that we must only record the value when we
	 * actually set it, or we'd think we had reset the texture to something we never applied. */
	if (t->anisotropy != anisotropy && anisotropy != 0.0f && r->caps.anisoSupported)
	{
		/* Values above the device maximum are not allowed, and the minimum is 1.0. */
		glTexParameterf(t->target, GL_TEXTURE_MAX_ANISOTROPY_EXT, MAX(1.0f, MIN(anisotropy, r->maxAnisotropy)));
		t->anisotropy = anisotropy;
	}
}

static void set_lod(render_state_t *s, const glr_command_t *c)
{
	glr_texture_t *t = s->textures[c->u.lod.slot];

	activate(s, c->u.lod.slot);
	if (!t)
		return;
#ifndef USING_GLES2
	if (!gl_extensions.IsGLES)
		set_parameter_f(t, &t->lodBias, c->u.lod.lodBias, GL_TEXTURE_LOD_BIAS);
#endif
	set_parameter_f(t, &t->minLod, c->u.lod.minLod, GL_TEXTURE_MIN_LOD);
	set_parameter_f(t, &t->maxLod, c->u.lod.maxLod, GL_TEXTURE_MAX_LOD);
}

static void set_clip_distances(render_state_t *s, int count)
{
	for (; s->clipDistances < count; s->clipDistances++)
		glEnable(GL_CLIP_DISTANCE0 + s->clipDistances);
	while (s->clipDistances > count)
		glDisable(GL_CLIP_DISTANCE0 + --s->clipDistances);
}

static void bind_program(render_state_t *s, const glr_program_t *p)
{
	if (s->program == p)
		return;
	glUseProgram(p->program);
	s->program = p;
	set_clip_distances(s, p->desc.clipDistances);
}

static void draw(render_state_t *s, const glr_command_t *c)
{
	const glr_input_layout_t *layout = c->u.draw.layout;
	const int change = s->attributes ^ layout->mask;
	int i;

	if (c->u.draw.vertices->buffer != s->arrayBuffer)
	{
		s->arrayBuffer = c->u.draw.vertices->buffer;
		glBindBuffer(GL_ARRAY_BUFFER, s->arrayBuffer);
	}
	for (i = 0; change >> i; i++)
	{
		if (!(change & (1 << i)))
			continue;
		if (layout->mask & (1 << i))
			glEnableVertexAttribArray(i);
		else
			glDisableVertexAttribArray(i);
	}
	s->attributes = layout->mask;
	for (i = 0; i < layout->count; i++)
	{
		const glr_attribute_t *a = &layout->attributes[i];

		glVertexAttribPointer(a->location, a->count, a->type, a->normalized, layout->stride, (const void *)(uintptr_t)(c->u.draw.vertexOffset + a->offset));
	}

	if (!c->u.draw.indices)
	{
		glDrawArrays(c->u.draw.mode, 0, c->u.draw.count);
		return;
	}
	if (c->u.draw.indices->buffer != s->elementBuffer)
	{
		s->elementBuffer = c->u.draw.indices->buffer;
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, s->elementBuffer);
	}
	if (c->u.draw.maxIndex >= 0 && (!gl_extensions.IsGLES || gl_extensions.GLES3))
		glDrawRangeElements(c->u.draw.mode, 0, c->u.draw.maxIndex, c->u.draw.count, GL_UNSIGNED_SHORT, (const void *)(uintptr_t)c->u.draw.indexOffset);
	else
		glDrawElements(c->u.draw.mode, c->u.draw.count, GL_UNSIGNED_SHORT, (const void *)(uintptr_t)c->u.draw.indexOffset);
}

static void run_command(render_state_t *s, const glr_runner_t *r, const glr_command_t *c)
{
	switch (c->type)
	{
	case GLR_CMD_DEPTH:
		set_depth(s, c);
		break;
	case GLR_CMD_STENCIL:
		set_stencil(s, c);
		break;
	case GLR_CMD_BLEND:
		set_blend(s, c);
		break;
	case GLR_CMD_BLEND_COLOR:
		glBlendColor(c->u.blendColor.color[0], c->u.blendColor.color[1], c->u.blendColor.color[2], c->u.blendColor.color[3]);
		break;
	case GLR_CMD_LOGIC_OP:
#ifndef USING_GLES2
		enable(&s->logic, c->u.logic.enabled != 0, GL_COLOR_LOGIC_OP);
		if (c->u.logic.enabled && s->logicOp != c->u.logic.op)
		{
			glLogicOp(c->u.logic.op);
			s->logicOp = c->u.logic.op;
		}
#endif
		break;
	case GLR_CMD_UNIFORM_F:
		set_uniform(c);
		break;
	case GLR_CMD_UNIFORM_UI:
		if (*c->u.uniform.location >= 0)
			glUniform1uiv(*c->u.uniform.location, 1, &c->u.uniform.v.u);
		break;
	case GLR_CMD_UNIFORM_MATRIX:
		if (*c->u.matrix.location >= 0)
			glUniformMatrix4fv(*c->u.matrix.location, 1, GL_FALSE, c->u.matrix.m);
		break;
	case GLR_CMD_SAMPLER:
		set_sampler(s, r, c);
		break;
	case GLR_CMD_LOD:
		set_lod(s, c);
		break;
	case GLR_CMD_VIEWPORT:
		set_viewport(s, r, c);
		break;
	case GLR_CMD_SCISSOR:
		set_scissor(s, r, c);
		break;
	case GLR_CMD_RASTER:
		set_raster(s, c);
		break;
	case GLR_CMD_CLEAR:
		clear(s, c);
		break;
	case GLR_CMD_BIND_PROGRAM:
		bind_program(s, c->u.program.program);
		break;
	case GLR_CMD_BIND_TEXTURE:
		bind_texture(s, c->u.texture.slot, c->u.texture.texture);
		break;
	case GLR_CMD_BIND_FRAMEBUFFER:
		bind_framebuffer_texture(s, c);
		break;
	case GLR_CMD_DRAW:
		draw(s, c);
		break;
	default:
		break;
	}
}

/* Before steps that render */
static void begin_rendering(const glr_runner_t *r)
{
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_STENCIL_TEST);
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE);
	glDisable(GL_DITHER);
	glEnable(GL_SCISSOR_TEST);
#ifndef USING_GLES2
	if (!gl_extensions.IsGLES)
		glDisable(GL_COLOR_LOGIC_OP);
#endif
	if (r->vao)
		glBindVertexArray(r->vao);
}

static void end_rendering(const glr_runner_t *r)
{
	if (r->vao)
		glBindVertexArray(0);
	glDisable(GL_SCISSOR_TEST);
}

static void reset_state(render_state_t *s)
{
	int i;

	for (i = 0; s->attributes >> i; i++)
		if (s->attributes & (1 << i))
			glDisableVertexAttribArray(i);
	if (s->slot != 0)
		glActiveTexture(GL_TEXTURE0);
	if (s->arrayBuffer)
		glBindBuffer(GL_ARRAY_BUFFER, 0);
	if (s->elementBuffer)
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	enable(&s->depth, false, GL_DEPTH_TEST);
	enable(&s->stencil, false, GL_STENCIL_TEST);
	enable(&s->blend, false, GL_BLEND);
	enable(&s->cull, false, GL_CULL_FACE);
	enable(&s->dither, false, GL_DITHER);
#ifndef USING_GLES2
	enable(&s->depthClamp, false, GL_DEPTH_CLAMP);
	enable(&s->logic, false, GL_COLOR_LOGIC_OP);
#endif
	set_clip_distances(s, 0);
	if ((s->colorMask & 15) != 15)
		color_mask(15);
}

static void render(glr_runner_t *r, const glr_step_t *step)
{
	render_state_t s;
	size_t at = 0;

	r->framebuffer = step->u.render.framebuffer;
	r->framebufferHeight = r->framebuffer ? r->framebuffer->height : r->targetHeight;
	/* Without FBO_ARB / GLES3, this will collide with binding to read, but there's nothing in ES 2.0 that actually separate
	 * them anyway of course, so doesn't matter. */
	if (r->framebuffer)
		bind_framebuffer(r, false, r->framebuffer->handle);
	else
		bind_backbuffer(r);

	memset(&s, 0, sizeof(s));
	s.slot = -1;
	s.colorMask = UNKNOWN;
	s.depthMask = UNKNOWN;
	s.depthFunc = UNKNOWN;
	s.blendEqColor = UNKNOWN;
	s.blendSrcColor = UNKNOWN;
	s.logicOp = UNKNOWN;
	s.stencilWriteMask = UNKNOWN;
	s.stencilFunc = UNKNOWN;
	s.stencilSFail = UNKNOWN;
	s.frontFace = UNKNOWN;
	s.cullFace = UNKNOWN;
	s.viewport.w = -1.0f;
	s.viewport.minZ = -1.0f;
	s.scissor.w = -1;

	while (at < step->used)
	{
		const glr_command_t *c = (const glr_command_t *)(step->commands + at);

		run_command(&s, r, c);
		at += c->size;
	}
	reset_state(&s);
}

/* ---- Copies ---- */

static void blit(glr_runner_t *r, const glr_step_t *step)
{
	const glr_rect_t *src = &step->u.copy.srcRect;
	const glr_rect_t *dst = &step->u.copy.dstRect;
	const GLenum filter = step->u.copy.filter ? GL_LINEAR : GL_NEAREST;

	bind_framebuffer(r, false, step->u.copy.dst->handle);
	bind_framebuffer(r, true, step->u.copy.src->handle);
	if (gl_extensions.GLES3 || gl_extensions.ARB_framebuffer_object)
		glBlitFramebuffer(src->x, src->y, src->x + src->w, src->y + src->h, dst->x, dst->y, dst->x + dst->w, dst->y + dst->h, step->u.copy.aspect, filter);
#if defined(USING_GLES2) && defined(__ANDROID__) /* We only support this extension on Android, it's not even available on PC. */
	else if (gl_extensions.NV_framebuffer_blit)
		glBlitFramebufferNV(src->x, src->y, src->x + src->w, src->y + src->h, dst->x, dst->y, dst->x + dst->w, dst->y + dst->h, step->u.copy.aspect, filter);
#endif
	else
		ERROR_LOG(LOG_G3D, "Tried to blit without the capability");
}

/* TODO: Support depth copies. */
static void copy(const glr_step_t *step)
{
	const glr_rect_t *src = &step->u.copy.srcRect;
	const glr_rect_t *dst = &step->u.copy.dstRect;
	const GLuint from = step->u.copy.src->color_texture.texture;
	const GLuint to = step->u.copy.dst->color_texture.texture;

	if (step->u.copy.aspect != GL_COLOR_BUFFER_BIT)
		return;
#ifdef USING_GLES2
#if !PPSSPP_PLATFORM(IOS)
	glCopyImageSubDataOES(from, GL_TEXTURE_2D, 0, src->x, src->y, 0, to, GL_TEXTURE_2D, 0, dst->x, dst->y, 0, src->w, src->h, 1);
#endif
#else
	if (gl_extensions.ARB_copy_image)
		glCopyImageSubData(from, GL_TEXTURE_2D, 0, src->x, src->y, 0, to, GL_TEXTURE_2D, 0, dst->x, dst->y, 0, src->w, src->h, 1);
	/* Older, pre GL 4.x NVIDIA cards. */
	else if (gl_extensions.NV_copy_image)
		glCopyImageSubDataNV(from, GL_TEXTURE_2D, 0, src->x, src->y, 0, to, GL_TEXTURE_2D, 0, dst->x, dst->y, 0, src->w, src->h, 1);
#endif
}

/* ---- Reading back ---- */

static void pack_row_length(int pixels)
{
	/* Some drivers seem to require we specify this.  See #8254. */
	if (!gl_extensions.IsGLES || gl_extensions.GLES3)
		glPixelStorei(GL_PACK_ROW_LENGTH, pixels);
}

/* False if it isn't done, or doesn't work */
static bool collect_readback(glr_readback_t *d, int slot, size_t size)
{
	const GLenum status = glClientWaitSync(d->fences[slot], 0, 0);
	glr_readback_result_t *result = NULL;
	const void *mapped;

	if (status == GL_WAIT_FAILED)
	{
		glr_readback_fail(d);
		return false;
	}
	if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
		return false;
	glBindBuffer(GL_PIXEL_PACK_BUFFER, d->buffers[slot]);
	mapped = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, size, GL_MAP_READ_BIT);
	if (mapped)
	{
		bool whole;

		result = glr_readback_acquire(d, size);
		if (result)
		{
			result->rect = d->gpuRect;
			memcpy(result->pixels, mapped, size);
		}
		whole = glUnmapBuffer(GL_PIXEL_PACK_BUFFER) != 0;
		if (result && !whole)
		{
			glr_readback_unused(d, result);
			result = NULL;
		}
	}
	if (result)
		glr_readback_publish(d, result);
	else
		glr_readback_fail(d);
	glDeleteSync(d->fences[slot]);
	d->fences[slot] = NULL;
	d->sequence[slot] = 0;
	return !d->failed;
}

static void start_readback(glr_readback_t *d, int slot, size_t size)
{
	if (!d->buffers[slot])
	{
		glGenBuffers(1, &d->buffers[slot]);
		if (!d->buffers[slot])
		{
			glr_readback_fail(d);
			return;
		}
		glBindBuffer(GL_PIXEL_PACK_BUFFER, d->buffers[slot]);
		glBufferData(GL_PIXEL_PACK_BUFFER, size, NULL, GL_STREAM_READ);
	}
	else
		glBindBuffer(GL_PIXEL_PACK_BUFFER, d->buffers[slot]);
	glReadPixels(d->gpuRect.x, d->gpuRect.y, d->gpuRect.w, d->gpuRect.h, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	d->fences[slot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	if (d->fences[slot])
		d->sequence[slot] = ++d->submitted;
	else
		glr_readback_fail(d);
}

static void read_delayed(glr_readback_t *d, const glr_rect_t *rect)
{
	const size_t size = (size_t)rect->w * rect->h * 4;

	if (d->gpuRect.x != rect->x || d->gpuRect.y != rect->y || d->gpuRect.w != rect->w || d->gpuRect.h != rect->h)
	{
		glr_readback_delete_objects(d);
		d->gpuRect = *rect;
	}
	if (d->failed)
		return;
	/* Those that are done, the older one first */
	while (d->sequence[0] || d->sequence[1])
	{
		const int slot = !d->sequence[0] || (d->sequence[1] && d->sequence[1] < d->sequence[0]) ? 1 : 0;

		if (!collect_readback(d, slot, size))
			break;
	}
	if (!d->failed && !(d->sequence[0] && d->sequence[1]))
		start_readback(d, d->sequence[0] ? 1 : 0, size);
	glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
}

static void read_back(glr_runner_t *r, const glr_step_t *step)
{
	const glr_rect_t *rect = &step->u.readback.rect;
	glr_framebuffer_t *fb = step->u.readback.src;
	/* Always read back in 8888 format for the color aspect. */
	GLenum format = GL_RGBA;
	GLenum type = GL_UNSIGNED_BYTE;
	int pixelSize = 4;
	size_t size;

	bind_framebuffer(r, true, fb ? fb->handle : 0);
	if (fb && (gl_extensions.GLES3 || !gl_extensions.IsGLES))
		glReadBuffer(GL_COLOR_ATTACHMENT0);
#ifndef USING_GLES2
	if (step->u.readback.aspect & GL_DEPTH_BUFFER_BIT)
	{
		format = GL_DEPTH_COMPONENT;
		type = GL_FLOAT;
	}
	else if (step->u.readback.aspect & GL_STENCIL_BUFFER_BIT)
	{
		format = GL_STENCIL_INDEX;
		pixelSize = 1;
	}
#endif
	r->readbackAspect = step->u.readback.aspect;
	glPixelStorei(GL_PACK_ALIGNMENT, pixelSize);
	pack_row_length(step->u.readback.dest ? step->u.readback.stride : rect->w);
	size = (size_t)pixelSize * rect->w * rect->h;

	if (step->u.readback.delayed)
		read_delayed(fb->readback, rect);
	else if (step->u.readback.dest)
	{
		/* Straight into the destination: the recording thread waits for this readback. */
		glReadPixels(rect->x, rect->y, rect->w, rect->h, format, type, step->u.readback.dest);
	}
	else
	{
		if (size > r->readbackSize)
		{
			free(r->readback);
			r->readback = (u8 *)malloc(size);
			r->readbackSize = r->readback ? size : 0;
		}
		if (r->readback)
			glReadPixels(rect->x, rect->y, rect->w, rect->h, format, type, r->readback);
	}
	pack_row_length(0);
}

static void set_read(glr_read_t *read, glr_read_state_t state)
{
	retro_atomic_store_release_int(&read->state, state);
}

static void start_read(glr_runner_t *r, glr_read_t *read, const glr_framebuffer_t *fb)
{
	const glr_rect_t *rect = &read->rect;
	const size_t size = MAX((size_t)rect->w * rect->h * 4, 512 * 272 * 4);

	bind_framebuffer(r, true, fb->handle);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	if (!read->buffer)
		glGenBuffers(1, &read->buffer);
	glBindBuffer(GL_PIXEL_PACK_BUFFER, read->buffer);
	if (read->size < size)
		glBufferData(GL_PIXEL_PACK_BUFFER, size, NULL, GL_STREAM_READ);
	read->size = MAX(read->size, size);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	pack_row_length(rect->w);
	glReadPixels(rect->x, rect->y, rect->w, rect->h, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	pack_row_length(0);
	glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	read->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

/* With a wait if the GPU isn't done */
static void map_read(glr_read_t *read)
{
	if (read->fence)
		glDeleteSync(read->fence);
	read->fence = NULL;
	glBindBuffer(GL_PIXEL_PACK_BUFFER, read->buffer);
	read->mapped = (const u8 *)glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, (size_t)read->rect.w * read->rect.h * 4, GL_MAP_READ_BIT);
	glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	set_read(read, read->mapped ? GLR_READ_THERE : GLR_READ_FAILED);
}

static void unmap_read(glr_read_t *read)
{
	if (!read->mapped)
		return;
	glBindBuffer(GL_PIXEL_PACK_BUFFER, read->buffer);
	glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
	glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
	read->mapped = NULL;
}

void glr_runner_reads(glr_read_t *reads, int count)
{
	int i;

	for (i = 0; i < count; i++)
	{
		glr_read_t *read = &reads[i];
		const int state  = retro_atomic_load_acquire_int(&read->state);

		if (state == GLR_READ_RETURNED)
		{
			unmap_read(read);
			set_read(read, GLR_READ_FREE);
		}
		/* Without a fence its step hasn't been run. */
		else if (state == GLR_READ_ASKED && read->fence && glClientWaitSync(read->fence, 0, 0) != GL_TIMEOUT_EXPIRED)
			map_read(read);
	}
}

void glr_runner_drop_read(glr_read_t *read)
{
	unmap_read(read);
	if (read->fence)
		glDeleteSync(read->fence);
	if (read->buffer)
		glDeleteBuffers(1, &read->buffer);
	memset(read, 0, sizeof(*read));
	set_read(read, GLR_READ_FREE);
}

/* TODO: Maybe move data format conversion here, and always read back 8888. Drivers don't usually provide very optimized
 * conversion implementations, though some do. Just need to be careful about dithering, which may break Danganronpa. */
void glr_runner_copy_readback(const glr_runner_t *r, int width, int height, DataFormat format, int stride, u8 *pixels)
{
	const int bpp = (int)DataFormatSizeInBytes(format);
	int y;

	if (!r->readback || bpp <= 0 || !pixels)
	{
		/* Something went wrong during the read and no readback buffer was allocated, probably. */
		return;
	}
#ifndef USING_GLES2
	if (!(r->readbackAspect & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) && format != DATA_FORMAT_R8G8B8A8_UNORM)
#else
	if (format != DATA_FORMAT_R8G8B8A8_UNORM)
#endif
	{
		/* It is read without gaps. */
		ConvertFromRGBA8888(pixels, r->readback, stride, width, width, height, format);
		return;
	}
	for (y = 0; y < height; y++)
		memcpy(pixels + (size_t)y * stride * bpp, r->readback + (size_t)y * width * bpp, (size_t)width * bpp);
}

/* ---- Steps ---- */

void glr_runner_steps(glr_runner_t *r, const glr_step_t *steps)
{
	const glr_step_t *step;
	bool rendering = false;
	GLuint number = 10000;

	for (step = steps; step; step = step->next)
	{
		push_group(r, number++, step->tag);
		switch (step->type)
		{
		case GLR_STEP_RENDER:
			if (!step->used)
				break;
			if (!rendering)
				begin_rendering(r);
			rendering = true;
			render(r, step);
			break;
		case GLR_STEP_COPY:
			copy(step);
			break;
		case GLR_STEP_BLIT:
			/* The scissor test would hold for it. */
			if (rendering)
				end_rendering(r);
			rendering = false;
			blit(r, step);
			break;
		case GLR_STEP_READBACK:
			read_back(r, step);
			break;
		case GLR_STEP_START_READ:
			start_read(r, step->u.read.read, step->u.read.src);
			break;
		case GLR_STEP_FINISH_READ:
			if (retro_atomic_load_acquire_int(&step->u.read.read->state) == GLR_READ_ASKED)
				map_read(step->u.read.read);
			break;
		default:
			break;
		}
		pop_group(r);
	}
	if (rendering)
		end_rendering(r);
}
