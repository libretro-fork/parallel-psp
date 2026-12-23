#pragma once

/* Desktop OpenGL entry points the renderer calls that libretro-common's glsym does not
 * carry, and GLResolveSymbols(), which fills those and glsym's from one loader. */

#if defined(__APPLE__)
/* glsym brings the core profile's gl3.h: the compatibility names come from these. */
#ifndef GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#endif
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#endif
#include <glsym/glsym.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef GL_MAX_CLIP_DISTANCES_EXT
#define GL_MAX_CLIP_DISTANCES_EXT 0x0D32
#endif
#ifndef GL_MAX_CULL_DISTANCES_EXT
#define GL_MAX_CULL_DISTANCES_EXT 0x82F9
#endif
/* EXT_framebuffer_object's names, where the headers have only GL 3.0's. */
#ifndef GL_FRAMEBUFFER_EXT
#define GL_FRAMEBUFFER_EXT 0x8D40
#endif
#ifndef GL_RENDERBUFFER_EXT
#define GL_RENDERBUFFER_EXT 0x8D41
#endif
#ifndef GL_COLOR_ATTACHMENT0_EXT
#define GL_COLOR_ATTACHMENT0_EXT 0x8CE0
#endif
#ifndef GL_DEPTH_ATTACHMENT_EXT
#define GL_DEPTH_ATTACHMENT_EXT 0x8D00
#endif
#ifndef GL_STENCIL_ATTACHMENT_EXT
#define GL_STENCIL_ATTACHMENT_EXT 0x8D20
#endif
#ifndef GL_DEPTH_STENCIL_EXT
#define GL_DEPTH_STENCIL_EXT 0x84F9
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE_EXT
#define GL_FRAMEBUFFER_COMPLETE_EXT 0x8CD5
#endif
#ifndef GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EXT
#define GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT_EXT 0x8CD6
#endif
#ifndef GL_FRAMEBUFFER_UNSUPPORTED_EXT
#define GL_FRAMEBUFFER_UNSUPPORTED_EXT 0x8CDD
#endif

typedef void (APIENTRYP GLEXTRABINDPROC)(GLenum target, GLuint name);
typedef void (APIENTRYP GLEXTRAGENPROC)(GLsizei n, GLuint *names);
typedef void (APIENTRYP GLEXTRADELETEPROC)(GLsizei n, const GLuint *names);
typedef void (APIENTRYP GLEXTRARENDERBUFFERSTORAGEPROC)(GLenum target, GLenum internalformat, GLsizei width, GLsizei height);
typedef void (APIENTRYP GLEXTRAFRAMEBUFFERTEXTURE2DPROC)(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);
typedef void (APIENTRYP GLEXTRAFRAMEBUFFERRENDERBUFFERPROC)(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer);
typedef GLenum (APIENTRYP GLEXTRACHECKFRAMEBUFFERSTATUSPROC)(GLenum target);
typedef void (APIENTRYP GLEXTRAGETTEXTURESUBIMAGEPROC)(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLint zoffset,
	GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, GLsizei bufSize, void *pixels);
typedef void (APIENTRYP GLEXTRACOPYIMAGESUBDATAPROC)(GLuint srcName, GLenum srcTarget, GLint srcLevel, GLint srcX, GLint srcY, GLint srcZ,
	GLuint dstName, GLenum dstTarget, GLint dstLevel, GLint dstX, GLint dstY, GLint dstZ, GLsizei width, GLsizei height, GLsizei depth);

/* EXT_framebuffer_object, for contexts older than the framebuffer objects of GL 3.0. */
extern GLEXTRABINDPROC glextra_BindFramebufferEXT;
extern GLEXTRABINDPROC glextra_BindRenderbufferEXT;
extern GLEXTRAGENPROC glextra_GenFramebuffersEXT;
extern GLEXTRAGENPROC glextra_GenRenderbuffersEXT;
extern GLEXTRADELETEPROC glextra_DeleteFramebuffersEXT;
extern GLEXTRARENDERBUFFERSTORAGEPROC glextra_RenderbufferStorageEXT;
extern GLEXTRAFRAMEBUFFERTEXTURE2DPROC glextra_FramebufferTexture2DEXT;
extern GLEXTRAFRAMEBUFFERRENDERBUFFERPROC glextra_FramebufferRenderbufferEXT;
extern GLEXTRACHECKFRAMEBUFFERSTATUSPROC glextra_CheckFramebufferStatusEXT;
/* GL 4.5 and NV_copy_image. */
extern GLEXTRAGETTEXTURESUBIMAGEPROC glextra_GetTextureSubImage;
extern GLEXTRACOPYIMAGESUBDATAPROC glextra_CopyImageSubDataNV;

#define glBindFramebufferEXT glextra_BindFramebufferEXT
#define glBindRenderbufferEXT glextra_BindRenderbufferEXT
#define glGenFramebuffersEXT glextra_GenFramebuffersEXT
#define glGenRenderbuffersEXT glextra_GenRenderbuffersEXT
#define glDeleteFramebuffersEXT glextra_DeleteFramebuffersEXT
#define glRenderbufferStorageEXT glextra_RenderbufferStorageEXT
#define glFramebufferTexture2DEXT glextra_FramebufferTexture2DEXT
#define glFramebufferRenderbufferEXT glextra_FramebufferRenderbufferEXT
#define glCheckFramebufferStatusEXT glextra_CheckFramebufferStatusEXT
#define glGetTextureSubImage glextra_GetTextureSubImage
#define glCopyImageSubDataNV glextra_CopyImageSubDataNV

/* Every entry point past GL 1.1, from the context's own loader: call it with the context
 * current before any other GL call. What the context lacks stays null. */
void GLResolveSymbols(rglgen_proc_address_t proc);

#ifdef __cplusplus
}
#endif
