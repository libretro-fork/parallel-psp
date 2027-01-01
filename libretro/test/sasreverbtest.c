/* SAS reverb across a savestate: a reverb loaded from another's state goes on exactly as that
 * one would, for every preset, and one that only had its preset set does not. */
#include <stdio.h>
#include <string.h>

#include "Common/Serialize/Serializer.h"
#include "Core/HW/SasAudio.h"
#include "Core/HW/SasReverb.h"
#include "testutil.h"

#define GRAIN 256  /* input samples a channel at 22 kHz, as SasInstance feeds it */

static int failures;

static void feed(sas_reverb_t *r, int grain, int16_t *out)
{
   int16_t in[GRAIN * 2];
   int i;

   /* A burst, then silence: what follows the burst is the reverb tail alone. */
   for (i = 0; i < GRAIN * 2; i++)
      in[i] = grain < 4 ? (int16_t)(((i * 7919 + grain * 104729) & 0x3FFF) - 0x2000) : 0;
   sas_reverb_process(r, out, in, GRAIN, 0x8000, 0x8000);
}

static void start(sas_reverb_t *r, int preset)
{
   sas_reverb_init(r);
   sas_reverb_set_preset(r, preset);
   sas_reverb_set_params(r, 40, 90);
}

static bool copy_by_state(sas_reverb_t *to, sas_reverb_t *from)
{
   PointerWrap p;
   size_t size;
   void *state;

   state_measure(&p);
   sas_reverb_do_state(&p, from);
   size = state_offset(&p);
   state = test_alloc(size);
   state_write(&p, state, size);
   sas_reverb_do_state(&p, from);
   state_read(&p, state, size);
   sas_reverb_do_state(&p, to);
   free(state);
   return !state_failed(&p);
}

static void test_preset(int preset)
{
   static sas_reverb_t a, b, fresh;
   static int16_t out_a[GRAIN * 4], out_b[GRAIN * 4], out_fresh[GRAIN * 4];
   bool fresh_differs = false;
   int g;

   start(&a, preset);
   start(&b, preset);
   start(&fresh, preset);
   for (g = 0; g < 6; g++)
      feed(&a, g, out_a);
   if (!copy_by_state(&b, &a))
   {
      printf("FAIL: preset %d: load refused\n", preset);
      failures++;
      return;
   }
   for (; g < 40; g++)
   {
      feed(&a, g, out_a);
      feed(&b, g, out_b);
      feed(&fresh, g, out_fresh);
      if (memcmp(out_a, out_b, sizeof(out_a)))
      {
         printf("FAIL: preset %d (%s): grain %d differs after a load\n", preset, sas_reverb_preset_name(preset), g);
         failures++;
         return;
      }
      if (memcmp(out_a, out_fresh, sizeof(out_a)))
         fresh_differs = true;
   }
   if (!fresh_differs)
   {
      printf("FAIL: preset %d (%s): the tail does not depend on the history\n", preset, sas_reverb_preset_name(preset));
      failures++;
   }
}

int main(void)
{
   static sas_reverb_t hall, room;
   int preset;

   for (preset = PSP_SAS_EFFECT_TYPE_ROOM; preset <= PSP_SAS_EFFECT_TYPE_MAX; preset++)
      test_preset(preset);

   /* A state from another preset does not fit. */
   start(&hall, PSP_SAS_EFFECT_TYPE_HALL);
   start(&room, PSP_SAS_EFFECT_TYPE_ROOM);
   if (copy_by_state(&room, &hall))
   {
      printf("FAIL: a hall state loaded into a room reverb\n");
      failures++;
   }
   if (failures)
      return 1;
   printf("sasreverbtest: every preset carries its tail across a load\n");
   return 0;
}
