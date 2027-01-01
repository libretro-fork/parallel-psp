/* The Media Engine's busy time across a savestate: a job queued behind one still running when the
 * state was made waits for it after the load too, as it would have without one. */
#include <stdio.h>

#include "Common/Serialize/Serializer.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/sceVideocodec.h"
#include "Core/MIPS/MIPSC.h"
#include "testutil.h"

int main(void)
{
   PointerWrap p;
   int first, straight, loaded;
   size_t size;
   void *state;
   bool ok;

   coretiming_init();
   __VideocodecInit();

   /* A 5ms job, then 2ms on: 3ms of it left. */
   first = MEScheduleJob(5000);
   currentMIPS->downcount -= (int)US_TO_CYCLES(2000);
   state_measure(&p);
   __VideocodecDoState(&p);
   size = state_offset(&p);
   state = test_alloc(size);
   state_write(&p, state, size);
   __VideocodecDoState(&p);
   straight = MEScheduleJob(1000);

   /* The same moment again, from the state. */
   __VideocodecInit();
   state_read(&p, state, size);
   __VideocodecDoState(&p);
   loaded = state_failed(&p) ? -1 : MEScheduleJob(1000);
   free(state);

   printf("first job %dus; a 1ms job 2ms later waits %dus, and after a load %dus\n", first, straight, loaded);
   ok = first == 5000 && straight == 4000 && loaded == straight;
   printf("metimetest: %s\n", ok ? "ok" : "FAIL");
   return ok ? 0 : 1;
}
