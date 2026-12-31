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

#include <retro_posix_source.h>

#include <retro_miscellaneous.h>

#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/Common/PresentationCommon.h"

static DrawPipeline *create_pipeline(DrawContext *draw, FragmentShaderPreset fs)
{
	static const AttributeDesc attributes[] =
	{
		{ SEM_POSITION, DATA_FORMAT_R32G32B32_FLOAT, 0 },
		{ SEM_TEXCOORD0, DATA_FORMAT_R32G32_FLOAT, 12 },
		{ SEM_COLOR0, DATA_FORMAT_R8G8B8A8_UNORM, 20 }
	};
	static const InputLayoutDesc layout = { sizeof(presentation_vertex_t), attributes, ARRAY_SIZE(attributes) };
	PipelineDesc desc;

	memset(&desc, 0, sizeof(desc));
	desc.prim = DRAW_PRIM_TRIANGLE_STRIP;
	desc.vs = draw->vsPresets[VS_TEXTURE_COLOR_2D];
	desc.fs = draw->fsPresets[fs];
	desc.inputLayout = &layout;
	desc.depthStencil.depthCompare = DRAW_CMP_LESS;
	desc.blend.colorMask = 0xF;
	desc.uniformDesc = &vsTexColBufDesc;
	return draw_create_pipeline(draw, &desc, "presentation");
}

void presentation_set_device(presentation_t *p, DrawContext *draw)
{
	p->draw = draw;
	if (draw)
	{
		p->nearest = draw_create_simple_sampler(draw, DRAW_FILTER_NEAREST);
		p->linear = draw_create_simple_sampler(draw, DRAW_FILTER_LINEAR);
		p->pipeline = create_pipeline(draw, FS_TEXTURE_COLOR_2D);
		p->pipeline_rb = create_pipeline(draw, FS_TEXTURE_COLOR_2D_RB_SWIZZLE);
		return;
	}
	draw_drop(p->pipeline);
	draw_drop(p->pipeline_rb);
	draw_drop(p->nearest);
	draw_drop(p->linear);
	presentation_source_blank(p);
}

void presentation_source_blank(presentation_t *p)
{
	draw_drop(p->texture);
	draw_drop(p->framebuffer);
}

void presentation_source_texture(presentation_t *p, DrawTexture *texture)
{
	/* First, as it may be the one that is there */
	draw_addref(texture);
	presentation_source_blank(p);
	p->texture = texture;
}

void presentation_source_framebuffer(presentation_t *p, DrawFramebuffer *framebuffer)
{
	draw_addref(framebuffer);
	presentation_source_blank(p);
	p->framebuffer = framebuffer;
}

void presentation_prepare(presentation_t *p, int flags, float u0, float v0, float u1, float v1)
{
	const float invw = 2.0f / p->width, invh = 2.0f / p->height;
	FRect rc;
	int i;

	draw_invalidate(p->draw);
	p->flags = flags;
	if (!p->texture && !p->framebuffer)
		return;

	CalculateDisplayOutputRect(&rc, (float)p->width, (float)p->height);
	if (g_Config.iGPUBackend == GPU_BACKEND_DIRECT3D9)
	{
		rc.x -= 0.5f;
		rc.y -= 0.5f;
	}
	for (i = 0; i < 4; i++)
	{
		presentation_vertex_t *vertex = &p->vertices[i];

		vertex->x = (i & 1 ? rc.x + rc.w : rc.x) * invw - 1.0f;
		vertex->y = (i & 2 ? rc.y + rc.h : rc.y) * invh - 1.0f;
		vertex->z = 0.0f;
		vertex->u = i & 1 ? u1 : u0;
		vertex->v = i & 2 ? v1 : v0;
		vertex->rgba = 0xFFFFFFFF;
		if (flags & PRESENT_PILLARBOX)
			vertex->x *= 0.75f;
		if (flags & PRESENT_FLIPPED)
			vertex->y = -vertex->y;
	}
}

void presentation_copy_to_output(presentation_t *p)
{
	DrawContext *draw = p->draw;
	VsTexColUB ub;

	p->presented = true;
	draw_set_scissor(draw, 0, 0, p->width, p->height);
	if (!p->texture && !p->framebuffer)
		return;

	draw_bind_pipeline(draw, p->flags & PRESENT_RB_SWIZZLE ? p->pipeline_rb : p->pipeline);
	if (p->texture)
		draw_bind_texture(draw, 0, p->texture);
	else
		draw_bind_framebuffer_texture(draw, p->framebuffer, 0, DRAW_ASPECT_COLOR, 0);
	memset(&ub, 0, sizeof(ub));
	ub.WorldViewProj[0] = ub.WorldViewProj[5] = ub.WorldViewProj[10] = ub.WorldViewProj[15] = 1.0f;
	draw_set_uniforms(draw, &ub, sizeof(ub));
	draw_bind_sampler(draw, 0, p->flags & PRESENT_NEAREST ? p->nearest : p->linear);
	draw_set_viewport_rect(draw, 0.0f, 0.0f, (float)p->width, (float)p->height);
	draw_vertices(draw, p->vertices, 4);
	presentation_source_blank(p);

	/* It lets go of the textures too, which may be deleted next. */
	draw_invalidate(draw);
}

void presentation_render_size(int *width, int *height, int *scale)
{
	int zoom = g_Config.iInternalResolution;

	/* 0: the next whole one for the output */
	if (zoom == 0)
		zoom = (g_CoreParameter.pixelWidth + 479) / 480;
	if (zoom < 1)
		zoom = 1;
	*width = 480 * zoom;
	*height = 272 * zoom;
	*scale = zoom;
}
