#include <cstdlib>
#include <cstring>

#include <formats/rjpeg.h>
#include <formats/rjpeg_encode.h>

#include "Common/Data/Format/JPEG.h"

namespace {

// A decoder a thread: rjpeg keeps its memory from one picture to the next.
struct Decoder {
	rjpeg_t *jpeg = nullptr;
	~Decoder() {
		if (jpeg)
			rjpeg_free(jpeg);
	}
};

struct DecodeTarget {
	uint8_t *rgb = nullptr;
	unsigned width = 0;
	unsigned height = 0;
};

bool DecodeSize(void *user, unsigned width, unsigned height) {
	DecodeTarget *target = (DecodeTarget *)user;
	if (width == 0 || height == 0)
		return false;
	target->rgb = (uint8_t *)malloc((size_t)width * height * 3);
	target->width = width;
	target->height = height;
	return target->rgb != nullptr;
}

// rjpeg's row of RGBA into the picture's row of RGB.
void DecodeRow(void *user, unsigned y, const uint8_t *px) {
	DecodeTarget *target = (DecodeTarget *)user;
	uint8_t *dest = target->rgb + (size_t)y * target->width * 3;
	for (unsigned x = 0; x < target->width; x++) {
		dest[0] = px[0];
		dest[1] = px[1];
		dest[2] = px[2];
		dest += 3;
		px += 4;
	}
}

struct EncodeSource {
	const uint8_t *rgb;
	int width;
	int height;
};

// JFIF's YCbCr of a pixel, in 16.16.
inline int ToY(const uint8_t *p) {
	return (19595 * p[0] + 38470 * p[1] + 7471 * p[2] + 32768) >> 16;
}

inline int Clamp255(int v) {
	return v < 0 ? 0 : (v > 255 ? 255 : v);
}

// The block rjpeg asks for, made from the RGB picture where it lies: Y at the picture's
// size, Cb and Cr as the mean of each two by two pixels.
void EncodeBlock(void *user, unsigned c, unsigned bx, unsigned by, uint8_t *px) {
	const EncodeSource *src = (const EncodeSource *)user;
	const int w = src->width, h = src->height;
	if (c == 0) {
		for (int j = 0; j < 8; j++) {
			int y = (int)by + j;
			if (y >= h)
				y = h - 1;
			const uint8_t *row = src->rgb + (size_t)y * w * 3;
			for (int i = 0; i < 8; i++) {
				int x = (int)bx + i;
				if (x >= w)
					x = w - 1;
				px[j * 8 + i] = (uint8_t)ToY(row + x * 3);
			}
		}
		return;
	}
	const int cw = (w + 1) / 2, ch = (h + 1) / 2;
	for (int j = 0; j < 8; j++) {
		int cy = (int)by + j;
		if (cy >= ch)
			cy = ch - 1;
		const int y0 = cy * 2;
		const int y1 = y0 + 1 < h ? y0 + 1 : y0;
		const uint8_t *row0 = src->rgb + (size_t)y0 * w * 3;
		const uint8_t *row1 = src->rgb + (size_t)y1 * w * 3;
		for (int i = 0; i < 8; i++) {
			int cx = (int)bx + i;
			if (cx >= cw)
				cx = cw - 1;
			const int x0 = cx * 2;
			const int x1 = x0 + 1 < w ? x0 + 1 : x0;
			const uint8_t *a = row0 + x0 * 3, *b = row0 + x1 * 3, *d = row1 + x0 * 3, *e = row1 + x1 * 3;
			const int r = a[0] + b[0] + d[0] + e[0];
			const int g = a[1] + b[1] + d[1] + e[1];
			const int bl = a[2] + b[2] + d[2] + e[2];
			// (the sums of four: two more bits to shift out)
			if (c == 1)
				px[j * 8 + i] = (uint8_t)Clamp255(((-11059 * r - 21709 * g + 32768 * bl + 131072) >> 18) + 128);
			else
				px[j * 8 + i] = (uint8_t)Clamp255(((32768 * r - 27439 * g - 5329 * bl + 131072) >> 18) + 128);
		}
	}
}

}  // namespace

uint8_t *JpegDecodeRGB(const uint8_t *data, size_t size, int *width, int *height) {
	static thread_local Decoder decoder;
	if (!decoder.jpeg)
		decoder.jpeg = rjpeg_alloc();
	if (!decoder.jpeg || !data || size == 0)
		return nullptr;
	DecodeTarget target;
	rjpeg_rows rows{};
	rows.size = &DecodeSize;
	rows.done = &DecodeRow;
	rows.user = &target;
	unsigned w = 0, h = 0;
	if (!rjpeg_decode_rows(decoder.jpeg, data, size, true, &rows, &w, &h)) {
		free(target.rgb);
		return nullptr;
	}
	*width = (int)target.width;
	*height = (int)target.height;
	return target.rgb;
}

size_t JpegEncodeBound(int width, int height) {
	if (width <= 0 || height <= 0)
		return 0;
	return rjpeg_encode_bound((unsigned)width, (unsigned)height);
}

size_t JpegEncodeRGB(uint8_t *dest, size_t capacity, const uint8_t *rgb, int width, int height, int quality) {
	if (!dest || !rgb || width <= 0 || height <= 0)
		return 0;
	rjpeg_encoder_t encoder;
	rjpeg_encoder_init(&encoder, (unsigned)(quality < 1 ? 1 : (quality > 100 ? 100 : quality)));
	EncodeSource picture{ rgb, width, height };
	rjpeg_encode_source source{};
	source.block = &EncodeBlock;
	source.user = &picture;
	source.sampling = RJPEG_ENCODE_420;
	return rjpeg_encode_blocks(&encoder, dest, capacity, (unsigned)width, (unsigned)height, &source);
}
