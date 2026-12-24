/* Decodes a raw Snappy block, as display list dumps before version 5 have. */

#ifndef SNAPPY_DECODE_H
#define SNAPPY_DECODE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bytes written to out, or 0 where the block is damaged or doesn't fit. */
size_t snappy_decode(uint8_t *out, size_t out_size,
      const uint8_t *in, size_t in_size);

#ifdef __cplusplus
}
#endif

#endif
