/* Calls into the game that a system call has made before it returns, and what is done after each. */

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"

/* What an action knows of its call. */
#define MIPS_ACTION_DATA 6
#define MIPS_ACTION_NONE -1

/* What the system call will return. */
typedef struct
{
	u32 v0;
	u32 v1;
} mips_result_t;

/* The function's own result is in currentMIPS. */
typedef struct
{
	void (*run)(const u32 *data, mips_result_t *result);
	void (*do_state)(PointerWrap *p, u32 *data);
} mips_action_type_t;

#ifdef __cplusplus
extern "C" {
#endif

/* The number of the type, which states have. NULL only takes one. */
int mips_action_register(const mips_action_type_t *type);
/* The same for a number out of a state. */
void mips_action_restore(int id, const mips_action_type_t *type);
void mips_action_clear(void);

/* Has func called with up to 8 arguments once the system call ends, and then does the action, or
 * MIPS_ACTION_NONE. data is MIPS_ACTION_DATA long, and copied. */
void hleEnqueueCall(u32 func, int argc, const u32 *argv, int action, const u32 *data);
/* Starts what was enqueued. */
void hle_calls_flush(void);
void hle_calls_do_state(PointerWrap *p);
void hle_calls_shutdown(void);
/* The system call behind each of the functions. */
void HLEReturnFromMipsCall(void);

#ifdef __cplusplus
}
#endif
