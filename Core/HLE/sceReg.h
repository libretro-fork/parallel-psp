/* The PSP's registry: its settings, of which there is a dump that can be read. */

#pragma once

#include "Common/Serialize/SerializeC.h"

#ifdef __cplusplus
extern "C" {
#endif

void Register_sceReg(void);

void __RegInit(void);
void __RegShutdown(void);
void __RegDoState(PointerWrap *p);

#ifdef __cplusplus
}
#endif
