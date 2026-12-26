/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
 *
 * A device of shader model 2.0 made of a better one. It takes only shaders of that
 * model which keep to all its rules (d3d9run.h), has no vertex types past Direct3D
 * 8's, no stream offsets, no copy from a texture's surface, no depth buffer to read
 * as a texture and textures of 2048 at the most, and repeats none whose size is no
 * power of two. As in parallel-n64's tools/lrhost_d3d9.c. C89. */
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include "d3d9sm2.h"
#include <stdio.h>
#include <string.h>

#include "d3d9run.h"

/* (the calls after them only the driver knows of, or Direct3D 9Ex) */
#define SM2_BEYOND 64
static struct { struct IDirect3DDevice9Vtbl own; void *more[SM2_BEYOND]; } sm2_device_calls;
static struct { struct IDirect3D9Vtbl own; void *more[SM2_BEYOND]; } sm2_d3d_calls;
static const struct IDirect3DDevice9Vtbl *sm2_device;
static const struct IDirect3D9Vtbl *sm2_d3d;
static unsigned sm2_fault_count, sm2_draw_count;
static int sm2_is_one;
static struct { DWORD u, v; int odd; } sm2_stage[16];

static void sm2_fault(const char *what)
{
	if (sm2_fault_count++ < 20)
		fprintf(stderr, "FAIL: shader model 2 device: %s\n", what);
}

unsigned d3d9sm2_faults(void) { return sm2_fault_count; }
unsigned d3d9sm2_draws(void) { return sm2_draw_count; }

static int sm2_is_odd(UINT w, UINT h) { return (w & (w - 1)) || (h & (h - 1)); }

static HRESULT WINAPI sm2_GetDeviceCaps(IDirect3DDevice9 *d, D3DCAPS9 *c)
{
	HRESULT hr = sm2_device->GetDeviceCaps(d, c);
	c->VertexShaderVersion = sm2_is_one ? D3DVS_VERSION(1, 1) : D3DVS_VERSION(2, 0);
	c->PixelShaderVersion  = sm2_is_one ? D3DPS_VERSION(1, 4) : D3DPS_VERSION(2, 0);
	c->MaxVertexShader30InstructionSlots = c->MaxPixelShader30InstructionSlots = 0;
	memset(&c->VS20Caps, 0, sizeof(c->VS20Caps));
	memset(&c->PS20Caps, 0, sizeof(c->PS20Caps));
	c->PS20Caps.NumTemps            = 12;
	c->PS20Caps.NumInstructionSlots = 96;
	c->NumSimultaneousRTs           = 1;
	c->PrimitiveMiscCaps           &= ~(DWORD)(D3DPMISCCAPS_INDEPENDENTWRITEMASKS | D3DPMISCCAPS_MRTPOSTPIXELSHADERBLENDING);
	c->TextureCaps                 |= D3DPTEXTURECAPS_POW2 | D3DPTEXTURECAPS_NONPOW2CONDITIONAL;
	c->DevCaps2                    &= ~(DWORD)(D3DDEVCAPS2_STREAMOFFSET | D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES);
	c->DeclTypes                    = 0;
	c->MaxVertexShaderConst         = 256;
	c->MaxVertexIndex               = 0xffff;
	if (c->MaxTextureWidth > 2048)
		c->MaxTextureWidth = 2048;
	if (c->MaxTextureHeight > 2048)
		c->MaxTextureHeight = 2048;
	return hr;
}

static void sm2_no_texture(void *user, unsigned unit, const float *at, float *rgba)
{
	(void)user;
	(void)unit;
	(void)at;
	rgba[0] = rgba[1] = rgba[2] = rgba[3] = 0.5f;
}

static void sm2_check(const DWORD *t, uint32_t version)
{
	static d9r_state_t state;
	unsigned n = 1;
	if (*t != version)
	{
		sm2_fault("a shader of another model");
		return;
	}
	while ((t[n] & 0xffffu) != 0xffffu)
		n += 1 + ((t[n] >> 24) & 15u);
	state.sample = sm2_no_texture;
	d9r_run(&state, (const uint32_t *)t, n + 1, 1, NULL, NULL);
	if (state.broken)
		sm2_fault(state.broken);
}

static HRESULT WINAPI sm2_CreateVertexShader(IDirect3DDevice9 *d, const DWORD *t, IDirect3DVertexShader9 **s)
{
	sm2_check(t, 0xfffe0200u);
	return sm2_device->CreateVertexShader(d, t, s);
}

static HRESULT WINAPI sm2_CreatePixelShader(IDirect3DDevice9 *d, const DWORD *t, IDirect3DPixelShader9 **s)
{
	sm2_check(t, 0xffff0200u);
	return sm2_device->CreatePixelShader(d, t, s);
}

static HRESULT WINAPI sm2_SetPixelShaderConstantF(IDirect3DDevice9 *d, UINT first, const float *v, UINT n)
{
	if (first + n > 32)
		sm2_fault("a pixel shader's constant past the last");
	return sm2_device->SetPixelShaderConstantF(d, first, v, n);
}

static HRESULT WINAPI sm2_SetStreamSource(IDirect3DDevice9 *d, UINT stream, IDirect3DVertexBuffer9 *b, UINT offset, UINT stride)
{
	if (offset)
		sm2_fault("a stream at an offset");
	return sm2_device->SetStreamSource(d, stream, b, offset, stride);
}

static HRESULT WINAPI sm2_SetRenderTarget(IDirect3DDevice9 *d, DWORD i, IDirect3DSurface9 *s)
{
	if (i && s)
		sm2_fault("a second render target");
	return sm2_device->SetRenderTarget(d, i, s);
}

static HRESULT WINAPI sm2_CreateTexture(IDirect3DDevice9 *d, UINT w, UINT h, UINT levels, DWORD usage, D3DFORMAT f, D3DPOOL pool,
	IDirect3DTexture9 **t, HANDLE *shared)
{
	if (sm2_is_odd(w, h) && levels != 1)
		sm2_fault("a texture of any size with mipmaps");
	if (w > 2048 || h > 2048)
		sm2_fault("a texture larger than the largest");
	if (usage & D3DUSAGE_DEPTHSTENCIL)
	{
		sm2_fault("a depth buffer that is a texture");
		return D3DERR_INVALIDCALL;
	}
	return sm2_device->CreateTexture(d, w, h, levels, usage, f, pool, t, shared);
}

static HRESULT WINAPI sm2_SetTexture(IDirect3DDevice9 *d, DWORD stage, IDirect3DBaseTexture9 *t)
{
	if (stage < 16)
	{
		D3DSURFACE_DESC desc;
		sm2_stage[stage].odd = t && IDirect3DBaseTexture9_GetType(t) == D3DRTYPE_TEXTURE
			&& SUCCEEDED(IDirect3DTexture9_GetLevelDesc((IDirect3DTexture9 *)t, 0, &desc)) && sm2_is_odd(desc.Width, desc.Height);
	}
	return sm2_device->SetTexture(d, stage, t);
}

static HRESULT WINAPI sm2_SetSamplerState(IDirect3DDevice9 *d, DWORD stage, D3DSAMPLERSTATETYPE s, DWORD v)
{
	if (stage < 16 && s == D3DSAMP_ADDRESSU)
		sm2_stage[stage].u = v;
	if (stage < 16 && s == D3DSAMP_ADDRESSV)
		sm2_stage[stage].v = v;
	return sm2_device->SetSamplerState(d, stage, s, v);
}

static HRESULT WINAPI sm2_StretchRect(IDirect3DDevice9 *d, IDirect3DSurface9 *from, const RECT *fr, IDirect3DSurface9 *to,
	const RECT *tr, D3DTEXTUREFILTERTYPE f)
{
	IDirect3DTexture9 *t = NULL;
	if (SUCCEEDED(IDirect3DSurface9_GetContainer(from, &IID_IDirect3DTexture9, (void **)&t)) && t)
	{
		IDirect3DTexture9_Release(t);
		return D3DERR_INVALIDCALL;
	}
	return sm2_device->StretchRect(d, from, fr, to, tr, f);
}

static HRESULT WINAPI sm2_CreateVertexDeclaration(IDirect3DDevice9 *d, const D3DVERTEXELEMENT9 *e, IDirect3DVertexDeclaration9 **v)
{
	unsigned i;
	for (i = 0; e[i].Stream != 0xff; i++)
		if (e[i].Type > D3DDECLTYPE_SHORT4 || e[i].Type == D3DDECLTYPE_UBYTE4)
			sm2_fault("a vertex type it lacks");
	return sm2_device->CreateVertexDeclaration(d, e, v);
}

static HRESULT WINAPI sm2_CreateIndexBuffer(IDirect3DDevice9 *d, UINT n, DWORD usage, D3DFORMAT f, D3DPOOL pool,
	IDirect3DIndexBuffer9 **b, HANDLE *shared)
{
	if (f != D3DFMT_INDEX16)
		sm2_fault("indices of 32 bits");
	return sm2_device->CreateIndexBuffer(d, n, usage, f, pool, b, shared);
}

/* whether the pixel shader that is set reads a texture unit */
static int sm2_reads(IDirect3DDevice9 *d, unsigned unit)
{
	static DWORD t[2048];
	IDirect3DPixelShader9 *ps = NULL;
	UINT size = sizeof(t);
	unsigned n;
	int reads = 0;
	if (FAILED(IDirect3DDevice9_GetPixelShader(d, &ps)) || !ps)
		return 1;
	if (FAILED(IDirect3DPixelShader9_GetFunction(ps, t, &size)))
		reads = 1;
	for (n = 1; !reads && n < size / 4 && (t[n] & 0xffffu) != 0xffffu; n += 1 + ((t[n] >> 24) & 15u))
		reads = (t[n] & 0xffffu) == 31 && d9r_type(t[n + 2]) == 10 && (t[n + 2] & 0x7ffu) == unit;
	IDirect3DPixelShader9_Release(ps);
	return reads;
}

static void sm2_drawn(IDirect3DDevice9 *d)
{
	IDirect3DVertexShader9 *vs = NULL;
	unsigned i;
	sm2_draw_count++;
	for (i = 0; i < 2; i++)
		if (sm2_stage[i].odd && (sm2_stage[i].u != D3DTADDRESS_CLAMP || sm2_stage[i].v != D3DTADDRESS_CLAMP) && sm2_reads(d, i))
			sm2_fault("a texture of any size repeated");
	if (FAILED(IDirect3DDevice9_GetVertexShader(d, &vs)) || !vs)
		sm2_fault("a draw with no shader");
	else
		IDirect3DVertexShader9_Release(vs);
}

static HRESULT WINAPI sm2_DrawPrimitive(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT first, UINT n)
{
	sm2_drawn(d);
	return sm2_device->DrawPrimitive(d, t, first, n);
}

static HRESULT WINAPI sm2_DrawIndexedPrimitive(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, INT base, UINT least, UINT vertices, UINT first,
	UINT n)
{
	sm2_drawn(d);
	return sm2_device->DrawIndexedPrimitive(d, t, base, least, vertices, first, n);
}

static HRESULT WINAPI sm2_DrawPrimitiveUP(IDirect3DDevice9 *d, D3DPRIMITIVETYPE t, UINT n, const void *v, UINT stride)
{
	sm2_drawn(d);
	return sm2_device->DrawPrimitiveUP(d, t, n, v, stride);
}

static HRESULT WINAPI sm2_CheckDeviceFormat(IDirect3D9 *d, UINT a, D3DDEVTYPE type, D3DFORMAT mode, DWORD usage, D3DRESOURCETYPE r,
	D3DFORMAT f)
{
	if (r == D3DRTYPE_TEXTURE && (usage & D3DUSAGE_DEPTHSTENCIL))
		return D3DERR_NOTAVAILABLE;
	return sm2_d3d->CheckDeviceFormat(d, a, type, mode, usage, r, f);
}

void d3d9sm2_wrap(IDirect3DDevice9 *device, int one)
{
	IDirect3D9 *d3d = NULL;
	unsigned i;
	sm2_is_one = one;
	for (i = 0; i < 16; i++)
		sm2_stage[i].u = sm2_stage[i].v = D3DTADDRESS_WRAP;
	sm2_device = device->lpVtbl;
	memcpy(&sm2_device_calls, sm2_device, sizeof(sm2_device_calls));
#define SM2_CALL(name) sm2_device_calls.own.name = sm2_##name
	SM2_CALL(GetDeviceCaps);
	SM2_CALL(CreateVertexShader);
	SM2_CALL(CreatePixelShader);
	SM2_CALL(SetPixelShaderConstantF);
	SM2_CALL(SetStreamSource);
	SM2_CALL(SetRenderTarget);
	SM2_CALL(CreateTexture);
	SM2_CALL(SetTexture);
	SM2_CALL(SetSamplerState);
	SM2_CALL(StretchRect);
	SM2_CALL(CreateVertexDeclaration);
	SM2_CALL(CreateIndexBuffer);
	SM2_CALL(DrawPrimitive);
	SM2_CALL(DrawIndexedPrimitive);
	SM2_CALL(DrawPrimitiveUP);
	*(const struct IDirect3DDevice9Vtbl **)device = &sm2_device_calls.own;
	if (SUCCEEDED(IDirect3DDevice9_GetDirect3D(device, &d3d)) && d3d)
	{
		sm2_d3d = d3d->lpVtbl;
		memcpy(&sm2_d3d_calls, sm2_d3d, sizeof(sm2_d3d_calls));
		sm2_d3d_calls.own.CheckDeviceFormat = sm2_CheckDeviceFormat;
		*(const struct IDirect3D9Vtbl **)d3d = &sm2_d3d_calls.own;
		IDirect3D9_Release(d3d);
	}
}
