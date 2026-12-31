/* What draws through Common/GPU/thin3d.h, on a backend that only counts: that all it makes is freed, that nothing
 * is made twice, and what it asks to be drawn. */

#include <retro_posix_source.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/LogC.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/Common/PresentationCommon.h"
#include "GPU/Common/TextureShaderCommon.h"
#include "GPU/GPU.h"
#include "GPU/GPUState.h"

static int failures, alive, made_pipelines, made_textures, draws;
static bool refuse_pipelines;
static int stride;
static u32 texels[512];
static float vertices[24];
static int bound_slot;
static DrawTexture *bound_texture;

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
   if (desc->numInitData)
      memcpy(texels, desc->initData[0], sizeof(texels));
   return texture;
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
   CHECK(made_pipelines == 2);
   CHECK(!draw2d_pipeline(&d2d, DRAW2D_COPY_DEPTH));
   context.caps.fragmentShaderDepthWriteSupported = true;
   draw2d_make_pipelines(&d2d);
   draw2d_make_pipelines(&d2d);
   CHECK(made_pipelines == DRAW2D_SHADERS);

   CHECK(draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_565, GE_FORMAT_565, &scale) == draw2d_pipeline(&d2d, DRAW2D_COPY_COLOR) && scale == 1.0f);
   CHECK(draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_565, GE_FORMAT_8888, &scale) && scale == 0.5f);
   CHECK(draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_8888, GE_FORMAT_4444, &scale) && scale == 2.0f);
   CHECK(draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_8888, GE_FORMAT_4444, &scale) && scale == 2.0f);
   CHECK(made_pipelines == DRAW2D_SHADERS + 2);

   /* One that fails isn't tried at every draw. */
   refuse_pipelines = true;
   CHECK(!draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_4444, GE_FORMAT_5551, &scale));
   refuse_pipelines = false;
   CHECK(!draw2d_reinterpret_pipeline(&d2d, GE_FORMAT_4444, GE_FORMAT_5551, &scale));
   CHECK(made_pipelines == DRAW2D_SHADERS + 3);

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
   static depal_shaders_t shaders;
   static draw2d_t d2d;
   const ClutTexture *tex;
   const Draw2DPipeline *pipeline;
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

   draw2d_set_device(&d2d, &context);
   shaders.draw2d = &d2d;
   made_pipelines = 0;
   pipeline = depal_shaders_get(&shaders, 0xFF, GE_TFMT_CLUT8, GE_FORMAT_8888, false, 0);
   CHECK(pipeline && made_pipelines == 1);
   for (i = 1; i < 40; i++)
      CHECK(depal_shaders_get(&shaders, 0xFF, GE_TFMT_CLUT8, GE_FORMAT_8888, false, i) != NULL);
   CHECK(depal_shaders_get(&shaders, 0xFF, GE_TFMT_CLUT8, GE_FORMAT_8888, false, 0) == pipeline && made_pipelines == 40);
   CHECK(depal_shaders_sampler(&shaders, true) != depal_shaders_sampler(&shaders, false));
   depal_shaders_clear(&shaders);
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
   context.ops = &ops;
   shader_language_init(&context.shaderLanguageDesc, GLSL_VULKAN);

   test_draw2d();
   test_cluts();
   CHECK(draw_create_presets(&context));
   test_presentation();
   draw_destroy_presets(&context);
   CHECK(alive == 0);

   printf("drawtest: %s\n", failures ? "FAIL" : "ok");
   return failures ? 1 : 0;
}
