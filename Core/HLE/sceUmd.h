#pragma once

#include "Common/Serialize/SerializeC.h"

#ifdef __cplusplus
extern "C" {
#endif

void Register_sceUmdUser(void);

void __UmdInit(void);
void __UmdDoState(PointerWrap *p);

#ifdef __cplusplus
}
#endif
