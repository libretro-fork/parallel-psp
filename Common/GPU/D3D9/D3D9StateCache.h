/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* What the device's render states and the first sampler's are, so that only changes are sent. All that draws goes through
 * this for the states that dxstate_restore() has. */

#pragma once

#ifndef COBJMACROS
#define COBJMACROS
#endif

#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonWindows.h"
#include <d3d9.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dxstate
{
	IDirect3DDevice9 *device;
	DWORD render[D3DRS_BLENDOPALPHA + 1];
	DWORD sampler[D3DSAMP_DMAPOFFSET + 1];
	D3DVIEWPORT9 viewport;
	RECT scissor;
} dxstate_t;

extern dxstate_t dxstate;

/* Starts with the defaults. The device isn't owned, and NULL when it goes. */
void dxstate_set_device(IDirect3DDevice9 *device);
/* Sends all of it, after something else has drawn. */
void dxstate_restore(void);
/* Until dxstate_restore_target() */
void dxstate_no_scissor(void);
/* The viewport and the scissor are the target's: they are lost with a new one. */
void dxstate_restore_target(void);

void dxstate_send_render(D3DRENDERSTATETYPE state, DWORD value);
void dxstate_send_sampler(D3DSAMPLERSTATETYPE state, DWORD value);
void dxstate_scissor(int x1, int y1, int x2, int y2);
void dxstate_viewport(int x, int y, int w, int h, float minZ, float maxZ);
/* RGBA, red in the low bits */
void dxstate_blend_color(DWORD color);
void dxstate_mip_bias(float bias);

static INLINE void dxstate_render(D3DRENDERSTATETYPE state, DWORD value)
{
	if (dxstate.render[state] != value)
		dxstate_send_render(state, value);
}

static INLINE void dxstate_sampler(D3DSAMPLERSTATETYPE state, DWORD value)
{
	if (dxstate.sampler[state] != value)
		dxstate_send_sampler(state, value);
}

static INLINE void dxstate_blend_func(D3DBLEND src, D3DBLEND dst, D3DBLEND srcAlpha, D3DBLEND dstAlpha)
{
	dxstate_render(D3DRS_SRCBLEND, src);
	dxstate_render(D3DRS_DESTBLEND, dst);
	dxstate_render(D3DRS_SRCBLENDALPHA, srcAlpha);
	dxstate_render(D3DRS_DESTBLENDALPHA, dstAlpha);
}

static INLINE void dxstate_blend_op(D3DBLENDOP color, D3DBLENDOP alpha)
{
	dxstate_render(D3DRS_BLENDOP, color);
	dxstate_render(D3DRS_BLENDOPALPHA, alpha);
}

static INLINE void dxstate_stencil_op(D3DSTENCILOP fail, D3DSTENCILOP depthFail, D3DSTENCILOP pass)
{
	dxstate_render(D3DRS_STENCILFAIL, fail);
	dxstate_render(D3DRS_STENCILZFAIL, depthFail);
	dxstate_render(D3DRS_STENCILPASS, pass);
}

#ifdef __cplusplus
}
#endif
