/* Copyright (c) 2022- PPSSPP Project. */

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

/* Queues what is drawn, and has threads draw it in tiles of the screen */

#include "GPU/Software/Rasterizer.h"
#include "GPU/Software/SoftDirty.h"

typedef struct BinManager BinManager;

#ifdef __cplusplus
extern "C" {
#endif

BinManager *binner_create(void);
void binner_free(BinManager *binner);

/* Brings the current state up to date with the GE's, for what is dirty. */
void binner_update_state(BinManager *binner);
const RasterizerState *binner_state(BinManager *binner);

void binner_set_dirty(BinManager *binner, SoftDirty flags);
void binner_clear_dirty(BinManager *binner, SoftDirty flags);
SoftDirty binner_get_dirty(const BinManager *binner);

/* A CLUT of 1024 bytes was loaded. */
void binner_update_clut(BinManager *binner, const void *src);
/* TEXFLUSH empties the GE's texture cache, which self-texturing can see. */
void binner_notify_tex_flush(BinManager *binner);

void binner_add_triangle(BinManager *binner, const VertexData *v0, const VertexData *v1, const VertexData *v2);
void binner_add_clear_rect(BinManager *binner, const VertexData *v0, const VertexData *v1);
void binner_add_rect(BinManager *binner, const VertexData *v0, const VertexData *v1);
void binner_add_sprite(BinManager *binner, const VertexData *v0, const VertexData *v1);
void binner_add_line(BinManager *binner, const VertexData *v0, const VertexData *v1);
void binner_add_point(BinManager *binner, const VertexData *v0);

/* Draws everything and waits for it. */
void binner_flush(BinManager *binner);
bool binner_has_pending_write(const BinManager *binner, u32 start, u32 stride, u32 w, u32 h);
/* Assumes you've also checked for a write (writes are partial so are automatically reads.) */
bool binner_has_pending_read(const BinManager *binner, u32 start, u32 stride, u32 w, u32 h);

#ifdef __cplusplus
}
#endif
