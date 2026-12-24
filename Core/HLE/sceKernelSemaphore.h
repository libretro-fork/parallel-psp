#pragma once

#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/KernelObject.h"

#ifdef __cplusplus
extern "C" {
#endif

int sceKernelCancelSema(SceUID id, int newCount, u32 numWaitThreadsPtr);
int sceKernelCreateSema(const char *name, u32 attr, int initVal, int maxVal, u32 optionPtr);
int sceKernelDeleteSema(SceUID id);
int sceKernelPollSema(SceUID id, int wantedCount);
int sceKernelReferSemaStatus(SceUID id, u32 infoPtr);
int sceKernelSignalSema(SceUID id, int signal);
int sceKernelWaitSema(SceUID semaid, int signal, u32 timeoutPtr);
int sceKernelWaitSemaCB(SceUID semaid, int signal, u32 timeoutPtr);

void __KernelSemaInit(void);
void __KernelSemaDoState(PointerWrap *p);

#ifdef __cplusplus
}
#endif
