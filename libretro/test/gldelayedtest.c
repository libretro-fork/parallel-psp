/* The mailboxes of the delayed readbacks in Common/GPU/OpenGL, without GL: the render thread fills and publishes
 * results, the recording thread takes the latest and hands its storage back. Results must arrive whole and in order, only
 * the latest is kept, and once warm nothing is allocated: the same few results and their pixels go round. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include <rthreads/rthreads.h>

#include "Common/GPU/OpenGL/GLRenderManager.h"

enum { PIXEL_BYTES = 4096, RESULTS = 200000 };

static int failures;

#define CHECK(x) do { if (!(x)) { printf("gldelayedtest:%d: %s\n", __LINE__, #x); failures++; } } while (0)

static void fill(glr_readback_t *d, int number)
{
   glr_readback_result_t *r = glr_readback_acquire(d, PIXEL_BYTES);

   r->rect.x = number;
   memset(r->pixels, number & 0xFF, PIXEL_BYTES);
   glr_readback_publish(d, r);
}

static void test_one_thread(void)
{
   glr_readback_t *d = glr_readback_create();
   glr_readback_result_t *r, *again;
   u8 *pixels;

   fill(d, 1);
   r = glr_readback_take(d);
   CHECK(r && r->rect.x == 1 && r->size == PIXEL_BYTES);
   CHECK(!glr_readback_take(d));

   /* The one that came back, storage and all, is filled next. */
   pixels = r->pixels;
   glr_readback_return(d, r);
   again = glr_readback_acquire(d, PIXEL_BYTES);
   CHECK(again == r && again->pixels == pixels);
   again->rect.x = 2;
   glr_readback_publish(d, again);

   /* Only the latest is kept, and the one never taken is filled next. */
   fill(d, 3);
   r = glr_readback_take(d);
   CHECK(r && r->rect.x == 3 && r->pixels[0] == 3);
   again = glr_readback_acquire(d, PIXEL_BYTES);
   CHECK(again->pixels == pixels);
   glr_readback_publish(d, again);
   glr_readback_return(d, r);
   glr_readback_return(d, glr_readback_take(d));

   /* A failure arrives as one without pixels. */
   d->gpuRect.x = 7;
   glr_readback_fail(d);
   r = glr_readback_take(d);
   CHECK(r && !r->size && r->rect.x == 7 && d->failed);
   glr_readback_return(d, r);
   /* One that is left in there is freed with the rest. */
   fill(d, 4);
   glr_readback_free(d);
}

typedef struct stress
{
   glr_readback_t *d;
   retro_atomic_int_t done;
} stress_t;

static void produce(void *arg)
{
   stress_t *s = (stress_t *)arg;
   int i;

   for (i = 1; i <= RESULTS; i++)
      fill(s->d, i);
   retro_atomic_store_release_int(&s->done, 1);
}

static void test_two_threads(void)
{
   const glr_readback_result_t *seen[8];
   stress_t s;
   sthread_t *thread;
   int last = 0, taken = 0, count = 0;

   s.d = glr_readback_create();
   retro_atomic_int_init(&s.done, 0);
   thread = sthread_create(produce, &s);
   for (;;)
   {
      const bool finished = retro_atomic_load_acquire_int(&s.done) != 0;
      glr_readback_result_t *r = glr_readback_take(s.d);
      int i;

      if (!r)
      {
         if (finished)
            break;
         continue;
      }
      CHECK(r->size == PIXEL_BYTES && r->rect.x > last);
      for (i = 0; i < PIXEL_BYTES && r->pixels[i] == (u8)r->rect.x; i++);
      CHECK(i == PIXEL_BYTES);
      last = r->rect.x;
      taken++;
      for (i = 0; i < count && seen[i] != r; i++);
      if (i == count && count < 8)
         seen[count++] = r;
      glr_readback_return(s.d, r);
   }
   sthread_join(thread);
   CHECK(last == RESULTS);
   /* One is filled, one published, one held, and one on its way back: never more. */
   CHECK(count <= 4);
   printf("gldelayedtest: %d of %d results taken, %d objects\n", taken, RESULTS, count);
   glr_readback_free(s.d);
}

int main(void)
{
   test_one_thread();
   test_two_threads();
   printf("gldelayedtest: %s\n", failures ? "FAIL" : "ok");
   return failures ? 1 : 0;
}
