#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <formats/rjpeg.h>
#include <formats/rjpeg_encode.h>

#include "Common/Data/Format/JPEG.h"

struct jpeg_decode_target
{
	uint8_t *rgb;
	unsigned width;
	unsigned height;
};

static bool jpeg_decode_size(void *user, unsigned width, unsigned height)
{
	struct jpeg_decode_target *target = (struct jpeg_decode_target *)user;
	if (width == 0 || height == 0)
		return false;
	target->rgb    = (uint8_t *)malloc((size_t)width * height * 3);
	target->width  = width;
	target->height = height;
	return target->rgb != NULL;
}

/* rjpeg's row of RGBA into the picture's row of RGB. */
static void jpeg_decode_row(void *user, unsigned y, const uint8_t *px)
{
	struct jpeg_decode_target *target = (struct jpeg_decode_target *)user;
	uint8_t *dest = target->rgb + (size_t)y * target->width * 3;
	unsigned x;
	for (x = 0; x < target->width; x++)
	{
		dest[0] = px[0];
		dest[1] = px[1];
		dest[2] = px[2];
		dest   += 3;
		px     += 4;
	}
}

struct jpeg_encode_picture
{
	const uint8_t *rgb;
	int width;
	int height;
};

/* JFIF's Y of a pixel, in 16.16. */
#define JPEG_Y(p) ((19595 * (p)[0] + 38470 * (p)[1] + 7471 * (p)[2] + 32768) >> 16)
#define JPEG_CLAMP255(v) ((v) < 0 ? 0 : ((v) > 255 ? 255 : (v)))

/* The block rjpeg asks for, made from the RGB picture where it lies: Y at the picture's
 * size, Cb and Cr as the mean of each two by two pixels. */
static void jpeg_encode_block(void *user, unsigned c, unsigned bx, unsigned by, uint8_t *px)
{
	const struct jpeg_encode_picture *src = (const struct jpeg_encode_picture *)user;
	const int w = src->width, h = src->height;
	const int cw = (w + 1) / 2, ch = (h + 1) / 2;
	int i, j;
	if (c == 0)
	{
		for (j = 0; j < 8; j++)
		{
			const uint8_t *row;
			int y = (int)by + j;
			if (y >= h)
				y = h - 1;
			row = src->rgb + (size_t)y * w * 3;
			for (i = 0; i < 8; i++)
			{
				int x = (int)bx + i;
				if (x >= w)
					x = w - 1;
				px[j * 8 + i] = (uint8_t)JPEG_Y(row + x * 3);
			}
		}
		return;
	}
	for (j = 0; j < 8; j++)
	{
		const uint8_t *row0, *row1;
		int y0, y1;
		int cy = (int)by + j;
		if (cy >= ch)
			cy = ch - 1;
		y0   = cy * 2;
		y1   = y0 + 1 < h ? y0 + 1 : y0;
		row0 = src->rgb + (size_t)y0 * w * 3;
		row1 = src->rgb + (size_t)y1 * w * 3;
		for (i = 0; i < 8; i++)
		{
			const uint8_t *a, *b, *d, *e;
			int x0, x1, r, g, bl, v;
			int cx = (int)bx + i;
			if (cx >= cw)
				cx = cw - 1;
			x0 = cx * 2;
			x1 = x0 + 1 < w ? x0 + 1 : x0;
			a  = row0 + x0 * 3;
			b  = row0 + x1 * 3;
			d  = row1 + x0 * 3;
			e  = row1 + x1 * 3;
			r  = a[0] + b[0] + d[0] + e[0];
			g  = a[1] + b[1] + d[1] + e[1];
			bl = a[2] + b[2] + d[2] + e[2];
			/* (the sums of four: two more bits to shift out) */
			if (c == 1)
				v = ((-11059 * r - 21709 * g + 32768 * bl + 131072) >> 18) + 128;
			else
				v = ((32768 * r - 27439 * g - 5329 * bl + 131072) >> 18) + 128;
			px[j * 8 + i] = (uint8_t)JPEG_CLAMP255(v);
		}
	}
}

uint8_t *JpegDecodeRGB(const uint8_t *data, size_t size, int *width, int *height)
{
	struct jpeg_decode_target target;
	struct rjpeg_rows rows;
	unsigned w = 0, h = 0;
	rjpeg_t *jpeg;
	bool decoded;
	if (!data || size == 0)
		return NULL;
	if (!(jpeg = rjpeg_alloc()))
		return NULL;
	memset(&target, 0, sizeof(target));
	memset(&rows, 0, sizeof(rows));
	rows.size = jpeg_decode_size;
	rows.done = jpeg_decode_row;
	rows.user = &target;
	decoded   = rjpeg_decode_rows(jpeg, data, size, true, &rows, &w, &h);
	rjpeg_free(jpeg);
	if (!decoded)
	{
		free(target.rgb);
		return NULL;
	}
	*width  = (int)target.width;
	*height = (int)target.height;
	return target.rgb;
}

size_t JpegEncodeBound(int width, int height)
{
	if (width <= 0 || height <= 0)
		return 0;
	return rjpeg_encode_bound((unsigned)width, (unsigned)height);
}

size_t JpegEncodeRGB(uint8_t *dest, size_t capacity, const uint8_t *rgb, int width, int height, int quality)
{
	rjpeg_encoder_t encoder;
	struct jpeg_encode_picture picture;
	struct rjpeg_encode_source source;
	if (!dest || !rgb || width <= 0 || height <= 0)
		return 0;
	rjpeg_encoder_init(&encoder, (unsigned)(quality < 1 ? 1 : (quality > 100 ? 100 : quality)));
	picture.rgb    = rgb;
	picture.width  = width;
	picture.height = height;
	memset(&source, 0, sizeof(source));
	source.block    = jpeg_encode_block;
	source.user     = &picture;
	source.sampling = RJPEG_ENCODE_420;
	return rjpeg_encode_blocks(&encoder, dest, capacity, (unsigned)width, (unsigned)height, &source);
}
