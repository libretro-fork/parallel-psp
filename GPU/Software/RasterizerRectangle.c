/* See comment in header for the purpose of the code in this file. */

#include <retro_posix_source.h>

#include <math.h>
#include <stdlib.h>
#include <retro_miscellaneous.h>

#include "Common/Data/Convert/ColorConv.h"
#include "Core/CompatFlags.h"
#include "Core/HLE/sceUtility.h"
#include "GPU/GPUState.h"
#include "GPU/Software/BinManager.h"
#include "GPU/Software/RasterizerRectangle.h"

/* This is essentially what blending gives with fixed src.a / 1 - src.a factors and the ADD equation.
 * It allows us to skip round trips between 32-bit and 16-bit color values. */
static INLINE u32 standard_alpha_blend(u32 source, u32 dst)
{
	const int alpha = (int)(source >> 24);
	const v4s one   = v4s_splat(1);
	const v4s s     = v4s_mul16(v4s_add(v4s_shl(v4s_from_rgba(source), 1), one), v4s_splat(2 * alpha + 1));
	const v4s d     = v4s_mul16(v4s_add(v4s_shl(v4s_from_rgba(dst), 1), one), v4s_splat(2 * (255 - alpha) + 1));

	return v4s_to_rgba(v4s_add(v4s_shr(s, 10), v4s_shr(d, 10))) & 0xFFFFFF;
}

/* Through mode, with the specific Darkstalker settings. Because of the check for alpha, this only supports
 * src.a / 1-src.a blending. The stencil stays. */
static FORCE_INLINE void blend_pixel(GEBufferFormat fmt, bool alphaBlend, void *pixel, u32 color)
{
	u16 *pixel16     = (u16 *)pixel;
	u32 *pixel32     = (u32 *)pixel;
	const bool blend = alphaBlend && (color >> 24) != 255;

	switch (fmt)
	{
	case GE_FORMAT_565:
		if (blend)
			color = standard_alpha_blend(color, RGB565ToRGBA8888(*pixel16));
		*pixel16 = RGBA8888ToRGB565(color);
		break;
	case GE_FORMAT_5551:
		if (blend)
			color = standard_alpha_blend(color, RGBA5551ToRGBA8888(*pixel16));
		*pixel16 = RGBA8888ToRGBA555X(color) | (*pixel16 & 0x8000);
		break;
	case GE_FORMAT_4444:
		if (blend)
			color = standard_alpha_blend(color, RGBA4444ToRGBA8888(*pixel16));
		*pixel16 = RGBA8888ToRGBA444X(color) | (*pixel16 & 0xF000);
		break;
	default:
		if (blend)
			color = standard_alpha_blend(color, *pixel32);
		*pixel32 = (color & 0xFFFFFF) | (*pixel32 & 0xFF000000);
		break;
	}
}

/* Check if we can safely ignore the alpha test, assuming standard alpha blending. */
static INLINE bool alpha_test_is_needless(const PixelFuncID *pixelID)
{
	switch ((GEComparison)pixelID->alphaTestFunc)
	{
	case GE_COMP_NEVER:
	case GE_COMP_EQUAL:
	case GE_COMP_LESS:
	case GE_COMP_LEQUAL:
		return false;

	case GE_COMP_ALWAYS:
		return true;

	case GE_COMP_NOTEQUAL:
	case GE_COMP_GREATER:
	case GE_COMP_GEQUAL:
		if (pixelID->alphaTestRef != 0 || pixelID->hasAlphaTestMask)
			return false;
		return true;
	}

	return false;
}

static bool use_blend_pixel(const PixelFuncID *pixelID)
{
	if (pixelID->clearMode || pixelID->colorTest || pixelID->stencilTest)
		return false;
	if (!alpha_test_is_needless(pixelID) || pixelID->depthTestFunc != GE_COMP_ALWAYS)
		return false;
	/* We skip blending when alpha = FF, so we can't allow other blend modes. */
	if (pixelID->alphaBlend)
	{
		if (pixelID->alphaBlendEq != GE_BLENDMODE_MUL_AND_ADD || pixelID->alphaBlendSrc != PIXEL_BLEND_SRCALPHA)
			return false;
		if (pixelID->alphaBlendDst != PIXEL_BLEND_INVSRCALPHA)
			return false;
	}
	if (pixelID->depthWrite || pixelID->applyFog)
		return false;
	if (pixelID->dithering || pixelID->applyLogicOp || pixelID->applyColorWriteMask)
		return false;

	return true;
}

/* Modulate weights slightly on the tex color, by adding one to prim and dividing by 256. */
static INLINE v4s modulate_rgba(v4s prim_color, v4s tex_color, bool doubling)
{
	const v4s out = v4s_mul16(tex_color, v4s_add(prim_color, v4s_splat(1)));
	return doubling ? v4s_with_lane3(v4s_shr(out, 7), v4s_shr(out, 8)) : v4s_shr(out, 8);
}

/* The pixels from pos0 to before pos1, and the texel at pos0 */
typedef struct sprite_t
{
	const RasterizerState *state;
	fetch_func_t fetch;
	DrawingCoords pos0;
	DrawingCoords pos1;
	int s;
	int t;
	int ds;
	int dt;
	u32 color;
	/* The color doesn't change the texel. */
	bool isWhite;
	/* Pixels with an alpha of zero aren't drawn. */
	bool alphaTestZero;
} sprite_t;

static FORCE_INLINE void draw_sprite_tex(const sprite_t *sprite, GEBufferFormat fmt, bool isWhite, bool alphaBlend)
{
	const RasterizerState *state = sprite->state;
	const fetch_func_t fetch     = sprite->fetch;
	const int pixelSize          = fmt == GE_FORMAT_8888 ? 4 : 2;
	const v4s c0                 = v4s_from_rgba(sprite->color);
	const bool doubling          = state->samplerID.useColorDoubling;
	const bool alphaTestZero     = alphaBlend || sprite->alphaTestZero;
	int t                        = sprite->t;
	int x, y;

	for (y = sprite->pos0.y; y < sprite->pos1.y; y++, t += sprite->dt)
	{
		u8 *pixel = fb.data + (sprite->pos0.x + y * state->pixelID.cached.framebufStride) * pixelSize;
		int s     = sprite->s;

		for (x = sprite->pos0.x; x < sprite->pos1.x; x++, s += sprite->ds, pixel += pixelSize)
		{
			v4s color = fetch(s, t, state->texptr[0], state->texbufw[0], 0, &state->samplerID);

			if (!isWhite)
				color = modulate_rgba(c0, color, doubling);
			if (!alphaTestZero || v4s_lane(color, 3) != 0)
				blend_pixel(fmt, alphaBlend, pixel, v4s_to_rgba(color));
		}
	}
}

static FORCE_INLINE void draw_sprite_color(const sprite_t *sprite, GEBufferFormat fmt, bool alphaBlend)
{
	const int pixelSize = fmt == GE_FORMAT_8888 ? 4 : 2;
	int x, y;

	for (y = sprite->pos0.y; y < sprite->pos1.y; y++)
	{
		u8 *pixel = fb.data + (sprite->pos0.x + y * sprite->state->pixelID.cached.framebufStride) * pixelSize;

		for (x = sprite->pos0.x; x < sprite->pos1.x; x++, pixel += pixelSize)
			blend_pixel(fmt, alphaBlend, pixel, sprite->color);
	}
}

/* A function for each format, so that what depends on it isn't in the loops */
#define DRAW_SPRITE(name, fmt) \
static void name(const sprite_t *sprite) \
{ \
	const bool alphaBlend = sprite->state->pixelID.alphaBlend; \
\
	if (!sprite->state->enableTextures) \
	{ \
		if (!alphaBlend) \
			draw_sprite_color(sprite, fmt, false); \
		else if ((sprite->color >> 24) != 0) \
			draw_sprite_color(sprite, fmt, true); \
	} \
	else if (sprite->isWhite) \
	{ \
		if (alphaBlend) \
			draw_sprite_tex(sprite, fmt, true, true); \
		else \
			draw_sprite_tex(sprite, fmt, true, false); \
	} \
	else if (alphaBlend) \
		draw_sprite_tex(sprite, fmt, false, true); \
	else \
		draw_sprite_tex(sprite, fmt, false, false); \
}
DRAW_SPRITE(draw_sprite_565, GE_FORMAT_565)
DRAW_SPRITE(draw_sprite_5551, GE_FORMAT_5551)
DRAW_SPRITE(draw_sprite_4444, GE_FORMAT_4444)
DRAW_SPRITE(draw_sprite_8888, GE_FORMAT_8888)
#undef DRAW_SPRITE

void draw_sprite(const VertexData *v0, const VertexData *v1, const BinCoords *range, const RasterizerState *state)
{
	const PixelFuncID *pixelID    = &state->pixelID;
	const SamplerID *samplerID    = &state->samplerID;
	const DrawingCoords scissorTL = screen_to_drawing(range->x1, range->y1);
	const DrawingCoords scissorBR = screen_to_drawing(range->x2, range->y2);
	const int z                   = v1->screenpos.z;
	const v4s c0                  = v4s_from_rgba(v1->color0);
	sprite_t sprite;
	bool fast                     = use_blend_pixel(pixelID);
	int x, y;

	/* Since it's flat, we can check depth range early.  Matters for earlyZChecks. */
	if (pixelID->applyDepthRange && (z < pixelID->cached.minz || z > pixelID->cached.maxz))
		return;

	sprite.state         = state;
	sprite.color         = v1->color0;
	sprite.alphaTestZero = pixelID->alphaTestFunc != GE_COMP_ALWAYS;
	sprite.pos0          = screen_to_drawing(v0->screenpos.x, v0->screenpos.y);
	/* Include the ending pixel based on its center, not start. */
	sprite.pos1          = screen_to_drawing(v1->screenpos.x + 7, v1->screenpos.y + 7);

	sprite.s             = 0;
	sprite.t             = 0;
	sprite.ds            = 0;
	sprite.dt            = 0;
	if (state->enableTextures)
	{
		/* 1:1 (but with mirror support) texture mapping! The texel is the one at the first pixel's center. */
		sprite.ds    = v1->tex[0] > v0->tex[0] ? 1 : -1;
		sprite.dt    = v1->tex[1] > v0->tex[1] ? 1 : -1;
		sprite.s     = (int)floorf(v0->tex[0] + 0.5f * sprite.ds);
		sprite.t     = (int)floorf(v0->tex[1] + 0.5f * sprite.dt);
		/* We won't flush, since we compile all samplers together. */
		sprite.fetch = sampler_fetch_func(samplerID, NULL);

		if (sprite.pos0.x < scissorTL.x)
			sprite.s += (scissorTL.x - sprite.pos0.x) * sprite.ds;
		if (sprite.pos0.y < scissorTL.y)
			sprite.t += (scissorTL.y - sprite.pos0.y) * sprite.dt;

		/* White doesn't change the texel, unless color doubling doubles it (gpu/probe exp53). */
		sprite.isWhite = samplerID->texFunc == GE_TEXFUNC_REPLACE || (v1->color0 == 0xFFFFFFFF && !samplerID->useColorDoubling);
		fast           = fast && samplerID->useTextureAlpha
				&& (samplerID->texFunc == GE_TEXFUNC_MODULATE || (samplerID->texFunc == GE_TEXFUNC_REPLACE && !samplerID->useColorDoubling));
	}

	sprite.pos0.x = MAX(sprite.pos0.x, scissorTL.x);
	sprite.pos0.y = MAX(sprite.pos0.y, scissorTL.y);
	sprite.pos1.x = MIN(sprite.pos1.x, scissorBR.x + 1);
	sprite.pos1.y = MIN(sprite.pos1.y, scissorBR.y + 1);

	if (fast)
	{
		switch (pixelID->fbFormat)
		{
		case GE_FORMAT_565:
			draw_sprite_565(&sprite);
			break;
		case GE_FORMAT_5551:
			draw_sprite_5551(&sprite);
			break;
		case GE_FORMAT_4444:
			draw_sprite_4444(&sprite);
			break;
		default:
			draw_sprite_8888(&sprite);
			break;
		}
	}
	else
	{
		const float scaleS = 1.0f / (float)(1 << samplerID->width0Shift);
		const float scaleT = 1.0f / (float)(1 << samplerID->height0Shift);
		float t            = state->enableTextures ? sprite.t * scaleT : 0.0f;

		/* Not really that fast but faster than triangle. */
		for (y = sprite.pos0.y; y < sprite.pos1.y; y++)
		{
			float s = state->enableTextures ? sprite.s * scaleS : 0.0f;

			for (x = sprite.pos0.x; x < sprite.pos1.x; x++)
			{
				if (!pixelID->earlyZChecks || depth_test_passed((GEComparison)pixelID->depthTestFunc, x, y, pixelID->cached.depthbufStride, (u16)z))
				{
					v4s color = c0;

					if (state->enableTextures)
						color = state->nearest(s, t, c0, state->texptr, state->texbufw, 0, 0, samplerID);
					state->drawPixel(x, y, z, 255, color, pixelID);
				}
				if (state->enableTextures)
					s += sprite.ds * scaleS;
			}
			if (state->enableTextures)
				t += sprite.dt * scaleT;
		}
	}
}

static bool g_needsClearAfterDialog;

static INLINE bool no_clamp_or_wrap(const RasterizerState *state, const float *tc)
{
	if (tc[0] < 0 || tc[1] < 0)
		return false;
	if (state->samplerID.cached.sizes[0].w > 512 || state->samplerID.cached.sizes[0].h > 512)
		return false;
	return tc[0] <= state->samplerID.cached.sizes[0].w && tc[1] <= state->samplerID.cached.sizes[0].h;
}

/* Returns true if the normal path should be skipped. */
bool rectangle_fast_path(const VertexData *v0, const VertexData *v1, BinManager *binner)
{
	const RasterizerState *state = binner_state(binner);
	int xdiff, ydiff, udiff, vdiff;
	bool orient_check, state_check, coord_check, subpixel_check;

	g_DarkStalkerStretch = DS_STRETCH_OFF;

	/* Eliminate the stretch blit in DarkStalkers.
	 * We compensate for that when blitting the framebuffer in SoftGpu.cpp. */
	if (psp_compat_flags()->DarkStalkersPresentHack && v0->tex[0] == 64.0f && v0->tex[1] == 16.0f && v1->tex[0] == 448.0f && v1->tex[1] == 240.0f)
	{
		/* check for save/load dialog. */
		if (!currentDialogActive)
		{
			if (v0->screenpos.x + gstate_offset_x16() == 0x7100 && v0->screenpos.y + gstate_offset_y16() == 0x7780 && v1->screenpos.x + gstate_offset_x16() == 0x8f00 && v1->screenpos.y + gstate_offset_y16() == 0x8880)
				g_DarkStalkerStretch = DS_STRETCH_WIDE;
			else if (v0->screenpos.x + gstate_offset_x16() == 0x7400 && v0->screenpos.y + gstate_offset_y16() == 0x7780 && v1->screenpos.x + gstate_offset_x16() == 0x8C00 && v1->screenpos.y + gstate_offset_y16() == 0x8880)
				g_DarkStalkerStretch = DS_STRETCH_NORMAL;
			else
				return false;
			if (g_needsClearAfterDialog)
			{
				SoftDirty texDirty;
				VertexData newV1;

				g_needsClearAfterDialog = false;
				/* Afterwards, we also need to clear the actual destination. Can do a fast rectfill.
				 * The binner's state was computed with texturing on, so recompute it around the sprite. */
				texDirty = SOFT_DIRTY_SAMPLER_BASIC | SOFT_DIRTY_SAMPLER_TEXLIST | SOFT_DIRTY_RAST_TEX | SOFT_DIRTY_BINNER_OVERLAP;
				gstate.textureMapEnable &= ~1;
				binner_set_dirty(binner, texDirty);
				binner_update_state(binner);
				newV1 = *v1;
				newV1.color0 = 0xFF000000;
				binner_add_sprite(binner, v0, &newV1);
				gstate.textureMapEnable |= 1;
				binner_set_dirty(binner, texDirty);
			}
			return true;
		}
		else
			g_needsClearAfterDialog = true;
	}

	/* Check for 1:1 texture mapping. In that case we can call draw_sprite(). */
	xdiff = v1->screenpos.x - v0->screenpos.x;
	ydiff = v1->screenpos.y - v0->screenpos.y;
	udiff = (int)((v1->tex[0] - v0->tex[0]) * (float)SCREEN_SCALE_FACTOR);
	vdiff = (int)((v1->tex[1] - v0->tex[1]) * (float)SCREEN_SCALE_FACTOR);

	/* Currently only works for TL/BR, which is the most common but not required. */
	orient_check = xdiff >= 0 && ydiff >= 0;
	/* We already have a fast path for clear in clear_rectangle(). */
	state_check = state->throughMode && !state->pixelID.clearMode && !state->samplerID.hasAnyMips && !state->textureProj;
	coord_check = true;
	if (state->enableTextures)
	{
		state_check = state_check && no_clamp_or_wrap(state, v0->tex) && no_clamp_or_wrap(state, v1->tex);
		/* draw_sprite() samples texel centers, but bilinear 1:1 sprites don't land on them (gpu/probe exp87). */
		state_check = state_check && !state->minFilt && !state->magFilt;
		coord_check = (xdiff == udiff || xdiff == -udiff) && (ydiff == vdiff || ydiff == -vdiff);
	}
	/* This doesn't work well with offset drawing, see #15876.  Through never has a subpixel offset. */
	subpixel_check = ((v0->screenpos.x | v0->screenpos.y | v1->screenpos.x | v1->screenpos.y) & 0xF) == 0;
	if (coord_check && orient_check && state_check && subpixel_check)
	{
		binner_add_sprite(binner, v0, v1);
		return true;
	}
	return false;
}

static bool can_be_rectangle(const RasterizerState *state, const ClipVertexData *data)
{
	if (!state->throughMode)
	{
		/* See same_rectangle() for most of these, this just checks the main vert. */
		if (vertex_outside_range(data))
			return false;
		if (data->clippos[3] < 0.0f)
			return false;
		if (data->clippos[2] < -data->clippos[3])
			return false;
	}
	return true;
}

static bool same_rectangle(const RasterizerState *state, const ClipVertexData *data0, const ClipVertexData *data1)
{
	if (data1->v.color0 != data0->v.color0)
		return false;
	if (data1->v.screenpos.z != data0->v.screenpos.z)
	{
		/* Sometimes, we don't actually care about z. */
		if (state->pixelID.depthWrite || state->pixelID.depthTestFunc != GE_COMP_ALWAYS)
			return false;
	}
	if (!state->throughMode)
	{
		if (data1->v.color1 != data0->v.color1)
			return false;
		/* This means it should be culled, outside range. */
		if (vertex_outside_range(data1))
			return false;
		/* Do we have to think about perspective correction or slope mip level? */
		if (state->enableTextures && data1->clippos[3] != data0->clippos[3])
		{
			/* If the w is off by less than a factor of 1/512, it should be safe to treat as a rectangle. */
			const float halftexel = 0.5f / 512.0f;

			if (data1->clippos[3] - halftexel > data0->clippos[3] || data1->clippos[3] + halftexel < data0->clippos[3])
				return false;
		}
		/* We might need to cull this if all verts have negative w, which doesn't seem to happen for rectangles. */
		if (data1->clippos[3] < 0.0f)
			return false;
		/* And we also may need to clip, even if flat. */
		if (data1->clippos[2] < -data1->clippos[3])
			return false;
		/* If we're projecting textures, only allow an exact match for simplicity. */
		if (state->enableTextures && data1->v.tex[2] != data0->v.tex[2])
			return false;
		if (state->pixelID.applyFog && data1->v.fogdepth != data0->v.fogdepth)
		{
			/* Similar to w, this only matters if they're farther apart than 1/255. */
			const float foghalfstep = 0.5f / 255.0f;

			if (data1->v.fogdepth - foghalfstep > data0->v.fogdepth || data1->v.fogdepth + foghalfstep < data0->v.fogdepth)
				return false;
		}
	}
	return true;
}

/* The top left and the bottom right vertex. False unless color and Z are flat, and all are in range. */
static bool find_corners(const RasterizerState *state, const ClipVertexData *data, int count, int *tl, int *br)
{
	int i;

	if (!can_be_rectangle(state, &data[0]))
		return false;

	*tl = 0;
	*br = 0;
	for (i = 1; i < count; ++i)
	{
		if (!same_rectangle(state, &data[0], &data[i]))
			return false;

		if (data[i].v.screenpos.x <= data[*tl].v.screenpos.x && data[i].v.screenpos.y <= data[*tl].v.screenpos.y)
			*tl = i;
		if (data[i].v.screenpos.x >= data[*br].v.screenpos.x && data[i].v.screenpos.y >= data[*br].v.screenpos.y)
			*br = i;
	}
	return true;
}

/* Whether triangles forming a rectangle can be drawn as a sprite with the same result. A rectangle drawn
 * as triangles samples pixel centers, so its first column is (x + 7) >> 4; a sprite's is (x + 6) >> 4
 * (gpu/probe exp30). They differ only for a left edge at 9/16 into a pixel, where the triangles must stay
 * triangles (NBA 2K13's menu boxes). Rows and the far edges agree. Each triangle also has its own UV
 * planes, which a sprite's corners don't reproduce, so textured ones only qualify in through mode with
 * nearest filtering (Gears of Destiny's text boxes), and 1:1, where every sample is half a texel from an
 * edge: a scaled one can land right on a texel edge, where the planes' anchors decide the side (Tokiden's
 * 480x33 bar over 280x20 texels, gpu/probe exp167). */
bool rectangle_matches_triangles(const RasterizerState *state, const VertexData *a, const VertexData *b)
{
	if (state->enableTextures)
	{
		float du, dv;

		if (!state->throughMode || state->minFilt || state->magFilt)
			return false;
		du = fabsf(b->tex[0] - a->tex[0]) * (float)SCREEN_SCALE_FACTOR;
		dv = fabsf(b->tex[1] - a->tex[1]) * (float)SCREEN_SCALE_FACTOR;
		if (du != (float)abs(b->screenpos.x - a->screenpos.x) || dv != (float)abs(b->screenpos.y - a->screenpos.y))
			return false;
	}
	return (MIN(a->screenpos.x, b->screenpos.x) & (SCREEN_SCALE_FACTOR - 1)) != 9;
}

bool rectangle_from_strip(const RasterizerState *state, const ClipVertexData *data, int *tlIndex, int *brIndex)
{
	int tl, br;

	if (!find_corners(state, data, 4, &tl, &br))
		return false;
	*tlIndex = tl;
	*brIndex = br;

	/* OK, now let's look at data to detect rectangles. There are a few possibilities
	 * but we focus on Darkstalkers for now. */
	if (data[0].v.screenpos.x == data[1].v.screenpos.x &&
		data[0].v.screenpos.y == data[2].v.screenpos.y &&
		data[2].v.screenpos.x == data[3].v.screenpos.x &&
		data[1].v.screenpos.y == data[3].v.screenpos.y)
	{
		/* Okay, this is in the shape of a rectangle, but what about texture? */
		if (!state->enableTextures)
			return true;

		if (data[0].v.tex[0] == data[1].v.tex[0] &&
			data[0].v.tex[1] == data[2].v.tex[1] &&
			data[2].v.tex[0] == data[3].v.tex[0] &&
			data[1].v.tex[1] == data[3].v.tex[1])
		{
			/* It's a rectangle! */
			return true;
		}
		return false;
	}
	/* There's the other vertex order too... */
	if (data[0].v.screenpos.x == data[2].v.screenpos.x &&
		data[0].v.screenpos.y == data[1].v.screenpos.y &&
		data[1].v.screenpos.x == data[3].v.screenpos.x &&
		data[2].v.screenpos.y == data[3].v.screenpos.y)
	{
		/* Okay, this is in the shape of a rectangle, but what about texture? */
		if (!state->enableTextures)
			return true;

		if (data[0].v.tex[0] == data[2].v.tex[0] &&
			data[0].v.tex[1] == data[1].v.tex[1] &&
			data[1].v.tex[0] == data[3].v.tex[0] &&
			data[2].v.tex[1] == data[3].v.tex[1])
		{
			/* It's a rectangle! */
			return true;
		}
		return false;
	}
	return false;
}

bool rectangle_from_fan(const RasterizerState *state, const ClipVertexData *data, int *tlIndex, int *brIndex)
{
	int tl, br;
	int tr = 1;
	int bl = 1;
	int i;
	ScreenCoords postl, postr, posbr, posbl;

	if (!find_corners(state, data, 4, &tl, &br))
		return false;
	*tlIndex = tl;
	*brIndex = br;

	for (i = 0; i < 4; ++i)
	{
		if (i == tl || i == br)
			continue;

		if (data[i].v.screenpos.x <= data[tl].v.screenpos.x && data[i].v.screenpos.y >= data[tl].v.screenpos.y)
			bl = i;
		if (data[i].v.screenpos.x >= data[br].v.screenpos.x && data[i].v.screenpos.y <= data[br].v.screenpos.y)
			tr = i;
	}

	/* Must have found each of the coordinates. */
	if (tl + tr + bl + br != 6)
		return false;

	/* Note the common case is a single TL-TR-BR-BL. */
	postl = data[tl].v.screenpos;
	postr = data[tr].v.screenpos;
	posbr = data[br].v.screenpos;
	posbl = data[bl].v.screenpos;
	if (postl.x == posbl.x && postr.x == posbr.x && postl.y == postr.y && posbl.y == posbr.y)
	{
		const float *textl;
		const float *textr;
		const float *texbl;
		const float *texbr;

		/* Do we need to think about rotation? */
		if (!state->enableTextures)
			return true;

		textl = data[tl].v.tex;
		textr = data[tr].v.tex;
		texbl = data[bl].v.tex;
		texbr = data[br].v.tex;

		if (textl[0] == texbl[0] && textr[0] == texbr[0] && textl[1] == textr[1] && texbl[1] == texbr[1])
		{
			/* Okay, the texture is also good, but let's avoid rotation issues. */
			return textl[1] < texbr[1] && postl.y < posbr.y && textl[0] < texbr[0] && postl.x < posbr.x;
		}
	}

	return false;
}

bool rectangle_from_pair(const RasterizerState *state, const ClipVertexData *data, int *tlIndex, int *brIndex)
{
	int tl, br;

	if (!find_corners(state, data, 6, &tl, &br))
		return false;
	*tlIndex = tl;
	*brIndex = br;

	/* A likely order would be: TL, TR, BR, TL, BR, BL.  We'd have the last index of each.
	 * TODO: Make more generic. */
	if (tl == 3 && br == 4)
	{
		bool x1_match = data[0].v.screenpos.x == data[3].v.screenpos.x && data[0].v.screenpos.x == data[5].v.screenpos.x;
		bool x2_match = data[1].v.screenpos.x == data[2].v.screenpos.x && data[1].v.screenpos.x == data[4].v.screenpos.x;
		bool y1_match = data[0].v.screenpos.y == data[1].v.screenpos.y && data[0].v.screenpos.y == data[3].v.screenpos.y;
		bool y2_match = data[2].v.screenpos.y == data[4].v.screenpos.y && data[2].v.screenpos.y == data[5].v.screenpos.y;

		if (x1_match && y1_match && x2_match && y2_match)
		{
			/* Do we need to think about rotation or UVs? */
			if (!state->enableTextures)
				return true;

			x1_match = data[0].v.tex[0] == data[3].v.tex[0] && data[0].v.tex[0] == data[5].v.tex[0];
			x2_match = data[1].v.tex[0] == data[2].v.tex[0] && data[1].v.tex[0] == data[4].v.tex[0];
			y1_match = data[0].v.tex[1] == data[1].v.tex[1] && data[0].v.tex[1] == data[3].v.tex[1];
			y2_match = data[2].v.tex[1] == data[4].v.tex[1] && data[2].v.tex[1] == data[5].v.tex[1];
			if (x1_match && y1_match && x2_match && y2_match)
			{
				/* Double check rotation direction. */
				return data[tl].v.tex[1] < data[br].v.tex[1] && data[tl].v.screenpos.y < data[br].v.screenpos.y && data[tl].v.tex[0] < data[br].v.tex[0] && data[tl].v.screenpos.x < data[br].v.screenpos.x;
			}
		}
	}

	return false;
}

bool rectangle_from_slices(const RasterizerState *state, const ClipVertexData *data)
{
	int i;
	ScreenCoords tl1, br1, tl2, br2;

	/* Color and Z must be flat. */
	for (i = 1; i < 4; ++i)
	{
		if (data[i].v.color0 != data[0].v.color0)
			return false;
		if (data[i].v.screenpos.z != data[0].v.screenpos.z)
		{
			/* Sometimes, we don't actually care about z. */
			if (state->pixelID.depthWrite || state->pixelID.depthTestFunc != GE_COMP_ALWAYS)
				return false;
		}
	}

	/* Games very commonly use vertical strips of rectangles.  Detect and combine. */
	tl1 = data[0].v.screenpos;
	br1 = data[1].v.screenpos;
	tl2 = data[2].v.screenpos;
	br2 = data[3].v.screenpos;
	if (tl1.y == tl2.y && br1.y == br2.y && br1.y > tl1.y)
	{
		if (br1.x == tl2.x && tl1.x < br1.x && tl2.x < br2.x)
		{
			const float *textl1;
			const float *texbr1;
			const float *textl2;
			const float *texbr2;
			int texdiff1, texdiff2, posdiff1, posdiff2;

			if (!state->enableTextures)
				return true;
			/* Each sprite gets its own UV planes, and only a power of two area makes their gradient exact,
			 * so bilinear samples land differently in the pieces than in one joined sprite (gpu/probe
			 * exp163, ULJM05302's track map). */
			if (state->minFilt || state->magFilt)
				return false;

			textl1 = data[0].v.tex;
			texbr1 = data[1].v.tex;
			textl2 = data[2].v.tex;
			texbr2 = data[3].v.tex;
			if (textl1[1] != textl2[1] || texbr1[1] != texbr2[1] || textl1[1] > texbr1[1])
				return false;
			if (texbr1[0] != textl2[0] || textl1[0] > texbr1[0] || textl2[0] > texbr2[0])
				return false;

			/* We might be able to compare ratios, but let's expect 1:1. */
			texdiff1 = (texbr1[0] - textl1[0]) * (float)SCREEN_SCALE_FACTOR;
			texdiff2 = (texbr2[0] - textl2[0]) * (float)SCREEN_SCALE_FACTOR;
			posdiff1 = br1.x - tl1.x;
			posdiff2 = br2.x - tl2.x;
			return texdiff1 == posdiff1 && texdiff2 == posdiff2;
		}
	}

	return false;
}
