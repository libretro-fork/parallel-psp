#include <encodings/deflate.h>

#include "Common/Data/Encoding/Inflate.h"

int64_t InflateWith(void *stream, int windowBits, const uint8_t *in, size_t inLen, uint8_t *out, size_t outLen, size_t *consumed) {
	size_t rd = 0, wr = 0;
	int status;
	rinflate_reset(stream, windowBits);
	rinflate_set_in(stream, in, inLen);
	rinflate_set_out(stream, out, outLen);
	/* One call runs until the stream ends or a buffer runs out. */
	status = rinflate_process(stream, &rd, &wr);
	if (consumed)
		*consumed = rd;
	return status == RDEFLATE_PROCESS_END ? (int64_t)wr : -1;
}

int64_t InflateBuffer(int windowBits, const uint8_t *in, size_t inLen, uint8_t *out, size_t outLen, size_t *consumed) {
	int64_t result;
	void *stream = rinflate_new(windowBits);
	if (!stream)
		return -1;
	result = InflateWith(stream, windowBits, in, inLen, out, outLen, consumed);
	rinflate_free(stream);
	return result;
}

uint32_t Adler32(uint32_t adler, const uint8_t *buf, size_t len) {
	/* 5552 is the most bytes that can be summed before the 32-bit sums overflow. */
	uint32_t a = adler & 0xFFFF, b = adler >> 16;
	while (len > 0) {
		size_t n = len < 5552 ? len : 5552;
		len -= n;
		while (n--) {
			a += *buf++;
			b += a;
		}
		a %= 65521;
		b %= 65521;
	}
	return (b << 16) | a;
}
