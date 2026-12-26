/* The core's own files, which are in the frontend's system directory or in the core, for C. */

#pragma once

#include <stddef.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* All of it, with a zero after it. NULL if there is no such file. */
u8 *asset_read(const char *name, size_t *size);
void asset_free(u8 *data);

#ifdef __cplusplus
}
#endif
