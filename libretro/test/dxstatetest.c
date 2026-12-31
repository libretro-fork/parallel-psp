/* Common/GPU/D3D9/D3D9StateCache.c on a device that only remembers: what is sent, and what isn't */

#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include "Common/GPU/D3D9/D3D9StateCache.h"

static int failures, calls;
static DWORD render[256], sampler[16];
static D3DVIEWPORT9 viewport;
static RECT scissor;

#define CHECK(x) do { if (!(x)) { printf("dxstatetest:%d: %s\n", __LINE__, #x); failures++; } } while (0)

static HRESULT WINAPI set_render(IDirect3DDevice9 *device, D3DRENDERSTATETYPE state, DWORD value)
{
   render[state] = value;
   calls++;
   return D3D_OK;
}

static HRESULT WINAPI set_sampler(IDirect3DDevice9 *device, DWORD index, D3DSAMPLERSTATETYPE state, DWORD value)
{
   if (index == 0)
      sampler[state] = value;
   calls++;
   return D3D_OK;
}

static HRESULT WINAPI set_viewport(IDirect3DDevice9 *device, const D3DVIEWPORT9 *value)
{
   viewport = *value;
   calls++;
   return D3D_OK;
}

static HRESULT WINAPI set_scissor(IDirect3DDevice9 *device, const RECT *value)
{
   scissor = *value;
   calls++;
   return D3D_OK;
}

int main(void)
{
   static IDirect3DDevice9Vtbl table;
   IDirect3DDevice9 device;
   float bias;

   table.SetRenderState = set_render;
   table.SetSamplerState = set_sampler;
   table.SetViewport = set_viewport;
   table.SetScissorRect = set_scissor;
   memset(&device, 0, sizeof(device));
   device.lpVtbl = &table;

   dxstate_set_device(&device);
   CHECK(calls == 0);
   memset(render, 0xCC, sizeof(render));
   dxstate_restore();
   CHECK(render[D3DRS_FILLMODE] == D3DFILL_SOLID && render[D3DRS_ZWRITEENABLE] == TRUE && render[D3DRS_COLORWRITEENABLE] == 0xF);
   CHECK(viewport.Width == 1 && viewport.Height == 1);

   /* Only what changes */
   calls = 0;
   dxstate_blend_func(D3DBLEND_SRCALPHA, D3DBLEND_ONE, D3DBLEND_ONE, D3DBLEND_ZERO);
   CHECK(calls == 1 && render[D3DRS_DESTBLEND] == D3DBLEND_ONE);
   dxstate_blend_func(D3DBLEND_SRCALPHA, D3DBLEND_ONE, D3DBLEND_ONE, D3DBLEND_ZERO);
   dxstate_stencil_op(D3DSTENCILOP_KEEP, D3DSTENCILOP_KEEP, D3DSTENCILOP_KEEP);
   CHECK(calls == 1);

   /* Red and blue change places. */
   dxstate_blend_color(0x44332211);
   CHECK(render[D3DRS_BLENDFACTOR] == 0x44112233);

   dxstate_mip_bias(-100.0f);
   memcpy(&bias, &sampler[D3DSAMP_MIPMAPLODBIAS], sizeof(bias));
   CHECK(bias == -100.0f);

   /* A clear takes no scissor, and it is back after. */
   dxstate_render(D3DRS_SCISSORTESTENABLE, TRUE);
   dxstate_scissor(1, 2, 3, 4);
   dxstate_viewport(5, 6, 7, 8, 0.0f, 1.0f);
   dxstate_no_scissor();
   CHECK(render[D3DRS_SCISSORTESTENABLE] == FALSE);
   memset(&scissor, 0, sizeof(scissor));
   memset(&viewport, 0, sizeof(viewport));
   dxstate_restore_target();
   CHECK(render[D3DRS_SCISSORTESTENABLE] == TRUE && scissor.right == 3 && viewport.X == 5 && viewport.MaxZ == 1.0f);

   /* All that was set is sent again. */
   memset(render, 0xCC, sizeof(render));
   memset(sampler, 0xCC, sizeof(sampler));
   dxstate_restore();
   CHECK(render[D3DRS_DESTBLEND] == D3DBLEND_ONE && render[D3DRS_BLENDFACTOR] == 0x44112233 && sampler[D3DSAMP_ADDRESSU] == D3DTADDRESS_CLAMP);
   dxstate_set_device(NULL);

   printf("dxstatetest: %s\n", failures ? "FAIL" : "ok");
   return failures != 0;
}
