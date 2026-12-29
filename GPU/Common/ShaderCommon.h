// Copyright (c) 2015- PPSSPP Project.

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

#pragma once

#include "GPU/Common/DirtyFlags.h"
#include "GPU/Common/ShaderBindings.h"

namespace Draw {
	class DrawContext;
}

class ShaderManagerCommon {
public:
	ShaderManagerCommon(const ShaderManagerCommon &) = delete;
	ShaderManagerCommon &operator=(const ShaderManagerCommon &) = delete;
	ShaderManagerCommon(Draw::DrawContext *draw) : draw_(draw) {}
	virtual ~ShaderManagerCommon() {}

	virtual void ClearShaders() = 0;

	virtual void DeviceLost() = 0;
	virtual void DeviceRestore(Draw::DrawContext *draw) = 0;   // must set draw_ to draw

protected:
	Draw::DrawContext *draw_ = nullptr;
};
