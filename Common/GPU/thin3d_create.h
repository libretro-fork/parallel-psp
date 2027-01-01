#pragma once

/* Apart from thin3d.h, for those that don't want all of the system's headers. */

#include "Common/GPU/thin3d.h"

#ifdef _WIN32
#include "Common/CommonWindows.h"
#include <d3dcommon.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct VulkanContext;
struct IDirect3DDevice9;
struct ID3D11Device;
struct ID3D11DeviceContext;
struct retro_hw_render_interface_d3d12;
struct retro_hw_render_interface_deko3d;

DrawContext *T3DCreateGLContext(void);
DrawContext *T3DCreateVulkanContext(struct VulkanContext *context, bool useRenderThread);
#ifdef _WIN32
DrawContext *T3DCreateDX9Context(struct IDirect3DDevice9 *device);
DrawContext *T3DCreateD3D11Context(struct ID3D11Device *device, struct ID3D11DeviceContext *context, D3D_FEATURE_LEVEL featureLevel);
/* On the frontend's device and queue, as its libretro interface gives them */
DrawContext *T3DCreateD3D12Context(const struct retro_hw_render_interface_d3d12 *iface);
#elif defined(HAVE_DEKO3D)
/* The same on the Nintendo Switch: docs/deko3d.md */
DrawContext *T3DCreateD3D12Context(const struct retro_hw_render_interface_deko3d *iface);
#endif

#ifdef __cplusplus
}
#endif
