/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* What is read back from framebuffers on Windows: from Direct3D 11 (WARP) and 9 through thin3d.h, and from OpenGL through
 * its render thread's queue. One that is late gives an earlier picture, never a mix of them or a wrong part. */

#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include <d3d9.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/CommonFuncs.h"
#include "Common/GPU/D3D9/D3D9StateCache.h"
#include "Common/GPU/OpenGL/GLCommon.h"
#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/GPU/OpenGL/GLRenderManager.h"
#include "Common/GPU/thin3d.h"
#include "Common/GPU/thin3d_create.h"

#define WIDTH 7
#define HEIGHT 3
#define STRIDE 11
#define UNTOUCHED 0xdeadbeefu
#define RED 0xff332211u
#define GREEN 0xff665544u
#define BLUE 0xff998877u

#define CHECK(a) do { if (!(a)) { printf("readbacktest:%d: %s\n", __LINE__, #a); return false; } } while (0)

static HWND open_window(void)
{
   return CreateWindowExA(0, "STATIC", "ReadbackTest", WS_POPUP, 0, 0, 32, 32, NULL, NULL, GetModuleHandleA(NULL), NULL);
}

static void clear(DrawContext *draw, DrawFramebuffer *fb, u32 color)
{
   RenderPassInfo rp;

   memset(&rp, 0, sizeof(rp));
   rp.color = rp.depth = rp.stencil = DRAW_LOAD_CLEAR;
   rp.clearColor = color;
   rp.clearDepth = 1.0f;
   draw_bind_target_info(draw, fb, &rp, "ReadbackTest");
}

/* WIDTH by HEIGHT pixels from there are of that color, and nothing else was written. */
static bool reads(DrawContext *draw, DrawFramebuffer *fb, DrawReadback mode, int from_x, int from_y, u32 color)
{
   u32 pixels[STRIDE * HEIGHT];
   int x, y, i;

   for (i = 0; i < STRIDE * HEIGHT; i++)
      pixels[i] = UNTOUCHED;
   CHECK(draw_read_framebuffer(draw, fb, DRAW_ASPECT_COLOR, from_x, from_y, WIDTH, HEIGHT, DATA_FORMAT_R8G8B8A8_UNORM, pixels, STRIDE, mode, "ReadbackTest"));
   for (y = 0; y < HEIGHT; y++)
      for (x = 0; x < STRIDE; x++)
         CHECK(pixels[y * STRIDE + x] == (x < WIDTH ? color : UNTOUCHED));
   return true;
}

static bool reads_565(DrawContext *draw, DrawFramebuffer *fb, DrawReadback mode, u32 color)
{
   const u16 want = (u16)(((color & 0xff) >> 3) | (((color >> 8) & 0xff) >> 2 << 5) | (((color >> 16) & 0xff) >> 3 << 11));
   u16 packed[WIDTH * HEIGHT];
   int i;

   memset(packed, 0, sizeof(packed));
   CHECK(draw_read_framebuffer(draw, fb, DRAW_ASPECT_COLOR, 600, 2, WIDTH, HEIGHT, DATA_FORMAT_R5G6B5_UNORM_PACK16, packed, WIDTH, mode, "ReadbackTest"));
   for (i = 0; i < WIDTH * HEIGHT; i++)
      CHECK(packed[i] == want);
   return true;
}

static bool reads_depth(DrawContext *draw, DrawFramebuffer *fb)
{
   float depth[STRIDE * HEIGHT];
   u8 stencil[STRIDE * HEIGHT];
   RenderPassInfo rp;
   int x, y, i;

   memset(&rp, 0, sizeof(rp));
   rp.color = DRAW_LOAD_KEEP;
   rp.depth = rp.stencil = DRAW_LOAD_CLEAR;
   rp.clearDepth = 0.25f;
   rp.clearStencil = 0x5a;
   draw_bind_target_info(draw, fb, &rp, "DepthReadbackTest");
   for (i = 0; i < STRIDE * HEIGHT; i++)
      depth[i] = -1.0f;
   memset(stencil, 0xcc, sizeof(stencil));
   CHECK(draw_read_framebuffer(draw, fb, DRAW_ASPECT_DEPTH, 600, 2, WIDTH, HEIGHT, DATA_FORMAT_D32F, depth, STRIDE, DRAW_READBACK_BLOCK, "DepthReadbackTest"));
   CHECK(draw_read_framebuffer(draw, fb, DRAW_ASPECT_STENCIL, 600, 2, WIDTH, HEIGHT, DATA_FORMAT_S8, stencil, STRIDE, DRAW_READBACK_BLOCK, "StencilReadbackTest"));
   for (y = 0; y < HEIGHT; y++)
      for (x = 0; x < STRIDE; x++)
      {
         CHECK(fabs(depth[y * STRIDE + x] - (x < WIDTH ? 0.25 : -1.0)) < 0.000001);
         CHECK(stencil[y * STRIDE + x] == (x < WIDTH ? 0x5a : 0xcc));
      }
   return true;
}

static bool d3d11_reads(DrawContext *draw, DrawFramebuffer *fb)
{
   clear(draw, fb, RED);
   CHECK(reads(draw, fb, DRAW_READBACK_OLD_DATA_OK, 2, 1, RED));
   clear(draw, fb, GREEN);
   CHECK(reads(draw, fb, DRAW_READBACK_OLD_DATA_OK, 2, 1, RED));  /* A fresh submission must not overwrite the cached result. */
   CHECK(reads(draw, fb, DRAW_READBACK_BLOCK, 2, 1, GREEN));  /* Blocking reads must return the current image. */
   clear(draw, fb, BLUE);
   CHECK(reads(draw, fb, DRAW_READBACK_OLD_DATA_OK, 2, 1, GREEN));  /* The blocking read also completed the previous staging copy. */
   CHECK(reads(draw, fb, DRAW_READBACK_BLOCK, 2, 1, BLUE));
   CHECK(reads(draw, fb, DRAW_READBACK_OLD_DATA_OK, 600, 2, BLUE));  /* Another place starts over. */
   clear(draw, fb, RED);
   CHECK(reads(draw, fb, DRAW_READBACK_BLOCK, 600, 2, RED));  /* Beyond the 512x512 shared staging area. */
   /* The delayed cache still has the one before at this rectangle; its earlier submission is allowed. */
   CHECK(reads_565(draw, fb, DRAW_READBACK_OLD_DATA_OK, BLUE));
   CHECK(reads_565(draw, fb, DRAW_READBACK_BLOCK, RED));
   /* (Wine keeps depth and stencil the way OpenGL does, the other way round in a pixel.) */
   return GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") || reads_depth(draw, fb);
}

static bool test_d3d11(void)
{
   ID3D11Device *device = NULL;
   ID3D11DeviceContext *context = NULL;
   D3D_FEATURE_LEVEL level;
   FramebufferDesc desc;
   DrawFramebuffer *fb;
   DrawContext *draw;
   bool ok;

   if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &device, &level, &context)))
   {
      printf("SKIP: no Direct3D 11 device\n");
      return true;
   }
   draw = T3DCreateD3D11Context(device, context, level);
   CHECK(draw);
   draw_begin_frame(draw);
   memset(&desc, 0, sizeof(desc));
   desc.width = 640;
   desc.height = 32;
   desc.depth = desc.numLayers = 1;
   desc.z_stencil = true;
   desc.tag = "ReadbackTest";
   fb = draw_create_framebuffer(draw, &desc);
   CHECK(fb);
   ok = d3d11_reads(draw, fb);
   draw_end_frame(draw);
   draw_bind_target(draw, NULL, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, "Unbind");
   draw_drop(fb);
   draw_destroy(draw);
   ID3D11DeviceContext_Release(context);
   ID3D11Device_Release(device);
   return ok;
}

static bool d3d9_reads(DrawContext *draw, IDirect3DDevice9 *device, DrawFramebuffer *fb, int width, u32 color)
{
   static const D3DRECT patch = { 2, 3, 9, 6 };
   u32 full[32 * 16];
   D3DVIEWPORT9 viewport;

   clear(draw, fb, color);
   /* A distinct rectangle catches wrong crop origins, not just pitch. */
   memset(&viewport, 0, sizeof(viewport));
   viewport.Width = width;
   viewport.Height = 16;
   viewport.MaxZ = 1.0f;
   CHECK(SUCCEEDED(IDirect3DDevice9_SetViewport(device, &viewport)));
   CHECK(SUCCEEDED(IDirect3DDevice9_SetRenderState(device, D3DRS_SCISSORTESTENABLE, FALSE)));
   CHECK(SUCCEEDED(IDirect3DDevice9_Clear(device, 1, &patch, D3DCLEAR_TARGET, 0xff112233, 1.0f, 0)));
   CHECK(SUCCEEDED(IDirect3DDevice9_BeginScene(device)));
   CHECK(reads(draw, fb, DRAW_READBACK_BLOCK, 2, 3, RED));
   CHECK(reads(draw, fb, DRAW_READBACK_OLD_DATA_OK, 2, 3, RED));
   CHECK(SUCCEEDED(IDirect3DDevice9_EndScene(device)));
   /* A full-target read exercises the uncropped path after cached crops. */
   CHECK(draw_read_framebuffer(draw, fb, DRAW_ASPECT_COLOR, 0, 0, width, 16, DATA_FORMAT_R8G8B8A8_UNORM, full, width, DRAW_READBACK_BLOCK, "ReadbackFullTest"));
   CHECK(full[0] == color);
   CHECK(full[3 * width + 2] == RED);
   return true;
}

static bool test_d3d9(void)
{
   static const int widths[] = { 16, 32, 16 };
   D3DPRESENT_PARAMETERS pp;
   IDirect3DDevice9 *device = NULL;
   IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
   HWND window = open_window();
   DrawContext *draw;
   bool ok = true;
   int i;

   CHECK(window);
   memset(&pp, 0, sizeof(pp));
   pp.Windowed = TRUE;
   pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
   pp.hDeviceWindow = window;
   pp.BackBufferWidth = pp.BackBufferHeight = 32;
   pp.BackBufferFormat = D3DFMT_UNKNOWN;
   if (!d3d || FAILED(IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
         D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp, &device)))
   {
      printf("SKIP: no Direct3D 9 device\n");
      return true;
   }
   dxstate_set_device(device);
   draw = T3DCreateDX9Context(device);
   CHECK(draw);
   for (i = 0; i < 3 && ok; i++)
   {
      FramebufferDesc desc;
      DrawFramebuffer *fb;

      memset(&desc, 0, sizeof(desc));
      desc.width = widths[i];
      desc.height = 16;
      desc.depth = desc.numLayers = 1;
      desc.tag = "ReadbackTest";
      fb = draw_create_framebuffer(draw, &desc);
      CHECK(fb);
      ok = d3d9_reads(draw, device, fb, widths[i], RED) && d3d9_reads(draw, device, fb, widths[i], GREEN);
      draw_drop(fb);
      draw_handle_event(draw, DRAW_EVENT_LOST_BACKBUFFER, 0, 0, NULL, NULL);
   }
   draw_destroy(draw);
   dxstate_set_device(NULL);
   IDirect3DDevice9_Release(device);
   IDirect3D9_Release(d3d);
   DestroyWindow(window);
   return ok;
}

static glr_runner_t runner;
static glr_framebuffer_t *target;
static glr_step_t step;

/* The context's entry points: the driver's, and opengl32's own for the GL 1.1 ones. */
static rglgen_func_t wgl_address(const char *name)
{
   PROC proc = wglGetProcAddress(name);

   if (!proc)
      proc = (PROC)GetProcAddress(GetModuleHandleA("opengl32.dll"), name);
   return (rglgen_func_t)proc;
}

/* Draws the target in that color and asks for it to be read back. */
static bool gl_asks(u32 color, bool finish)
{
   GLint binding = -1;

   if (finish)
      glFinish();  /* Test-only completion, never used by the delayed runtime path. */
   glBindFramebuffer(GL_FRAMEBUFFER, target->handle);
   glClearColor((color & 255) / 255.0f, ((color >> 8) & 255) / 255.0f, ((color >> 16) & 255) / 255.0f, 1.0f);
   glClear(GL_COLOR_BUFFER_BIT);
   glr_runner_steps(&runner, &step);
   glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &binding);
   return binding == 0 && glGetError() == GL_NO_ERROR;
}

static bool gl_has(u32 color, int width, int height)
{
   glr_readback_result_t *result = glr_readback_take(target->readback);
   bool same;
   size_t i;

   if (!result)
      return false;
   same = result->rect.w == width && result->rect.h == height && result->size == (size_t)width * height * 4;
   for (i = 0; same && i < result->size; i += 4)
      same = !memcmp(result->pixels + i, &color, 4);
   glr_readback_return(target->readback, result);
   return same;
}

static bool gl_has_nothing(void) { return !retro_atomic_load_acquire_ptr(&target->readback->completed); }

static void gl_part(int x, int y, int w, int h)
{
   step.u.readback.rect.x = x;
   step.u.readback.rect.y = y;
   step.u.readback.rect.w = w;
   step.u.readback.rect.h = h;
}

static bool gl_reads(void)
{
   glr_runner_start(&runner);
   target = (glr_framebuffer_t *)calloc(1, sizeof(*target));
   CHECK(target);
   target->object.type = GLR_FRAMEBUFFER;
   target->width = target->height = 16;
   target->readback = glr_readback_create();
   glGenTextures(1, &target->color_texture.texture);
   glBindTexture(GL_TEXTURE_2D, target->color_texture.texture);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   glGenFramebuffers(1, &target->handle);
   glBindFramebuffer(GL_FRAMEBUFFER, target->handle);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target->color_texture.texture, 0);
   CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
   step.type = GLR_STEP_READBACK;
   step.tag = "ReadbackTest";
   step.u.readback.src = target;
   step.u.readback.aspect = GL_COLOR_BUFFER_BIT;
   step.u.readback.delayed = true;

   gl_part(2, 1, 7, 3);
   CHECK(gl_asks(RED, false) && gl_has_nothing());
   CHECK(gl_asks(GREEN, true) && gl_has(RED, 7, 3));
   CHECK(gl_asks(BLUE, true) && gl_has(GREEN, 7, 3));
   gl_part(1, 2, 3, 2);
   glr_runner_steps(&runner, &step);  /* Discard pending copies of a different rectangle. */
   CHECK(gl_has_nothing());
   CHECK(gl_asks(RED, true) && gl_has(BLUE, 3, 2));
   CHECK(gl_asks(GREEN, true));  /* Leave the first in the mailbox, as if the CPU were busy. */
   CHECK(gl_asks(BLUE, true));  /* The second replaces it rather than queuing another full image. */
   CHECK(gl_has(GREEN, 3, 2) && gl_has_nothing());
   glr_object_destroy(&target->object);
   CHECK(glGetError() == GL_NO_ERROR);
   glr_runner_stop(&runner);
   return true;
}

static bool test_gl(void)
{
   PIXELFORMATDESCRIPTOR format;
   HWND window = open_window();
   HDC dc = GetDC(window);
   HGLRC context;
   bool ok = true;
   int index;

   memset(&format, 0, sizeof(format));
   format.nSize = sizeof(format);
   format.nVersion = 1;
   format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
   format.iPixelType = PFD_TYPE_RGBA;
   format.cColorBits = 32;
   index = ChoosePixelFormat(dc, &format);
   context = index && SetPixelFormat(dc, index, &format) ? wglCreateContext(dc) : NULL;
   if (!context || !wglMakeCurrent(dc, context))
   {
      printf("SKIP: no OpenGL context\n");
      return true;
   }
   GLResolveSymbols(wgl_address);
   while (glGetError() != GL_NO_ERROR)
      ;
   ResetGLExtensions();
   CheckGLExtensions();
   if (gl_version_at_least(3, 2))
      ok = gl_reads();
   else
      printf("SKIP: OpenGL is older than 3.2\n");
   wglMakeCurrent(NULL, NULL);
   wglDeleteContext(context);
   ReleaseDC(window, dc);
   DestroyWindow(window);
   return ok;
}

int main(void)
{
   const bool d3d11 = test_d3d11(), d3d9 = test_d3d9(), gl = test_gl();

   printf("readbacktest: Direct3D 11 %s, Direct3D 9 %s, OpenGL %s\n", d3d11 ? "ok" : "FAIL", d3d9 ? "ok" : "FAIL", gl ? "ok" : "FAIL");
   return d3d11 && d3d9 && gl ? 0 : 1;
}
