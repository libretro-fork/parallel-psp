// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/GPU/thin3d.h"
#include "GPU/Common/FramebufferManagerCommon.h"

// Everything a framebuffer needs goes through thin3d and the device core.
class FramebufferManagerD3D12 : public FramebufferManagerCommon {
public:
	explicit FramebufferManagerD3D12(Draw::DrawContext *draw) : FramebufferManagerCommon(draw) {}
};
