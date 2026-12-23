/* (desktop OpenGL only: OpenGL ES builds have their own headers and gl3stub) */
#ifndef USING_GLES2

#include "Common/GPU/OpenGL/GLExtra.h"

GLEXTRABINDPROC glextra_BindFramebufferEXT;
GLEXTRABINDPROC glextra_BindRenderbufferEXT;
GLEXTRAGENPROC glextra_GenFramebuffersEXT;
GLEXTRAGENPROC glextra_GenRenderbuffersEXT;
GLEXTRADELETEPROC glextra_DeleteFramebuffersEXT;
GLEXTRARENDERBUFFERSTORAGEPROC glextra_RenderbufferStorageEXT;
GLEXTRAFRAMEBUFFERTEXTURE2DPROC glextra_FramebufferTexture2DEXT;
GLEXTRAFRAMEBUFFERRENDERBUFFERPROC glextra_FramebufferRenderbufferEXT;
GLEXTRACHECKFRAMEBUFFERSTATUSPROC glextra_CheckFramebufferStatusEXT;
GLEXTRAGETTEXTURESUBIMAGEPROC glextra_GetTextureSubImage;
GLEXTRACOPYIMAGESUBDATAPROC glextra_CopyImageSubDataNV;

void GLResolveSymbols(rglgen_proc_address_t proc)
{
	rglgen_resolve_symbols(proc);
	glextra_BindFramebufferEXT         = (GLEXTRABINDPROC)proc("glBindFramebufferEXT");
	glextra_BindRenderbufferEXT        = (GLEXTRABINDPROC)proc("glBindRenderbufferEXT");
	glextra_GenFramebuffersEXT         = (GLEXTRAGENPROC)proc("glGenFramebuffersEXT");
	glextra_GenRenderbuffersEXT        = (GLEXTRAGENPROC)proc("glGenRenderbuffersEXT");
	glextra_DeleteFramebuffersEXT      = (GLEXTRADELETEPROC)proc("glDeleteFramebuffersEXT");
	glextra_RenderbufferStorageEXT     = (GLEXTRARENDERBUFFERSTORAGEPROC)proc("glRenderbufferStorageEXT");
	glextra_FramebufferTexture2DEXT    = (GLEXTRAFRAMEBUFFERTEXTURE2DPROC)proc("glFramebufferTexture2DEXT");
	glextra_FramebufferRenderbufferEXT = (GLEXTRAFRAMEBUFFERRENDERBUFFERPROC)proc("glFramebufferRenderbufferEXT");
	glextra_CheckFramebufferStatusEXT  = (GLEXTRACHECKFRAMEBUFFERSTATUSPROC)proc("glCheckFramebufferStatusEXT");
	glextra_GetTextureSubImage         = (GLEXTRAGETTEXTURESUBIMAGEPROC)proc("glGetTextureSubImage");
	glextra_CopyImageSubDataNV         = (GLEXTRACOPYIMAGESUBDATAPROC)proc("glCopyImageSubDataNV");
}

#endif
