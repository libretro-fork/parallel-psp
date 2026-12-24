/* System calls and helpers of modules that are still C++, for the C ones. The headers of those
 * modules include this. */

#pragma once

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* sceKernel, sceKernelModule */
void sceKernelExitGame(void);
u32 sceKernelLoadModule(const char *name, u32 flags, u32 optionAddr);
int sceKernelLoadModuleBufferUsbWlan(u32 size, u32 bufPtr, u32 flags, u32 lmoptionPtr);

/* sceCtrl */
int sceCtrlReadBufferPositive(u32 ctrlDataPtr, u32 nBufs);

/* sceUtility: one of PSP_SYSTEMPARAM_LANGUAGE_*. */
int GetPSPLanguage(void);

/* proAdhoc: the console's MAC address. */
void net_local_mac(u8 mac[6]);

#ifdef __cplusplus
}
#endif
