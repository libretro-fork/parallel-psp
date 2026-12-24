/* zlib-family decoding on libretro-common's rinflate.
 * windowBits follow zlib: -15 raw deflate, 15 zlib, 31 gzip, 47 zlib or gzip. */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Decodes one complete stream into out[0..outLen). Returns the bytes produced, or -1
 * if the stream is bad, truncated, or doesn't fit. *consumed, unless NULL, receives the
 * input used. */
int64_t InflateBuffer(int windowBits, const uint8_t *in, size_t inLen, uint8_t *out, size_t outLen, size_t *consumed);

/* The same through a stream from rinflate_new(), reset here; for callers that decode
 * many small streams and shouldn't allocate for each one. */
int64_t InflateWith(void *stream, int windowBits, const uint8_t *in, size_t inLen, uint8_t *out, size_t outLen, size_t *consumed);

/* RFC 1950 Adler-32, zlib's adler32() (start with 1). */
uint32_t Adler32(uint32_t adler, const uint8_t *buf, size_t len);

#ifdef __cplusplus
}
#endif
