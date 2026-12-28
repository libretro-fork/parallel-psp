#pragma once

#include <boolean.h>

#include "Common/Serialize/Serializer.h"

#ifdef __cplusplus
extern "C" {
#endif

void Register_sceFont(void);
void Register_sceLibFttt(void);

/* Whether flash0:/font holds the fonts this game's firmware would have had. Used two ways: the
 * HLE font loader asks so it knows whether to unpack them off the disc's updater first, and
 * HLECheckModuleAvailability asks because the real libfont.prx a disc ships reads its fonts from
 * there and has nothing to fall back on - so it can only replace our HLE when they're present. */
bool NandFontsComplete(void);

void __FontInit(void);
void __FontShutdown(void);
void __FontDoState(PointerWrap *p);

#ifdef __cplusplus
}
#endif
