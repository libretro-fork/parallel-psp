/* Copyright (c) 2021- PPSSPP Project.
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

#pragma once

/* From the rasterizer's vectors to those of the functions for pixels and texels */

#include "Common/Math/simd.h"
#include "GPU/Math3D.h"

namespace Rasterizer {

typedef v4s Vec4IntArg;
typedef v4s Vec4IntResult;

#if PPSSPP_ARCH(SSE2) || PPSSPP_ARCH(ARM_NEON)
static inline v4s ToVec4IntArg(const Math3D::Vec4<int> &a) { return a.ivec; }
#else
static inline v4s ToVec4IntArg(const Math3D::Vec4<int> &a) { return v4s_load(a.AsArray()); }
#endif
static inline v4s ToVec4IntArg(v4s a) { return a; }
static inline v4s ToVec4IntResult(const Math3D::Vec4<int> &a) { return ToVec4IntArg(a); }

}
