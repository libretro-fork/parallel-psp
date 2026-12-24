#pragma once

#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/KernelObject.h"

#ifdef __cplusplus
extern "C" {
#endif

u32 sceKernelCreateVTimer(const char *name, u32 optParamAddr);
u32 sceKernelDeleteVTimer(SceUID uid);
u32 sceKernelStartVTimer(SceUID uid);
u32 sceKernelStopVTimer(SceUID uid);
u32 sceKernelSetVTimerHandler(SceUID uid, u32 scheduleAddr, u32 handlerFuncAddr, u32 commonAddr);
u32 sceKernelSetVTimerHandlerWide(SceUID uid, u64 schedule, u32 handlerFuncAddr, u32 commonAddr);
u32 sceKernelCancelVTimerHandler(SceUID uid);
u32 sceKernelReferVTimerStatus(SceUID uid, u32 statusAddr);
u32 sceKernelGetVTimerBase(SceUID uid, u32 baseClockAddr); /* SceKernelSysClock */
u64 sceKernelGetVTimerBaseWide(SceUID uid);
u32 sceKernelGetVTimerTime(SceUID uid, u32 timeClockAddr);
u64 sceKernelGetVTimerTimeWide(SceUID uid);
u32 sceKernelSetVTimerTime(SceUID uid, u32 timeClockAddr);
u64 sceKernelSetVTimerTimeWide(SceUID uid, u64 timeClock);
/* Not sure why this is exposed... */
void _sceKernelReturnFromTimerHandler(void);

void __KernelVTimerInit(void);
void __KernelVTimerDoState(PointerWrap *p);

#ifdef __cplusplus
}
#endif
