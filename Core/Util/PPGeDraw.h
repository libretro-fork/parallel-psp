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
/* A small drawing API for what the core shows over a game: message boxes, the keyboard, the list of saved
 * data. It goes through the GE, so that it doesn't need to care about backends. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/Serializer.h"

enum
{
	PPGE_ALIGN_LEFT    = 0x00,
	PPGE_ALIGN_RIGHT   = 0x01,
	PPGE_ALIGN_HCENTER = 0x02,

	PPGE_ALIGN_TOP     = 0x00,
	PPGE_ALIGN_BOTTOM  = 0x10,
	PPGE_ALIGN_VCENTER = 0x20,

	PPGE_ALIGN_CENTER  = 0x22
};

enum
{
	PPGE_LINE_NONE         = 0,
	PPGE_LINE_USE_ELLIPSIS = 1,  /* for what is too long */
	PPGE_LINE_WRAP_WORD    = 2
};

typedef struct
{
	int align;         /* PPGE_ALIGN_* */
	float scale;
	u32 color;
	bool has_shadow;
	u32 shadow_color;
} ppge_style_t;

/* A PNG that is a texture while it's drawn, and a while after. */
typedef struct ppge_image
{
	struct ppge_image *next;  /* the loaded ones */
	char path[256];           /* "" if it's in guest memory: */
	u32 png;
	size_t size;
	u32 texture;              /* 0 while it isn't loaded */
	int width;
	int height;
	int last_frame;
	u64 hash;                 /* of the pixels it was loaded with last */
	bool load_failed;
} ppge_image_t;

/* Takes the guest's kernel memory for the display list, and loads the atlas with the font. */
void __PPGeInit(void);
void __PPGeDoState(PointerWrap *p);
void __PPGeShutdown(void);

/* All the drawing goes between these two. PPGeEnd() has the GE run it. */
void PPGeBegin(void);
void PPGeEnd(void);

/* How much of the text, which is at most max_size bytes, comes before anything that isn't UTF-8 */
int PPGeTextLength(const char *text, size_t max_size);
/* The size of the text. w and h may be NULL. */
void PPGeMeasureText(float *w, float *h, const char *text, float scale, int wrap_type, int wrap_width);
void PPGeDrawText(const char *text, float x, float y, const ppge_style_t *style);
/* Text that doesn't fit wrap_height, if that isn't 0, gets smaller, and loses its end if that isn't enough. */
void PPGeDrawTextWrapped(const char *text, float x, float y, float wrap_width, float wrap_height, const ppge_style_t *style);

/* One of the atlas, "I_CROSS" */
void PPGeDrawAtlasImage(const char *name, float x, float y, float w, float h, const ppge_style_t *style);
/* The texture that is set, of tw x th pixels */
void PPGeDrawImage(float x, float y, float w, float h, float u1, float v1, float u2, float v2, int tw, int th, u32 color);
void PPGeDrawRect(float x1, float y1, float x2, float y2, u32 color);

/* x2 and y2 are exclusive. */
void PPGeScissor(int x1, int y1, int x2, int y2);
void PPGeScissorReset(void);

void PPGeSetDefaultTexture(void);
void PPGeDisableTexture(void);

void PPGeNotifyFrame(void);
/* What is at PPGE_ATLAS_FAKE_ADDRESS */
const u8 *PPGeAtlasGetData(void);

/* NULL without memory for it */
ppge_image_t *ppge_image_from_file(const char *path);
ppge_image_t *ppge_image_from_memory(u32 png, size_t size);
void ppge_image_free(ppge_image_t *image);
/* Without giving back the texture's memory, which a state that was loaded has replaced. */
void ppge_image_forget(ppge_image_t *image);
/* After a state was loaded, for an image there was before that: goes on with the texture of from, which is the
 * same one in the state, if that has the same pixels. */
void ppge_image_resume(ppge_image_t *image, ppge_image_t *from);
/* Loads it if it isn't. */
bool ppge_image_valid(ppge_image_t *image);
void ppge_image_set_texture(ppge_image_t *image);
void ppge_image_do_state(PointerWrap *p, ppge_image_t *image);
