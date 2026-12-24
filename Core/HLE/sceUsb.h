#pragma once

#include "Common/Serialize/SerializeC.h"

#ifdef __cplusplus
extern "C" {
#endif

void Register_sceUsb(void);

void __UsbInit(void);
void __UsbDoState(PointerWrap *p);

#ifdef __cplusplus
}
#endif
