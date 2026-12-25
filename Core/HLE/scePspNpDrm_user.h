/* The licensee key of a game, and the files that are encrypted with it. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"

#ifdef __cplusplus
extern "C" {
#endif

void Register_sceNpDrm(void);
void __NpDrmInit(void);
void __NpDrmDoState(PointerWrap *p);

/* A module wrapped in an NPDRM "\0PSPEDAT" container has its PRX encrypted against a key built
 * from that container's header and, usually, the licensee key the game handed over through
 * sceNpDrmSetLicenseeKey - which is why this lives here rather than with the PRX decrypter.
 * Writes 16 bytes to key, to be passed to pspDecryptPRX() as the seed.
 *
 * header must point at the 0x90 readable bytes of the container header. Returns false if the
 * header asks for something we can't build, notably a licensee key the game never set.
 * See docs/pkg_notes.md for the layout and where this came from. */
bool NpDrmDeriveModuleKey(const u8 *header, u8 *key);

#ifdef __cplusplus
}
#endif
