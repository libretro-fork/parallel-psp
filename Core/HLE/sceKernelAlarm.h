#pragma once

#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/KernelObject.h"

#ifdef __cplusplus
extern "C" {
#endif

SceUID sceKernelSetAlarm(u32 micro, u32 handlerPtr, u32 commonPtr);
SceUID sceKernelSetSysClockAlarm(u32 microPtr, u32 handlerPtr, u32 commonPtr);
int sceKernelCancelAlarm(SceUID uid);
int sceKernelReferAlarmStatus(SceUID uid, u32 infoPtr);

void __KernelAlarmInit(void);
void __KernelAlarmDoState(PointerWrap *p);

#ifdef __cplusplus
}
#endif
