/* The core's own files, which are in the frontend's system directory. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Where they are, NULL for nowhere */
void asset_set_directory(const char *path);
/* Of one of them. False if it doesn't fit. */
bool asset_path(const char *name, char *path, size_t size);

/* All of it, with a zero after it. NULL if there is no such file. name can be the whole path of another. */
u8 *asset_read(const char *name, size_t *size);
void asset_free(u8 *data);

#ifdef __cplusplus
}
#endif
