/* Positioned reads of one file from any number of threads, without a lock: a read takes a
 * handle of the file that is free, or opens one more. One reader has one handle, and reading
 * on from where it was doesn't seek, which keeps what the stream buffers. */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct positional_file positional_file_t;

/* NULL if it can't be opened. */
positional_file_t *positional_file_open(const char *path);
/* Not with a read in progress. */
void positional_file_close(positional_file_t *file);

int64_t positional_file_size(const positional_file_t *file);
/* The bytes read, 0 at the end or on error. */
size_t positional_file_read(positional_file_t *file, uint64_t offset, void *dst, size_t len);

#ifdef __cplusplus
}
#endif
