/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_posix_source.h>

#ifdef _WIN32

#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/GPU/D3D9/D3D9StateCache.h"

typedef struct state_default
{
	D3DRENDERSTATETYPE state;
	DWORD value;
} state_default_t;

typedef struct sampler_default
{
	D3DSAMPLERSTATETYPE state;
	DWORD value;
} sampler_default_t;

static const state_default_t render_defaults[] = {
	{ D3DRS_ALPHABLENDENABLE, FALSE },
	{ D3DRS_SEPARATEALPHABLENDENABLE, FALSE },
	{ D3DRS_BLENDOP, D3DBLENDOP_ADD },
	{ D3DRS_BLENDOPALPHA, D3DBLENDOP_ADD },
	{ D3DRS_SRCBLEND, D3DBLEND_SRCALPHA },
	{ D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA },
	{ D3DRS_SRCBLENDALPHA, D3DBLEND_ONE },
	{ D3DRS_DESTBLENDALPHA, D3DBLEND_ZERO },
	{ D3DRS_BLENDFACTOR, 0xFFFFFFFF },
	{ D3DRS_SCISSORTESTENABLE, FALSE },
	{ D3DRS_CULLMODE, D3DCULL_NONE },
	{ D3DRS_SHADEMODE, D3DSHADE_GOURAUD },
	{ D3DRS_ZENABLE, FALSE },
	{ D3DRS_ZFUNC, D3DCMP_LESSEQUAL },
	{ D3DRS_ZWRITEENABLE, TRUE },
	{ D3DRS_COLORWRITEENABLE, 0xF },
	{ D3DRS_ALPHATESTENABLE, FALSE },
	{ D3DRS_ALPHAFUNC, D3DCMP_ALWAYS },
	{ D3DRS_ALPHAREF, 0 },
	{ D3DRS_CLIPPLANEENABLE, 0 },
	{ D3DRS_STENCILREF, 0 },
	{ D3DRS_STENCILMASK, 0xFFFFFFFF },
	{ D3DRS_STENCILENABLE, FALSE },
	{ D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP },
	{ D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP },
	{ D3DRS_STENCILPASS, D3DSTENCILOP_KEEP },
	{ D3DRS_STENCILFUNC, D3DCMP_ALWAYS },
	{ D3DRS_STENCILWRITEMASK, 0xFFFFFFFF },
	/* The libretro frontend can leave unrelated fixed-function state behind. Nothing changes these. */
	{ D3DRS_FILLMODE, D3DFILL_SOLID },
	{ D3DRS_CLIPPING, TRUE },
	{ D3DRS_FOGENABLE, FALSE },
	{ D3DRS_SRGBWRITEENABLE, FALSE },
	{ D3DRS_DEPTHBIAS, 0 },
	{ D3DRS_SLOPESCALEDEPTHBIAS, 0 },
	{ D3DRS_TWOSIDEDSTENCILMODE, FALSE },
	{ D3DRS_MULTISAMPLEMASK, 0xFFFFFFFF }
};

static const sampler_default_t sampler_defaults[] = {
	{ D3DSAMP_MINFILTER, D3DTEXF_POINT },
	{ D3DSAMP_MAGFILTER, D3DTEXF_POINT },
	{ D3DSAMP_MIPFILTER, D3DTEXF_NONE },
	{ D3DSAMP_MIPMAPLODBIAS, 0 },
	{ D3DSAMP_MAXMIPLEVEL, 0 },
	{ D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP },
	{ D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP },
	{ D3DSAMP_ADDRESSW, D3DTADDRESS_CLAMP }
};

dxstate_t dxstate;

void dxstate_set_device(IDirect3DDevice9 *device)
{
	size_t i;

	memset(&dxstate, 0, sizeof(dxstate));
	dxstate.device = device;
	/* It's an error if either is zero, so let's start with something that can work. */
	dxstate.viewport.Width = 1;
	dxstate.viewport.Height = 1;
	for (i = 0; i < ARRAY_SIZE(render_defaults); i++)
		dxstate.render[render_defaults[i].state] = render_defaults[i].value;
	for (i = 0; i < ARRAY_SIZE(sampler_defaults); i++)
		dxstate.sampler[sampler_defaults[i].state] = sampler_defaults[i].value;
}

void dxstate_send_render(D3DRENDERSTATETYPE state, DWORD value)
{
	dxstate.render[state] = value;
	IDirect3DDevice9_SetRenderState(dxstate.device, state, value);
}

void dxstate_send_sampler(D3DSAMPLERSTATETYPE state, DWORD value)
{
	dxstate.sampler[state] = value;
	IDirect3DDevice9_SetSamplerState(dxstate.device, 0, state, value);
}

void dxstate_restore_target(void)
{
	IDirect3DDevice9_SetScissorRect(dxstate.device, &dxstate.scissor);
	dxstate_send_render(D3DRS_SCISSORTESTENABLE, dxstate.render[D3DRS_SCISSORTESTENABLE]);
	IDirect3DDevice9_SetViewport(dxstate.device, &dxstate.viewport);
}

void dxstate_no_scissor(void)
{
	if (dxstate.render[D3DRS_SCISSORTESTENABLE])
		IDirect3DDevice9_SetRenderState(dxstate.device, D3DRS_SCISSORTESTENABLE, FALSE);
}

void dxstate_restore(void)
{
	size_t i;

	for (i = 0; i < 8; i++)
		IDirect3DDevice9_SetSamplerState(dxstate.device, (DWORD)i, D3DSAMP_SRGBTEXTURE, FALSE);
	for (i = 0; i < ARRAY_SIZE(render_defaults); i++)
		dxstate_send_render(render_defaults[i].state, dxstate.render[render_defaults[i].state]);
	for (i = 0; i < ARRAY_SIZE(sampler_defaults); i++)
		dxstate_send_sampler(sampler_defaults[i].state, dxstate.sampler[sampler_defaults[i].state]);
	IDirect3DDevice9_SetScissorRect(dxstate.device, &dxstate.scissor);
	IDirect3DDevice9_SetViewport(dxstate.device, &dxstate.viewport);
}

void dxstate_scissor(int x1, int y1, int x2, int y2)
{
	RECT rect;

	rect.left = x1;
	rect.top = y1;
	rect.right = x2;
	rect.bottom = y2;
	if (memcmp(&rect, &dxstate.scissor, sizeof(rect)) == 0)
		return;
	dxstate.scissor = rect;
	IDirect3DDevice9_SetScissorRect(dxstate.device, &rect);
}

void dxstate_viewport(int x, int y, int w, int h, float minZ, float maxZ)
{
	D3DVIEWPORT9 viewport;

	viewport.X = x;
	viewport.Y = y;
	viewport.Width = w;
	viewport.Height = h;
	viewport.MinZ = minZ;
	viewport.MaxZ = maxZ;
	if (memcmp(&viewport, &dxstate.viewport, sizeof(viewport)) == 0)
		return;
	dxstate.viewport = viewport;
	IDirect3DDevice9_SetViewport(dxstate.device, &viewport);
}

void dxstate_blend_color(DWORD color)
{
	dxstate_render(D3DRS_BLENDFACTOR, ((color >> 16) & 0xFF) | (color & 0xFF00FF00) | ((color << 16) & 0xFF0000));
}

void dxstate_mip_bias(float bias)
{
	DWORD bits;

	memcpy(&bits, &bias, sizeof(bits));
	dxstate_sampler(D3DSAMP_MIPMAPLODBIAS, bits);
}

#endif
