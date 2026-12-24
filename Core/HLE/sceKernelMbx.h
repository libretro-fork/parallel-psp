#pragma once

#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/KernelObject.h"

#ifdef __cplusplus
extern "C" {
#endif

SceUID sceKernelCreateMbx(const char *name, u32 attr, u32 optAddr);
int sceKernelDeleteMbx(SceUID id);
int sceKernelSendMbx(SceUID id, u32 addPacketAddr);
int sceKernelReceiveMbx(SceUID id, u32 packetAddrPtr, u32 timeoutPtr);
int sceKernelReceiveMbxCB(SceUID id, u32 packetAddrPtr, u32 timeoutPtr);
int sceKernelPollMbx(SceUID id, u32 packetAddrPtr);
int sceKernelCancelReceiveMbx(SceUID id, u32 numWaitingThreadsAddr);
int sceKernelReferMbxStatus(SceUID id, u32 infoAddr);

void __KernelMbxInit(void);
void __KernelMbxDoState(PointerWrap *p);

#ifdef __cplusplus
}
#endif
