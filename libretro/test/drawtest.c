/* What draws through Common/GPU/thin3d.h, on a backend that only counts: that all it makes is freed, that nothing
 * is made twice, and what it asks to be drawn. */

#include <retro_posix_source.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/LogC.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/HW/VideoMemory.h"
#include "Core/System.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/PresentationCommon.h"
#include "GPU/Common/TextureShaderCommon.h"
#include "GPU/Common/temporal_upscaler.h"
#include "GPU/GPU.h"
#include "GPU/GPUC.h"
#include "GPU/GPUState.h"

static int failures, alive, made_pipelines, made_textures, draws;
static bool refuse_pipelines;
static int stride;
static u32 texels[512];
static float vertices[24];
static int bound_slot;
static DrawTexture *bound_texture;
static DrawFramebuffer *bound_target;
static int read_backs, notified[3];

#define CHECK(x) do { if (!(x)) { printf("drawtest:%d: %s\n", __LINE__, #x); failures++; } } while (0)

static bool near_to(float a, float b) { return fabs(a - b) < 0.00001; }

GPUStatistics gpuStats;
Config g_Config;
CoreParameter g_CoreParameter;
GEState gstate;
GPUStateCache gstate_c;

void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }

void CalculateDisplayOutputRect(FRect *rc, float w, float h)
{
   rc->x = w * 0.25f;
   rc->y = 0.0f;
   rc->w = w * 0.5f;
   rc->h = h;
}

/* What the framebuffer manager needs of the rest */
static CompatFlags compat;
uint64_t cpu_features_get(void) { return 0; }
GLExtensions gl_extensions;
u8 *g_memBase;
u32 g_MemorySize;
retro_atomic_int_t g_videoMemoryPending;

const char *RasterChannelToString(RasterChannel channel) { return channel == RASTER_COLOR ? "color" : "depth"; }
const u8 *GetPointerOrException(const u32 address) { return GetPointerUnchecked(address); }

const CompatFlags *psp_compat_flags(void) { return &compat; }
bool CanDeferVideoMemory(void) { return false; }
bool TrackVideoMemory(u32 address, u32 size, void *owner, video_memory_fill_t fill) { return false; }
bool ResolveVideoMemory(u32 address, u32 size) { return true; }
bool ResolveAllVideoMemory(void) { return true; }
bool ResolveVideoMemoryOwner(void *owner) { return true; }
bool DiscardVideoMemoryOwner(void *owner) { return true; }
bool PrepareVideoMemoryOverwrite(u32 address, u32 size) { return true; }
bool HasVideoMemoryBut(u32 address, u32 size, video_memory_fill_t fill) { return false; }
u32 video_memory_canonical(u32 address) { return address; }
bool IsRAMAddress(u32 address) { return false; }
void texture_cache_invalidate(struct texture_cache *cache, u32 address, int size, GPUInvalidationType type) { }
void gpu_write_color(u32 address, int size) { }
bool tu_active(void) { return false; }
bool tu_resolve(uint32_t fb_address, int scale, int src_x, int src_y, int width, int height, tu_frame_t *out) { return false; }
void texture_cache_forget_last(struct texture_cache *cache) { }
void texture_cache_framebuffer(struct texture_cache *cache, VirtualFramebuffer *framebuffer, FramebufferNotification msg) { notified[msg]++; }
void draw_engine_flush_depth(struct draw_engine *engine) { }
bool draw_engine_pending(const struct draw_engine *engine) { return false; }
void draw_engine_flush(struct draw_engine *engine) { }
void draw_engine_motion_vectors(struct draw_engine *engine, DrawFramebuffer *fbo, const struct tu_frame *frame) { }

typedef struct counted_pipeline
{
   DrawPipeline base;
   int stride;
} counted_pipeline_t;

static void destroy_object(DrawObject *object)
{
   alive--;
   free(object);
}

static void *make(size_t size)
{
   DrawObject *object = (DrawObject *)calloc(1, size);

   draw_object_init(object, destroy_object);
   alive++;
   return object;
}

static DrawSampler *create_sampler(DrawContext *draw, const SamplerStateDesc *desc)
{
   CHECK(desc->wrapU == DRAW_WRAP_CLAMP_TO_EDGE && desc->wrapV == DRAW_WRAP_CLAMP_TO_EDGE);
   return (DrawSampler *)make(sizeof(DrawSampler));
}

static DrawShader *create_shader(DrawContext *draw, ShaderStage stage, ShaderLanguage language, const char *code, const char *tag)
{
   DrawShader *shader = (DrawShader *)make(sizeof(DrawShader));

   CHECK(language == GLSL_VULKAN && strlen(code) > 20);
   shader->stage = stage;
   return shader;
}

static DrawPipeline *create_pipeline(DrawContext *draw, const PipelineDesc *desc, const char *tag)
{
   counted_pipeline_t *pipeline;

   made_pipelines++;
   CHECK(desc->vs && desc->vs->stage == SHADER_STAGE_VERTEX);
   CHECK(desc->fs && desc->fs->stage == SHADER_STAGE_FRAGMENT);
   CHECK(desc->inputLayout->numAttributes > 0);
   if (refuse_pipelines)
      return NULL;
   pipeline = (counted_pipeline_t *)make(sizeof(*pipeline));
   pipeline->stride = desc->inputLayout->stride;
   return &pipeline->base;
}

static DrawTexture *create_texture(DrawContext *draw, const TextureDesc *desc)
{
   DrawTexture *texture = (DrawTexture *)make(sizeof(DrawTexture));

   made_textures++;
   texture->width = desc->width;
   texture->height = desc->height;
   texture->format = desc->format;
   if (desc->numInitData)
      memcpy(texels, desc->initData[0], sizeof(texels));
   return texture;
}

static DrawFramebuffer *create_framebuffer(DrawContext *draw, const FramebufferDesc *desc)
{
   DrawFramebuffer *fbo = (DrawFramebuffer *)make(sizeof(DrawFramebuffer));

   fbo->width = desc->width;
   fbo->height = desc->height;
   fbo->layers = desc->numLayers;
   return fbo;
}

static void update_texture(DrawContext *draw, DrawTexture *texture, const u8 *const *data, int levels, TextureCallback callback, void *user) { }
static void bind_target(DrawContext *draw, DrawFramebuffer *fbo, const RenderPassInfo *info, const char *tag) { bound_target = fbo; }
static void bind_framebuffer_texture(DrawContext *draw, DrawFramebuffer *fbo, int slot, int aspects, int layer) { CHECK(fbo && fbo != bound_target); }
static void framebuffer_size(DrawContext *draw, DrawFramebuffer *fbo, int *w, int *h) { *w = fbo->width; *h = fbo->height; }
static void invalidate_framebuffer(DrawContext *draw, FBInvalidationStage what, int aspects) { }
static u32 format_support(DrawContext *draw, DataFormat format) { return FMT_TEXTURE; }
static void set_stencil(DrawContext *draw, u8 write_mask, u8 reference, u8 compare_mask) { }

static bool read_framebuffer(DrawContext *draw, DrawFramebuffer *fbo, int aspects, int x, int y, int w, int h, DataFormat format, void *pixels, int pixel_stride, DrawReadback mode, const char *tag)
{
   read_backs++;
   *(u32 *)pixels = 0x12345678;
   return true;
}

static void bind_texture(DrawContext *draw, int slot, DrawTexture *texture, bool array) { bound_slot = slot; bound_texture = texture; }
static void bind_sampler(DrawContext *draw, int slot, DrawSampler *sampler) { CHECK(sampler != NULL); }
static void bind_pipeline(DrawContext *draw, DrawPipeline *pipeline) { stride = ((counted_pipeline_t *)pipeline)->stride; }
static void set_uniforms(DrawContext *draw, const void *ub, size_t size) { CHECK(size > 0); }
static void set_scissor(DrawContext *draw, int x, int y, int w, int h) { }
static void set_viewport(DrawContext *draw, const DrawViewport *viewport) { CHECK(viewport->MaxDepth == 1.0f); }
static void invalidate(DrawContext *draw) { }

static void draw_them(DrawContext *draw, const void *data, int count)
{
   draws++;
   memcpy(vertices, data, count * stride);
}

static draw_ops_t ops;
static DrawContext context;

static void test_draw2d(void)
{
   static draw2d_t d2d;
   Draw2DVertex strip[4];
   float scale;

   memset(strip, 0, sizeof(strip));
   draw2d_set_device(&d2d, &context);
   draw2d_make_pipelines(&d2d);
   /* Without depth writes only those for color can be. */
   CHECK(made_pipelines == 2 + 12 + DEPAL_SHADERS);
   CHECK(!draw2d_pipeline(&d2d, DRAW2D_COPY_DEPTH));
   context.caps.fragmentShaderDepthWriteSupported = true;
   draw2d_make_pipelines(&d2d);
   draw2d_make_pipelines(&d2d);
   CHECK(made_pipelines == DRAW2D_SHADERS + 12 + DEPAL_SHADERS);

   CHECK(draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_565, GE_FORMAT_565, &scale) == draw2d_pipeline(&d2d, DRAW2D_COPY_COLOR) && scale == 1.0f);
   CHECK(draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_565, GE_FORMAT_8888, &scale) && scale == 0.5f);
   CHECK(draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_8888, GE_FORMAT_4444, &scale) && scale == 2.0f);
   CHECK(draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_8888, GE_FORMAT_4444, &scale) && scale == 2.0f);
   CHECK(made_pipelines == DRAW2D_SHADERS + 12 + DEPAL_SHADERS);

   /* One that fails isn't tried at every draw. */
   draw_drop(d2d.reinterpret[GE_FORMAT_4444][GE_FORMAT_5551].pipeline);
   refuse_pipelines = true;
   CHECK(!draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_4444, GE_FORMAT_5551, &scale));
   refuse_pipelines = false;
   CHECK(!draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_4444, GE_FORMAT_5551, &scale));
   CHECK(made_pipelines == DRAW2D_SHADERS + 13 + DEPAL_SHADERS);

   draws = 0;
   draw2d_blit(&d2d, draw2d_pipeline(&d2d, DRAW2D_COPY_COLOR), 0, 0, 480, 272, 0, 0, 240, 272, 480, 272, 480, 272, true, 1);
   CHECK(draws == 1 && near_to(vertices[0], -1.0f) && near_to(vertices[1], -1.0f) && vertices[2] == 0.0f && vertices[3] == 0.0f);
   CHECK(near_to(vertices[12], 0.0f) && near_to(vertices[13], 1.0f) && vertices[14] == 1.0f && vertices[15] == 1.0f);
   draw2d_strip(&d2d, NULL, strip, 4, false, draw2d_pipeline(&d2d, DRAW2D_COPY_DEPTH), 1.0f, 1.0f, 0);
   CHECK(draws == 2);

   draw2d_set_device(&d2d, NULL);
   CHECK(alive == 0);
}

static void test_cluts(void)
{
   static clut_cache_t cache;
   const ClutTexture *tex;
   u32 clut[256];
   int i;

   /* 16 that rise, then 32, then the rest falls */
   for (i = 0; i < 256; i++)
      clut[i] = i < 16 ? (u32)i * 0x01010101 : i < 48 ? (u32)(i - 16) * 0x01010101 : (u32)(255 - i) * 0x01010101;
   clut_cache_set_device(&cache, &context);
   made_textures = 0;
   tex = clut_cache_get(&cache, GE_CMODE_32BIT_ABGR8888, 1234, clut);
   CHECK(tex && tex->texture && made_textures == 1);
   CHECK(tex->rampStarts[0] == 0 && tex->rampLengths[0] == 16);
   CHECK(tex->rampStarts[1] == 16 && tex->rampLengths[1] == 33);
   CHECK(tex->rampStarts[2] == 49 && tex->rampLengths[2] == 1);
   CHECK(!memcmp(texels, clut, sizeof(clut)) && texels[256] == 0 && texels[511] == 0);
   CHECK(clut_cache_get(&cache, GE_CMODE_32BIT_ABGR8888, 1234, clut) == tex && made_textures == 1);
   for (i = 0; i < 40; i++)
      clut_cache_get(&cache, GE_CMODE_16BIT_ABGR4444, 5000 + i * 4, clut);
   CHECK(made_textures == 41 && cache.count == 41);

   gpuStats.totals.numFlips = 100;
   clut_cache_get(&cache, GE_CMODE_32BIT_ABGR8888, 1234, clut);
   gpuStats.totals.numFlips = 130;
   clut_cache_decimate(&cache);
   CHECK(cache.count == 1 && cache.textures[0].id == (1234 ^ GE_CMODE_32BIT_ABGR8888) && gpuStats.perFrame.numClutTextures == 1);
   CHECK(alive == 1);
   clut_cache_set_device(&cache, NULL);
   CHECK(alive == 0);
}

static u32 look_up(DepalShader shader, const DepalUniforms *u, const float *color, u32 pixel)
{
   const float *v = u->values;
   float c = 0.0f;
   int i;

   if (shader < DEPAL_DEPTH_565)
      return ((pixel >> (u32)v[0]) & (u32)v[1]) | (u32)v[2];
   for (i = 0; i < 4; i++)
      c += color[i] * u->channel[i];
   if (shader == DEPAL_UPPER_5551)
      c = (float)floor(floor(color[3]) * 128.0f + color[2] * 64.0f) * v[2] + v[3];
   else if (shader == DEPAL_MODULO)
      c = (float)fmod(c * v[0], v[1]) * v[2] + v[3];
   else
      c = c * v[0] * v[2] + v[3];
   return (u32)(c * 512.0f);
}

/* What a palette is looked up by: the same with whole numbers and without, where the index is part of a channel. */
static void test_palettes(void)
{
   static const u8 bits[4][4] = { { 5, 6, 5, 0 }, { 5, 5, 5, 1 }, { 4, 4, 4, 4 }, { 8, 8, 8, 8 } };
   static draw2d_t d2d;
   DepalConfig config;
   DepalUniforms whole, parts;
   int format, channel, i, before;

   memset(&config, 0, sizeof(config));
   config.textureFormat = GE_TFMT_CLUT32;
   for (format = 0; format < 4; format++)
      for (channel = 0, config.shift = 0; channel < 4; config.shift += bits[format][channel++])
      {
         const u32 mask = (1u << bits[format][channel]) - 1;

         if (!mask)
            continue;
         config.bufferFormat = (GEBufferFormat)format;
         config.mask = mask;
         config.startPos = 256;
         for (i = 0; i <= (int)mask; i++)
         {
            const DepalShader with = depal_shader_choose(GLSL_VULKAN, &config, &whole);
            const DepalShader without = depal_shader_choose(GLSL_1xx, &config, &parts);
            float color[4] = { 0.7f, 0.7f, 0.7f, 0.7f };

            color[channel] = (float)i / mask;
            CHECK(with == (DepalShader)format && depal_shader_exists(GLSL_1xx, without));
            CHECK(look_up(with, &whole, color, (u32)i << config.shift | (config.shift ? 1 : 0)) == (u32)i + 256);
            CHECK(look_up(without, &parts, color, 0) == (u32)i + 256);
         }
      }

   /* SOCOM's, depth, and the ones between two colors */
   memset(&config, 0, sizeof(config));
   config.mask = 0xFF;
   config.bufferFormat = GE_FORMAT_5551;
   config.textureFormat = GE_TFMT_CLUT8;
   CHECK(depal_shader_choose(GLSL_VULKAN, &config, &whole) == DEPAL_UPPER_5551 && depal_shader_choose(D3D9_TOKENS, &config, &parts) == DEPAL_UPPER_5551);
   CHECK(!memcmp(&whole, &parts, sizeof(whole)));
   config.bufferFormat = GE_FORMAT_DEPTH16;
   config.depthUpperBits = 2;
   CHECK(depal_shader_choose(GLSL_3xx, &config, &whole) == DEPAL_DEPTH16_SWIZZLED);
   config.textureFormat = GE_TFMT_5650;
   CHECK(depal_shader_choose(GLSL_3xx, &config, &whole) == DEPAL_DEPTH_565_SWIZZLED);
   CHECK(depal_shader_choose(GLSL_1xx, &config, &whole) == DEPAL_DEPTH_565);
   config.bufferFormat = GE_FORMAT_565;
   config.shift = 5;
   config.smoothedDepal = true;
   CHECK(depal_shader_choose(GLSL_3xx, &config, &whole) == DEPAL_SMOOTHED && whole.channel[1] == 1.0f && whole.values[0] == 63.0f);
   CHECK(depal_shader_choose(D3D9_TOKENS, &config, &whole) == DEPAL_LINEAR);

   /* All are made ahead: a palette that wasn't seen before makes none. */
   draw2d_set_device(&d2d, &context);
   draw2d_make_pipelines(&d2d);
   before = made_pipelines;
   for (i = 0; i < 6 * 2 * 2 * 8; i++)
   {
      config.bufferFormat = (GEBufferFormat)(i % 6);
      config.textureFormat = i / 6 % 2 ? GE_TFMT_CLUT8 : GE_TFMT_CLUT32;
      config.smoothedDepal = i % 6 < 2 && i / 12 % 2;
      config.shift = i / 24 * 5;
      CHECK(draw2d_palette_pipeline(&d2d, &config) != NULL);
   }
   CHECK(made_pipelines == before);
   draw2d_set_device(&d2d, NULL);
   CHECK(alive == 0);
}

static void test_presentation(void)
{
   static presentation_t p;
   DrawTexture *texture;
   TextureDesc desc;
   int before;

   presentation_set_device(&p, &context);
   before = alive;
   p.width = 960;
   p.height = 544;
   memset(&desc, 0, sizeof(desc));
   desc.width = 512;
   desc.height = 272;
   texture = draw_create_texture(&context, &desc);

   draws = 0;
   presentation_source_blank(&p);
   presentation_prepare(&p, 0, 0.0f, 0.0f, 1.0f, 1.0f);
   presentation_copy_to_output(&p);
   CHECK(p.presented && draws == 0);

   /* The same one twice, which mustn't free it in between */
   presentation_source_texture(&p, texture);
   draw_release(texture);
   presentation_source_texture(&p, texture);
   CHECK(alive == before + 1);
   presentation_prepare(&p, PRESENT_FLIPPED, 0.0f, 0.0f, 0.9375f, 1.0f);
   bound_texture = NULL;
   presentation_copy_to_output(&p);
   CHECK(draws == 1 && bound_texture == texture && bound_slot == 0);
   CHECK(near_to(vertices[0], -0.5f) && near_to(vertices[1], 1.0f) && vertices[3] == 0.0f && vertices[4] == 0.0f);
   CHECK(near_to(vertices[18], 0.5f) && near_to(vertices[19], -1.0f) && vertices[21] == 0.9375f && vertices[22] == 1.0f);
   /* It lets go of what it has drawn. */
   CHECK(alive == before);
   presentation_set_device(&p, NULL);
}

static VirtualFramebuffer *set_target(framebuffer_manager_t *m, u32 address, int fb_stride, GEBufferFormat format)
{
   bool changed;

   gstate.fbptr = address & 0x1FFFF0;
   gstate.fbwidth = fb_stride;
   gstate_c.framebufFormat = format;
   return fbm_set_render_target(m, true, 0, &changed);
}

static void test_framebuffers(void)
{
   static framebuffer_manager_t m;
   static const LostFramebuffer lost = { 0x04000000, 512, GE_FORMAT_8888, true, 0 };
   VirtualFramebuffer *front, *back, *other;
   DrawFramebuffer *temp;
   bool changed;
   int made, i;

   g_CoreParameter.renderWidth = 960;
   g_CoreParameter.renderHeight = 544;
   g_CoreParameter.renderScaleFactor = 2;
   g_Config.iInternalResolution = 2;
   gpuStats.totals.numFlips = 1;
   gstate.region2 = 479 | (271 << 10);
   gstate.scissor2 = 479 | (271 << 10);
   gstate.viewportxscale = gstate.viewportyscale = 0;

   fbm_init(&m, &context);
   fbm_start(&m, 0);
   made = made_pipelines;

   front = set_target(&m, 0x04000000, 512, GE_FORMAT_8888);
   CHECK(front && front->width == 480 && front->height == 272 && front->renderWidth == 960 && front->fbo && bound_target == front->fbo);
   CHECK(fbm_set_render_target(&m, false, 0, &changed) == front && !changed);
   back = set_target(&m, 0x04088000, 512, GE_FORMAT_8888);
   CHECK(back && back != front && RBUF_LEN(m.vfbs) == 2 && m.currentRenderVfb == back);
   CHECK(set_target(&m, 0x04000000, 512, GE_FORMAT_8888) == front && RBUF_LEN(m.vfbs) == 2);
   CHECK(fbm_may_intersect(&m, 0x44088000) && !fbm_may_intersect(&m, 0x04110000) && !fbm_may_intersect(&m, 0x08800000));
   CHECK(notified[NOTIFY_FB_CREATED] == 2);

   /* Another format at the same address gets what the first has. */
   draws = 0;
   other = set_target(&m, 0x04000000, 512, GE_FORMAT_5551);
   CHECK(other != front && RBUF_LEN(m.vfbs) == 3 && draws == 1);

   /* From one to another, then out to memory, and from there */
   draws = read_backs = 0;
   CHECK(fbm_block_transfer_before(&m, 0x04088000, 512, 0, 0, 0x04000000, 512, 0, 0, 480, 272, 4, 0) && draws >= 1 && !read_backs);
   CHECK(!fbm_block_transfer_before(&m, 0x08900000, 512, 0, 0, 0x04088000, 512, 0, 0, 480, 272, 4, 0) && read_backs == 1);
   CHECK(*(const u32 *)GetPointerUnchecked(0x04088000) == 0x12345678 && back->memoryUpdated);
   draws = 0;
   CHECK(!fbm_block_transfer_before(&m, 0x04088000, 512, 0, 0, 0x08900000, 512, 0, 0, 480, 272, 4, 0));
   fbm_block_transfer_after(&m, 0x04088000, 512, 0, 0, 0x08900000, 512, 0, 0, 480, 272, 4, 0);
   CHECK(draws == 1 && !back->memoryUpdated);

   /* One that it draws to is copied to be read. The copy is made once. */
   CHECK(set_target(&m, 0x04000000, 512, GE_FORMAT_8888) == front);
   draws = 0;
   CHECK(fbm_bind_as_texture(&m, 0, front, BINDFBCOLOR_MAY_COPY, 0) && draws == 1);
   CHECK(fbm_bind_as_texture(&m, 0, front, BINDFBCOLOR_MAY_COPY, 0) && draws == 1);
   temp = fbm_temp_fbo(&m, TEMP_FBO_DEPAL, 64, 32);
   CHECK(temp && fbm_temp_fbo(&m, TEMP_FBO_DEPAL, 64, 32) == temp && fbm_temp_fbo(&m, TEMP_FBO_BLIT, 64, 32) != temp);

   /* Shown: what was drawn, and what a load lost for a while only */
   fbm_set_display(&m, 0x04088000, 512, GE_FORMAT_8888);
   fbm_prepare_display(&m, true);
   CHECK(m.displayFramebuf == back && m.presentation.framebuffer == back->fbo && fbm_display_vfb(&m) == back);
   fbm_destroy_all(&m);
   CHECK(RBUF_LEN(m.vfbs) == 0 && notified[NOTIFY_FB_DESTROYED] == 4);
   back = set_target(&m, 0x04088000, 512, GE_FORMAT_8888);
   fbm_set_lost(&m, &lost, 1);
   fbm_set_display(&m, 0x04000000, 512, GE_FORMAT_8888);
   made_textures = 0;
   for (i = 0; i < 12; i++)
      fbm_prepare_display(&m, true);
   CHECK(RBUF_LEN(m.lost) == 0 && made_textures == 1);

   /* Those that nothing uses go. */
   gpuStats.totals.numFlips = 20;
   set_target(&m, 0x04000000, 512, GE_FORMAT_8888);
   CHECK(RBUF_LEN(m.vfbs) == 2);
   fbm_begin_frame(&m);
   CHECK(RBUF_LEN(m.vfbs) == 1 && RBUF_LEN(m.tempFBOs) == 0);

   /* All pipelines were there at the start. */
   CHECK(made_pipelines == made);
   fbm_destroy(&m);
}

int main(void)
{
   ops.create_sampler = create_sampler;
   ops.create_shader = create_shader;
   ops.create_pipeline = create_pipeline;
   ops.create_texture = create_texture;
   ops.bind_texture = bind_texture;
   ops.bind_sampler = bind_sampler;
   ops.bind_pipeline = bind_pipeline;
   ops.set_uniforms = set_uniforms;
   ops.set_scissor = set_scissor;
   ops.set_viewport = set_viewport;
   ops.draw = draw_them;
   ops.invalidate = invalidate;
   ops.create_framebuffer = create_framebuffer;
   ops.update_texture = update_texture;
   ops.bind_target = bind_target;
   ops.bind_framebuffer_texture = bind_framebuffer_texture;
   ops.framebuffer_size = framebuffer_size;
   ops.invalidate_framebuffer = invalidate_framebuffer;
   ops.format_support = format_support;
   ops.set_stencil = set_stencil;
   ops.read_framebuffer = read_framebuffer;
   context.ops = &ops;
   shader_language_init(&context.shaderLanguageDesc, GLSL_VULKAN);

   test_draw2d();
   test_cluts();
   test_palettes();
   CHECK(draw_create_presets(&context));
   test_presentation();
   g_MemorySize = 0x02000000;
   g_memBase = (u8 *)calloc(1, 0x0A000000);
   CHECK(g_memBase != NULL);
   test_framebuffers();
   free(g_memBase);
   draw_destroy_presets(&context);
   CHECK(alive == 0);

   printf("drawtest: %s\n", failures ? "FAIL" : "ok");
   return failures ? 1 : 0;
}
