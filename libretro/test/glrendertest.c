/* Common/GPU/OpenGL on a real GL context without a window (Mesa's llvmpipe is enough): one thread records frames, this
 * one runs them, and what is read back has to be what was drawn. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <retro_miscellaneous.h>
#include <rthreads/rthreads.h>

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/GPU/OpenGL/GLRenderManager.h"

enum { SIDE = 16, RED = (int)0xFF0000FFu, GREEN = (int)0xFF00FF00u, BLUE = (int)0xFFFF0000u, BLACK = (int)0xFF000000u };

static int failures;

#define CHECK(x) do { if (!(x)) { printf("glrendertest:%d: %s\n", __LINE__, #x); failures++; } } while (0)

typedef struct vertex
{
   float x, y, z;
   u32 color;
} vertex_t;

typedef struct test
{
   gl_render_manager_t m;
   glr_push_buffer_t *vertices[GLR_FRAMES];
   glr_push_buffer_t *indices[GLR_FRAMES];
   glr_input_layout_t *layout;
   glr_shader_t *vs, *fs;
   glr_program_t *program;
   GLint locations[2];
   glr_framebuffer_t *a, *b;
} test_t;

static const RenderPassInfo keep = { DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, DRAW_LOAD_KEEP, 0, 0.0f, 0 };

static void make_all(test_t *t)
{
   static const glr_attribute_t attributes[] = { { 0, 3, GL_FALSE, GL_FLOAT, 0 }, { 1, 4, GL_TRUE, GL_UNSIGNED_BYTE, 12 } };
   static const glr_semantic_t semantics[] = { { 0, "position" }, { 1, "color" } };
   static const glr_uniform_t uniforms[] = { { "u_scale", -1, true }, { "u_missing", -1, false } };
   glr_program_desc_t desc;
   int i;

   for (i = 0; i < GLR_FRAMES; i++)
   {
      t->vertices[i] = glr_create_push_buffer(&t->m, i, GL_ARRAY_BUFFER, 1024, 32);
      t->indices[i] = glr_create_push_buffer(&t->m, i, GL_ELEMENT_ARRAY_BUFFER, 1024, 32);
   }
   t->layout = glr_create_input_layout(attributes, 2, sizeof(vertex_t));
   t->vs = glr_create_shader(&t->m, GL_VERTEX_SHADER, "#version 120\n",
         "attribute vec3 position; attribute vec4 color; varying vec4 v; uniform vec2 u_scale;\n"
         "void main() { v = color; gl_Position = vec4(position.xy * u_scale, position.z, 1.0); }\n", "test vs");
   t->fs = glr_create_shader(&t->m, GL_FRAGMENT_SHADER, "#version 120\n",
         "varying vec4 v; void main() { gl_FragColor = v; }\n", "test fs");
   memset(&desc, 0, sizeof(desc));
   desc.vs = t->vs;
   desc.fs = t->fs;
   desc.semantics = semantics;
   desc.numSemantics = 2;
   desc.uniforms = uniforms;
   desc.numUniforms = 2;
   desc.locations = t->locations;
   t->program = glr_create_program(&t->m, &desc);
   t->a = glr_create_framebuffer(&t->m, SIDE, SIDE, true);
   t->b = glr_create_framebuffer(&t->m, SIDE, SIDE, true);
}

static void delete_all(test_t *t)
{
   int i;

   for (i = 0; i < GLR_FRAMES; i++)
   {
      glr_delete(&t->m, t->vertices[i]);
      glr_delete(&t->m, t->indices[i]);
   }
   glr_delete(&t->m, t->layout);
   glr_delete(&t->m, t->program);
   glr_delete(&t->m, t->vs);
   glr_delete(&t->m, t->fs);
   glr_delete(&t->m, t->a);
   glr_delete(&t->m, t->b);
}

static void begin(test_t *t)
{
   glr_begin_frame(&t->m);
   glr_push_begin(&t->m, t->vertices[t->m.frame]);
   glr_push_begin(&t->m, t->indices[t->m.frame]);
}

static void end(test_t *t)
{
   glr_finish(&t->m);
   glr_present(&t->m);
}

static void clear_to(test_t *t, glr_framebuffer_t *fb, int color, float depth, u8 stencil)
{
   RenderPassInfo pass;

   pass.color = DRAW_LOAD_CLEAR;
   pass.depth = DRAW_LOAD_CLEAR;
   pass.stencil = DRAW_LOAD_CLEAR;
   pass.clearColor = (u32)color;
   pass.clearDepth = depth;
   pass.clearStencil = stencil;
   glr_bind_target(&t->m, fb, &pass, "clear");
}

static void set_state(test_t *t)
{
   const float scale[2] = { 1.0f, 1.0f };

   glr_set_viewport(&t->m, 0.0f, 0.0f, SIDE, SIDE, 0.0f, 1.0f);
   glr_set_scissor(&t->m, 0, 0, SIDE, SIDE);
   glr_set_no_blend(&t->m, 0xF);
   glr_set_raster(&t->m, false, GL_CCW, GL_BACK, false, false);
   glr_set_depth(&t->m, false, false, GL_ALWAYS);
   glr_set_stencil_disabled(&t->m);
   glr_bind_program(&t->m, t->program);
   glr_uniform_f(&t->m, &t->locations[0], 2, scale);
   glr_uniform_f(&t->m, &t->locations[1], 2, scale);
}

/* From x0 to x1 of -1 to 1, and all of the height */
static void quad(test_t *t, float x0, float x1, float z, int color)
{
   static const u16 order[6] = { 0, 1, 2, 2, 1, 3 };
   const glr_buffer_t *vertices, *indices;
   u32 v, i;
   vertex_t *out = (vertex_t *)glr_push(t->vertices[t->m.frame], sizeof(vertex_t) * 4, 4, &vertices, &v);
   int n;

   memcpy(glr_push(t->indices[t->m.frame], sizeof(order), 2, &indices, &i), order, sizeof(order));
   for (n = 0; n < 4; n++)
   {
      out[n].x = (n & 1) ? x1 : x0;
      out[n].y = (n & 2) ? 1.0f : -1.0f;
      out[n].z = z;
      out[n].color = (u32)color;
   }
   glr_draw_indexed(&t->m, t->layout, vertices, v, indices, i, GL_TRIANGLES, 6, 3);
}

static int pixel(test_t *t, glr_framebuffer_t *fb, int x, int y)
{
   glr_rect_t rect;
   int color = 0;

   rect.x = x;
   rect.y = y;
   rect.w = 1;
   rect.h = 1;
   CHECK(glr_read_framebuffer(&t->m, fb, GL_COLOR_BUFFER_BIT, &rect, DATA_FORMAT_R8G8B8A8_UNORM, (u8 *)&color, 1, DRAW_READBACK_BLOCK, "pixel"));
   return color;
}

/* Straight to the destination, with gaps, and in another format */
static void test_readbacks(test_t *t)
{
   int pixels[4 * 8];
   u16 packed[3 * 4];
   glr_rect_t rect;
   int i;

   begin(t);
   clear_to(t, t->a, RED, 1.0f, 0);
   set_state(t);
   quad(t, 0.0f, 1.0f, 0.0f, GREEN);
   memset(pixels, 0x55, sizeof(pixels));
   rect.x = SIDE / 2 - 1;
   rect.y = 3;
   rect.w = 3;
   rect.h = 4;
   CHECK(glr_read_framebuffer(&t->m, t->a, GL_COLOR_BUFFER_BIT, &rect, DATA_FORMAT_R8G8B8A8_UNORM, (u8 *)pixels, 8, DRAW_READBACK_BLOCK, "stride"));
   for (i = 0; i < 4 * 8; i++)
      CHECK(pixels[i] == (i % 8 == 0 ? RED : (i % 8 < 3 ? GREEN : 0x55555555)));
   CHECK(glr_read_framebuffer(&t->m, t->a, GL_COLOR_BUFFER_BIT, &rect, DATA_FORMAT_R5G6B5_UNORM_PACK16, (u8 *)packed, 3, DRAW_READBACK_BLOCK, "565"));
   for (i = 0; i < 3 * 4; i++)
      CHECK(packed[i] == (i % 3 == 0 ? 0x001F : 0x07E0));
   end(t);
}

/* A wait in the middle of a frame doesn't lose what comes after it, or change what came before. */
static void test_sync(test_t *t)
{
   int i;

   begin(t);
   clear_to(t, t->a, BLACK, 1.0f, 0);
   set_state(t);
   quad(t, -1.0f, 0.0f, 0.0f, RED);
   CHECK(pixel(t, t->a, 1, 1) == RED);
   for (i = 0; i < 40; i++)
   {
      glr_bind_target(&t->m, t->a, &keep, "again");
      set_state(t);
      quad(t, 0.0f, 1.0f, 0.0f, (i & 1) ? GREEN : BLUE);
      if (i % 13 == 0)
         CHECK(pixel(t, t->a, SIDE - 1, 1) == ((i & 1) ? GREEN : BLUE));
   }
   CHECK(pixel(t, t->a, 1, 1) == RED);
   CHECK(pixel(t, t->a, SIDE - 1, 1) == GREEN);
   end(t);
}

/* A step starts with a clear, whatever could be written to in the one before. */
static void test_clear_masks(test_t *t)
{
   begin(t);
   clear_to(t, t->b, BLACK, 1.0f, 0);
   clear_to(t, t->a, BLACK, 1.0f, 1);
   set_state(t);
   glr_set_depth(&t->m, true, false, GL_LEQUAL);
   glr_set_stencil(&t->m, true, GL_ALWAYS, 0, 0xFF, 0, GL_KEEP, GL_KEEP, GL_KEEP);
   glr_set_no_blend(&t->m, 0);
   quad(t, -1.0f, 1.0f, 0.0f, RED);

   clear_to(t, t->b, BLUE, 0.0f, 2);
   set_state(t);
   /* Behind what it was cleared to */
   glr_set_depth(&t->m, true, false, GL_LESS);
   quad(t, -1.0f, 0.0f, 0.5f, RED);
   glr_set_depth(&t->m, false, false, GL_ALWAYS);
   glr_set_stencil(&t->m, true, GL_EQUAL, 2, 0xFF, 0, GL_KEEP, GL_KEEP, GL_KEEP);
   quad(t, 0.0f, 1.0f, 0.5f, GREEN);
   CHECK(pixel(t, t->a, 1, 1) == BLACK);
   CHECK(pixel(t, t->b, 1, 1) == BLUE);
   CHECK(pixel(t, t->b, SIDE - 1, 1) == GREEN);
   end(t);
}

/* What a draw was limited to doesn't limit the copy after it. */
static void test_blit(test_t *t)
{
   glr_rect_t all;

   all.x = 0;
   all.y = 0;
   all.w = SIDE;
   all.h = SIDE;
   begin(t);
   clear_to(t, t->b, BLACK, 1.0f, 0);
   clear_to(t, t->a, RED, 1.0f, 0);
   set_state(t);
   glr_set_scissor(&t->m, 0, 0, 2, 2);
   quad(t, -1.0f, 1.0f, 0.0f, GREEN);
   glr_blit_framebuffer(&t->m, t->a, &all, t->b, &all, GL_COLOR_BUFFER_BIT, false, "blit");
   glr_bind_target(&t->m, t->a, &keep, "after");
   set_state(t);
   quad(t, -1.0f, 1.0f, 0.0f, BLUE);
   CHECK(pixel(t, t->b, 1, 1) == GREEN);
   CHECK(pixel(t, t->b, SIDE - 1, SIDE - 1) == RED);
   CHECK(pixel(t, t->a, SIDE - 1, SIDE - 1) == BLUE);
   end(t);
}

/* Without a wait: whole pictures, never one from before the last that was given, and the last one in the end */
static void test_delayed(test_t *t)
{
   enum { FRAMES = 200 };
   int pixels[SIDE * SIDE];
   glr_rect_t all;
   int last = -1;
   int i, n;

   all.x = 0;
   all.y = 0;
   all.w = SIDE;
   all.h = SIDE;
   for (i = 0; i < FRAMES + 20; i++)
   {
      const int shown = MIN(i, FRAMES);

      begin(t);
      clear_to(t, t->a, BLACK | shown, 1.0f, 0);
      CHECK(glr_read_framebuffer(&t->m, t->a, GL_COLOR_BUFFER_BIT, &all, DATA_FORMAT_R8G8B8A8_UNORM, (u8 *)pixels, SIDE, DRAW_READBACK_OLD_DATA_OK, "delayed"));
      for (n = 1; n < SIDE * SIDE && pixels[n] == pixels[0]; n++);
      CHECK(n == SIDE * SIDE);
      n = pixels[0] & 0xFFFFFF;
      CHECK(n >= last && n <= shown);
      last = n;
      end(t);
   }
   CHECK(last == FRAMES);
}

/* Of what was there when it was asked for, whether it is waited for or there by itself */
static void test_reads(test_t *t)
{
   int pixels[8 * 8];
   u16 packed[8 * 8];
   int reads[DRAW_READS_MAX];
   glr_rect_t rect;
   bool interrupted = false;
   int i, n, read;

   rect.x = SIDE / 2 - 4;
   rect.y = 2;
   rect.w = 7;
   rect.h = 8;
   begin(t);
   clear_to(t, t->a, RED, 1.0f, 0);
   set_state(t);
   quad(t, 0.0f, 1.0f, 0.0f, GREEN);
   read = glr_start_read(&t->m, t->a, &rect, "read");
   CHECK(read && !glr_read_done(&t->m, read));
   clear_to(t, t->a, BLUE, 1.0f, 0);
   memset(pixels, 0x55, sizeof(pixels));
   CHECK(glr_finish_read(&t->m, read, DATA_FORMAT_R8G8B8A8_UNORM, (u8 *)pixels, 8, &interrupted) && interrupted);
   for (i = 0; i < 8 * 8; i++)
      CHECK(pixels[i] == (i % 8 < 4 ? RED : (i % 8 < 7 ? GREEN : 0x55555555)));
   CHECK(pixel(t, t->a, 1, 1) == BLUE);

   /* By itself */
   read = glr_start_read(&t->m, t->a, &rect, "read");
   end(t);
   for (i = 0; i < 1000 && !glr_read_done(&t->m, read); i++)
   {
      begin(t);
      end(t);
   }
   interrupted = false;
   CHECK(glr_read_done(&t->m, read) && glr_finish_read(&t->m, read, DATA_FORMAT_R5G6B5_UNORM_PACK16, (u8 *)packed, 7, &interrupted) && !interrupted);
   for (i = 0; i < 7 * 8; i++)
      CHECK(packed[i] == 0xF800);

   /* As many as there is room for, and again once they are given up */
   for (n = 0; n < 3; n++)
   {
      for (i = 0; i < 4; i++)
      {
         begin(t);
         CHECK(pixel(t, t->a, 1, 1) == BLUE);
         if (i == 3)
         {
            int k;

            for (k = 0; k < DRAW_READS_MAX; k++)
            {
               reads[k] = glr_start_read(&t->m, t->a, &rect, "read");
               CHECK(reads[k]);
            }
            CHECK(!glr_start_read(&t->m, t->a, &rect, "read"));
            for (k = 0; k < DRAW_READS_MAX; k++)
               glr_finish_read(&t->m, reads[k], DATA_FORMAT_R8G8B8A8_UNORM, NULL, 0, &interrupted);
         }
         end(t);
      }
      /* Once more, so that those that are there are noticed, and then returned */
      for (i = 0; i < 1000 && !glr_read_done(&t->m, reads[DRAW_READS_MAX - 1]); i++)
      {
         begin(t);
         end(t);
      }
      begin(t);
      CHECK(!glr_start_read(&t->m, t->a, &rect, "read"));
      end(t);
   }
}

/* A frame whose programs the driver still makes is left for a later call, and then is as it would have been. */
static void (*programiv)(GLuint program, GLenum what, GLint *value);
static int unfinished;
static void slow_programiv(GLuint program, GLenum what, GLint *value)
{
   if (what != 0x91B1)
      programiv(program, what, value);
   else
   {
      *value = !unfinished;
      unfinished -= unfinished > 0;
   }
}

static void test_slow_programs(test_t *t)
{
   glr_program_desc_t desc = t->program->desc;
   glr_program_t *first = t->program;
   GLint locations[2];
   int i;

   desc.locations = locations;
   begin(t);
   CHECK(pixel(t, t->a, 1, 1) == BLUE);
   unfinished = 5;
   t->program = glr_create_program(&t->m, &desc);
   clear_to(t, t->a, BLACK, 1.0f, 0);
   set_state(t);
   quad(t, -1.0f, 1.0f, 0.0f, GREEN);
   end(t);
   begin(t);
   CHECK(pixel(t, t->a, 1, 1) == GREEN);
   CHECK(t->m.framesHeld == 1 && unfinished == 0);
   glr_delete(&t->m, t->program);
   /* Not for ever */
   unfinished = 1000;
   t->program = glr_create_program(&t->m, &desc);
   set_state(t);
   end(t);
   begin(t);
   CHECK(pixel(t, t->a, 1, 1) == GREEN);
   CHECK(t->m.framesHeld == 2 && unfinished > 900);
   unfinished = 0;
   glr_delete(&t->m, t->program);
   t->program = first;
   end(t);
   for (i = 0; i < GLR_FRAMES; i++)
   {
      begin(t);
      end(t);
   }
}

/* What a frame leaves on */
static void test_dither(test_t *t)
{
   begin(t);
   clear_to(t, t->a, BLACK, 1.0f, 0);
   set_state(t);
   glr_set_raster(&t->m, true, GL_CCW, GL_BACK, true, true);
   glr_set_logic_op(&t->m, true, GL_COPY);
   quad(t, -1.0f, 1.0f, 0.0f, RED);
   end(t);
}

static void record(void *arg)
{
   test_t *t = (test_t *)arg;

   make_all(t);
   test_readbacks(t);
   test_sync(t);
   test_clear_masks(t);
   test_blit(t);
   test_delayed(t);
   test_reads(t);
   test_slow_programs(t);
   test_dither(t);
   delete_all(t);
   /* These are never run. */
   glr_create_texture(&t->m, GL_TEXTURE_2D, 4, 4, 1, 1);
   glr_delete(&t->m, t->m.inits[0].u.texture);
   glr_notify_exit(&t->m);
}

static bool make_context(void)
{
   static const EGLint config[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
   PFNEGLGETPLATFORMDISPLAYEXTPROC get = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
   EGLDisplay display = get ? get(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL) : EGL_NO_DISPLAY;
   EGLConfig found;
   EGLContext context;
   EGLint count = 0;

   if (display == EGL_NO_DISPLAY || !eglInitialize(display, NULL, NULL))
      return false;
   eglBindAPI(EGL_OPENGL_API);
   if (!eglChooseConfig(display, config, &found, 1, &count) || !count)
      return false;
   context = eglCreateContext(display, found, EGL_NO_CONTEXT, NULL);
   return context != EGL_NO_CONTEXT && eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context);
}

int main(void)
{
   static const GLenum off[] = { GL_DITHER, GL_CULL_FACE, GL_DEPTH_CLAMP, GL_COLOR_LOGIC_OP, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_BLEND };
   test_t *t = (test_t *)calloc(1, sizeof(*t));
   DeviceCaps caps;
   sthread_t *thread;
   int frames = 0;
   size_t i;

   if (!make_context())
   {
      printf("glrendertest: FAIL: no GL context\n");
      return 1;
   }
   GLResolveSymbols((rglgen_proc_address_t)eglGetProcAddress);
   CheckGLExtensions();
   programiv = glGetProgramiv;
   glGetProgramiv = slow_programiv;
   gl_extensions.KHR_parallel_shader_compile = true;
   memset(&caps, 0, sizeof(caps));
   glr_init(&t->m, &caps);
   glr_thread_start(&t->m);
   thread = sthread_create(record, t);
   while (glr_thread_frame(&t->m, true))
      frames += !glr_thread_held(&t->m);
   sthread_join(thread);
   for (i = 0; i < ARRAY_SIZE(off); i++)
      CHECK(!glIsEnabled(off[i]));
   CHECK(t->locations[0] >= 0 && t->locations[1] == -1);
   CHECK(t->m.runner.linked == 3 && t->m.runner.linkedInFrame == 2);
   glr_thread_end(&t->m);
   glr_free(&t->m);
   CHECK(glGetError() == GL_NO_ERROR);
   free(t);
   printf("glrendertest: %s, %d frames\n", failures ? "FAIL" : "ok", frames);
   return failures ? 1 : 0;
}
