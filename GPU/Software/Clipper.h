/* Copyright (c) 2013- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#pragma once

#include "GPU/Software/BinManager.h"
#include "GPU/Software/SoftVertex.h"

void clip_point(const ClipVertexData *v0, BinManager *binner);
void clip_line(const ClipVertexData *v0, const ClipVertexData *v1, BinManager *binner);
/* reversed means the vertices are in the opposite order of how the GE takes the triangle. */
void clip_triangle(const ClipVertexData *v0, const ClipVertexData *v1, const ClipVertexData *v2, const ClipVertexData *provoking, BinManager *binner, bool reversed);
void clip_rect(const ClipVertexData *v0, const ClipVertexData *v1, BinManager *binner);

/* Immediate-mode vertices carry screen x and y in their clip position, so only z culls them. */
void clip_set_cull_xy(bool cull);
