// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/GPU/OpenGL/GLRenderManager.h"
#include "Common/GPU/thin3d.h"
#include "Core/System.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/PresentationCommon.h"
#include "GPU/GLES/FramebufferManagerGLES.h"

FramebufferManagerGLES::FramebufferManagerGLES(DrawContext *draw) :
	FramebufferManagerCommon(draw)
{
	needBackBufferYSwap_ = true;
}

void FramebufferManagerGLES::UpdateDownloadTempBuffer(VirtualFramebuffer *nvfb) {

	// Discard the previous contents of this buffer where possible.
	if (gl_extensions.GLES3) {
		draw_bind_target(draw_, nvfb->fbo, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, DRAW_LOAD_DONT_CARE, "UpdateDownloadTempBuffer");
	} else if (gl_extensions.IsGLES) {
		draw_bind_target(draw_, nvfb->fbo, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, "UpdateDownloadTempBuffer");
		gstate_c_dirty(DIRTY_BLEND_STATE);
	}
}

void FramebufferManagerGLES::NotifyDisplayResized() {
	FramebufferManagerCommon::NotifyDisplayResized();

	GLRenderManager *render = (GLRenderManager *)draw_native(draw_, DRAW_NATIVE_RENDER_MANAGER);
	render->Resize(g_CoreParameter.pixelWidth, g_CoreParameter.pixelHeight);
}

