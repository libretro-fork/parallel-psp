/* Whether text from a game, a pack or a disc can be part of a path of the host. It needn't end
 * with a NUL. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A part of it is "..", so that it could lead out of the directory it is for. */
bool path_has_parent(const char *path, size_t len);
/* It isn't a name: there is a '/' or '\\' in it, or it is "." or "..". */
bool path_has_separator(const char *path, size_t len);
/* It can be the name of one file or directory. Also not if it is empty, or has control characters,
 * a ':' (drive letters, NTFS streams) or one of the trailing dots and spaces that Win32 strips,
 * which would turn "..." into "..". */
bool path_is_safe_name(const char *name, size_t len);

#ifdef __cplusplus
}
#endif
