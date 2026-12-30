/* Copyright (c) 2012- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */


#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>

#include "ext/xbrz/xbrz.h"

#include "Common/LogC.h"
#include "Common/Math/simd.h"
#include "Common/Thread/Workers.h"
#include "Core/Config.h"
#include "GPU/Common/TextureScaler.h"

#define MIN_LINES_PER_THREAD 4

/* What the work on lines gets, not all of it each time */
typedef struct {
	const u32 *source;
	const u32 *mask;
	const float (*weights)[4];
	u32 *dest;    /* without gaps */
	u8 *out;
	size_t pitch; /* of out */
	int factor;
	int width;    /* of the source */
	int height;
} scale_job_t;

/* (a * weight + b * (255 - weight)) / 255 for each part */
static INLINE u32 mix_pixels(u32 a, u32 b, u32 weight)
{
	u32 even = (a & 0x00FF00FF) * weight + (b & 0x00FF00FF) * (255 - weight);
	u32 odd  = ((a >> 8) & 0x00FF00FF) * weight + ((b >> 8) & 0x00FF00FF) * (255 - weight);

	/* This is the same as the division for all there may be. */
	even    += 0x00010001 + ((even >> 8) & 0x00FF00FF);
	odd     += 0x00010001 + ((odd >> 8) & 0x00FF00FF);
	return ((even >> 8) & 0x00FF00FF) | (odd & 0xFF00FF00);
}

static INLINE u32 pixel_distance(u32 a, u32 b)
{
	return (u32)(abs((int)(a & 0xFF) - (int)(b & 0xFF)) + abs((int)((a >> 8) & 0xFF) - (int)((b >> 8) & 0xFF))
		+ abs((int)((a >> 16) & 0xFF) - (int)((b >> 16) & 0xFF)) + abs((int)(a >> 24) - (int)(b >> 24)));
}

/* Smoothes the gradients of sources with few colors (4444, 5650, DXT). */
static INLINE u32 deposterize_pixel(u32 before, u32 center, u32 after)
{
	u32 out = 0;
	int shift;

	if (before == after)
		return center;
	for (shift = 0; shift < 32; shift += 8)
	{
		const int b = (before >> shift) & 0xFF;
		const int c = (center >> shift) & 0xFF;
		const int a = (after >> shift) & 0xFF;

		if (a != b && ((b == c && abs(a - c) <= 8) || (a == c && abs(b - c) <= 8)))
			out |= (u32)((a + b) / 2) << shift;
		else
			out |= (u32)c << shift;
	}
	return out;
}

static void deposterize_h(void *arg, int begin, int end)
{
	const scale_job_t *job = (const scale_job_t *)arg;
	const int last         = job->width - 1;
	int x, y;

	for (y = begin; y < end; y++)
	{
		const u32 *src = job->source + y * job->width;
		u32 *dst       = job->dest + y * job->width;

		dst[0]    = src[0];
		for (x = 1; x < last; x++)
			dst[x] = deposterize_pixel(src[x - 1], src[x], src[x + 1]);
		dst[last] = src[last];
	}
}

static void deposterize_v(void *arg, int begin, int end)
{
	const scale_job_t *job = (const scale_job_t *)arg;
	const int width        = job->width;
	int x, y;

	for (y = begin; y < end; y++)
	{
		const u32 *src = job->source + y * width;
		u32 *dst       = job->dest + y * width;

		if (y == 0 || y == job->height - 1)
			memcpy(dst, src, width * sizeof(*dst));
		else
			for (x = 0; x < width; x++)
				dst[x] = deposterize_pixel(src[x - width], src[x], src[x + width]);
	}
}

/* How far a pixel is from those around it, with some for each that there isn't: that usually looks better. */
static void distance_mask(void *arg, int begin, int end)
{
	const scale_job_t *job = (const scale_job_t *)arg;
	const int width        = job->width;
	int x, y, row;

	for (y = begin; y < end; y++)
	{
		u32 *dst = job->dest + y * width;

		for (x = 0; x < width; x++)
			dst[x] = (x == 0 ? 400 : 0) + (x == width - 1 ? 400 : 0);
		for (row = y - 1; row <= y + 1; row++)
		{
			const u32 *center = job->source + y * width;
			const u32 *other  = job->source + row * width;

			if (row < 0 || row >= job->height)
			{
				for (x = 0; x < width; x++)
					dst[x] += 1200;
				continue;
			}
			for (x = 0; x < width; x++)
			{
				u32 distance = pixel_distance(other[x], center[x]);

				if (x > 0)
					distance += pixel_distance(other[x - 1], center[x]);
				else if (row != y)
					distance += 400;
				if (x < width - 1)
					distance += pixel_distance(other[x + 1], center[x]);
				else if (row != y)
					distance += 400;
				dst[x] += distance;
			}
		}
	}
}

/* The sum of 3x3, with those at the edges once more for what is past them */
static void splat(void *arg, int begin, int end)
{
	const scale_job_t *job = (const scale_job_t *)arg;
	const int width        = job->width;
	int x, y;

	for (y = begin; y < end; y++)
	{
		const u32 *center = job->source + y * width;
		const u32 *above  = y > 0 ? center - width : center;
		const u32 *below  = y < job->height - 1 ? center + width : center;
		u32 *dst          = job->dest + y * width;
		u32 here          = above[0] + center[0] + below[0];
		u32 before        = here;

		for (x = 0; x < width; x++)
		{
			const int next  = x < width - 1 ? x + 1 : x;
			const u32 after = above[next] + center[next] + below[next];

			dst[x]          = before + here + after;
			before          = here;
			here            = after;
		}
	}
}

/* By factor, how much of the pixel next to it a new one has, from the edge to the middle */
static const u8 bilinear_factors[6][3] = {
	{ 0, 0, 0 }, { 0, 0, 0 }, { 44, 0, 0 }, { 64, 0, 0 }, { 77, 26, 0 }, { 102, 51, 0 }
};

static FORCE_INLINE void bilinear_h_by(const scale_job_t *job, const int factor, int begin, int end)
{
	const u8 *factors = bilinear_factors[factor];
	const int width   = job->width;
	int i, x, y;

	for (y = begin; y < end; y++)
	{
		const u32 *src = job->source + y * width;
		u32 *dst       = job->dest + (size_t)y * width * factor;

		for (x = 0; x < width; x++, dst += factor)
		{
			const u32 left   = src[x > 0 ? x - 1 : x];
			const u32 center = src[x];
			const u32 right  = src[x < width - 1 ? x + 1 : x];

			for (i = 0; i < factor / 2; i++)
			{
				dst[i]              = mix_pixels(left, center, factors[i]);
				dst[factor - 1 - i] = mix_pixels(right, center, factors[i]);
			}
			if (factor & 1)
				dst[factor / 2] = center;
		}
	}
}

static void bilinear_h(void *arg, int begin, int end)
{
	const scale_job_t *job = (const scale_job_t *)arg;

	switch (job->factor)
	{
		case 2:
			bilinear_h_by(job, 2, begin, end);
			break;
		case 3:
			bilinear_h_by(job, 3, begin, end);
			break;
		case 4:
			bilinear_h_by(job, 4, begin, end);
			break;
		case 5:
			bilinear_h_by(job, 5, begin, end);
			break;
	}
}

static void bilinear_v(void *arg, int begin, int end)
{
	const scale_job_t *job = (const scale_job_t *)arg;
	const int factor       = job->factor;
	const int width        = job->width * factor;
	int i, x, y;

	for (y = begin; y < end; y++)
	{
		const u32 *center = job->source + (size_t)y * width;
		u32 *dst          = job->dest + (size_t)y * factor * width;

		for (i = 0; i < factor; i++, dst += width)
		{
			const bool up    = i < factor / 2;
			const u32 weight = bilinear_factors[factor][up ? i : factor - 1 - i];
			const u32 *other = up ? (y > 0 ? center - width : center) : (y < job->height - 1 ? center + width : center);

			if (weight == 0)
				memcpy(dst, center, width * sizeof(*dst));
			else
				for (x = 0; x < width; x++)
					dst[x] = mix_pixels(other[x], center[x], weight);
		}
	}
}

/* The dest it has to out, with as much of the source as the mask says, up to 8192, which was found by trying it with
 * all sorts of textures. */
static void mix_by_mask(void *arg, int begin, int end)
{
	const scale_job_t *job = (const scale_job_t *)arg;
	const int width        = job->width;
	int x, y;

	for (y = begin; y < end; y++)
	{
		const u32 *a    = job->dest + (size_t)y * width;
		const u32 *b    = job->source + (size_t)y * width;
		const u32 *mask = job->mask + (size_t)y * width;
		u32 *dst        = (u32 *)(job->out + y * job->pitch);

		for (x = 0; x < width; x++)
		{
			const u32 weight = ((mask[x] < 8192 ? mask[x] : 8192) * 255) / 8192;
			const u32 mixed  = mix_pixels(b[x], a[x], weight);

			/* xBRZ always does a better job with hard alpha. */
			dst[x]           = (b[x] >> 24) == 0 ? mixed & 0x00FFFFFF : mixed;
		}
	}
}

static void xbrz_lines(void *arg, int begin, int end)
{
	const scale_job_t *job = (const scale_job_t *)arg;
	const size_t width     = (size_t)job->width * job->factor;
	int y;

	/* This reads what it wrote. */
	xbrz_scale(job->factor, job->source, job->dest, job->width, job->height, begin, end);
	if (job->out)
		for (y = begin * job->factor; y < end * job->factor; y++)
			memcpy(job->out + y * job->pitch, job->dest + y * width, width * sizeof(u32));
}

/* The Mitchell-Netravali filters, for each place that a new pixel may have between two */
static void cubic_weights(float weights[5][4], int factor, float b, float c)
{
	const float w00     = b / 6.0f, w01 = -c - 0.5f * b, w02 = 2.0f * c + 0.5f * b, w03 = -c - b / 6.0f;
	const float w10     = 1.0f - b / 3.0f, w12 = c + 2.0f * b - 3.0f, w13 = -c - 1.5f * b + 2.0f;
	const float w20     = b / 6.0f, w21 = c + 0.5f * b, w22 = -2.0f * c - 2.5f * b + 3.0f, w23 = c + 1.5f * b - 2.0f;
	const float w32     = -c, w33 = c + b / 6.0f;
	const float inv_den = 1.0f / (float)(2 * factor);
	int i;

	for (i = 0; i < factor; i++)
	{
		const float t = (float)(2 * i + ((factor & 1) ^ 1)) * inv_den;

		weights[i][0] = ((w03 * t + w02) * t + w01) * t + w00;
		weights[i][1] = ((w13 * t + w12) * t) * t + w10;
		weights[i][2] = ((w23 * t + w22) * t + w21) * t + w20;
		weights[i][3] = ((w33 * t + w32) * t) * t;
	}
}

/* From the middle of a new pixel, the first of the four that it is made of, and which weights they have */
#define CUBIC_FIRST(x, factor) ((2 * (x) + 1 + (factor)) / (2 * (factor)) - 2)
#define CUBIC_PLACE(x, factor) (((2 * (x) + 1 + (factor)) % (2 * (factor))) >> 1)

static INLINE v4f cubic_sum(const v4f *p, int stride, const v4f *w)
{
	return v4f_add(v4f_mul(p[0], w[0]), v4f_add(v4f_mul(p[stride], w[1]),
		v4f_add(v4f_mul(p[2 * stride], w[2]), v4f_mul(p[3 * stride], w[3]))));
}

/* In blocks of 8x8, which take no more than 8x8 pixels */
static void cubic_lines(void *arg, int begin, int end)
{
	const scale_job_t *job = (const scale_job_t *)arg;
	const int factor       = job->factor;
	const int width        = job->width * factor;
	const v4f half         = v4f_splat(0.5f);
	v4f weights[5][4];
	int i, j, x, y;

	for (i = 0; i < factor; i++)
		for (j = 0; j < 4; j++)
			weights[i][j] = v4f_splat(job->weights[i][j]);

	for (y = begin * factor; y < end * factor; y += 8)
	{
		const int rows      = MIN(end * factor - y, 8);
		const int first_row = CUBIC_FIRST(y, factor);
		const int src_rows  = CUBIC_FIRST(y + rows - 1, factor) + 4 - first_row;

		for (x = 0; x < width; x += 8)
		{
			const int cols      = MIN(width - x, 8);
			const int first_col = CUBIC_FIRST(x, factor);
			const int src_cols  = CUBIC_FIRST(x + cols - 1, factor) + 4 - first_col;
			v4f mid[8][8];

			for (j = 0; j < src_rows; j++)
			{
				const int row  = MIN(MAX(first_row + j, 0), job->height - 1);
				const u32 *src = job->source + row * job->width;
				v4f in[8];

				for (i = 0; i < src_cols; i++)
					in[i]     = v4f_from_u8((const u8 *)&src[MIN(MAX(first_col + i, 0), job->width - 1)]);
				for (i = 0; i < cols; i++)
					mid[j][i] = cubic_sum(&in[CUBIC_FIRST(x + i, factor) - first_col], 1, weights[CUBIC_PLACE(x + i, factor)]);
			}
			for (j = 0; j < rows; j++)
			{
				const v4f *from = mid[CUBIC_FIRST(y + j, factor) - first_row];
				const v4f *w    = weights[CUBIC_PLACE(y + j, factor)];
				u8 *dst         = job->out + (y + j) * job->pitch + x * 4;

				for (i = 0; i < cols; i++)
					v4f_to_u8(dst + i * 4, v4f_add(cubic_sum(from + i, 8, w), half));
			}
		}
	}
}

static void scale_lines(range_work_t work, scale_job_t *job, const u32 *source, u32 *dest)
{
	job->source = source;
	job->dest   = dest;
	parallel_range(work, job, 0, job->height, MIN_LINES_PER_THREAD);
}

static void scale_cubic(scale_job_t *job, const u32 *source, u8 *out, size_t pitch, float b, float c)
{
	float weights[5][4];

	cubic_weights(weights, job->factor, b, c);
	job->weights = (const float (*)[4])weights;
	job->out     = out;
	job->pitch   = pitch;
	scale_lines(cubic_lines, job, source, NULL);
}

/* An xBRZ picture where there are edges, and a smooth one elsewhere */
static void scale_hybrid(scale_job_t *job, const u32 *source, u32 *scratch, u8 *out, size_t pitch, bool cubic)
{
	const size_t line   = (size_t)job->width * job->factor;
	const size_t scaled = line * job->height * job->factor;
	u32 *mask           = scratch;
	u32 *sharp          = mask + scaled;
	u32 *smooth         = sharp + scaled;
	u32 *lines          = smooth + scaled;  /* scaled one way */

	scale_lines(distance_mask, job, source, lines);
	scale_lines(splat, job, lines, sharp);
	scale_lines(bilinear_h, job, sharp, lines);
	scale_lines(bilinear_v, job, lines, mask);
	scale_lines(xbrz_lines, job, source, sharp);
	if (cubic)
		scale_cubic(job, source, (u8 *)smooth, line * sizeof(u32), 1.0f, 0.0f);
	else
	{
		scale_lines(bilinear_h, job, source, lines);
		scale_lines(bilinear_v, job, lines, smooth);
	}

	job->mask    = mask;
	job->out     = out;
	job->pitch   = pitch;
	job->width  *= job->factor;
	job->height *= job->factor;
	scale_lines(mix_by_mask, job, sharp, smooth);
}

static bool is_flat(const u32 *src, size_t pixels)
{
	size_t i;

	for (i = 1; i < pixels; i++)
		if (src[i] != src[0])
			return false;
	return true;
}

static bool reserve(texture_scaler_t *scaler, size_t pixels)
{
	u32 *scratch;

	if (pixels <= scaler->size)
		return true;
	if (!(scratch = (u32 *)malloc(pixels * sizeof(*scratch))))
		return false;
	free(scaler->scratch);
	scaler->scratch = scratch;
	scaler->size    = pixels;
	return true;
}

void texture_scaler_free(texture_scaler_t *scaler)
{
	free(scaler->scratch);
	scaler->scratch = NULL;
	scaler->size    = 0;
}

void texture_scaler_scale(texture_scaler_t *scaler, u8 *out, size_t pitch, const u32 *src, int width, int height, int factor)
{
	const size_t pixels = (size_t)width * height;
	const size_t scaled = pixels * factor * factor;
	int type            = g_Config.iTexScalingType;
	size_t need         = 0;
	scale_job_t job;

	/* Some games have many of these. */
	if (is_flat(src, pixels))
	{
		int x, y;

		for (y = 0; y < height * factor; y++, out += pitch)
			for (x = 0; x < width * factor; x++)
				((u32 *)out)[x] = src[0];
		return;
	}

	if (type == TEXTURE_SCALER_XBRZ)
		need = scaled;
	else if (type != TEXTURE_SCALER_BICUBIC)
		need = scaled * 3 + pixels * factor;
	if (g_Config.bTexDeposterize)
		need += pixels * 2;

	memset(&job, 0, sizeof(job));
	job.factor = factor;
	job.width  = width;
	job.height = height;

	if (!reserve(scaler, need))
	{
		ERROR_LOG(LOG_G3D, "No memory to scale a texture of %dx%d by %d", width, height, factor);
		type = TEXTURE_SCALER_BICUBIC;
	}
	else if (g_Config.bTexDeposterize)
	{
		u32 *smooth = scaler->scratch + need - pixels;
		u32 *lines  = smooth - pixels;

		scale_lines(deposterize_h, &job, src, lines);
		scale_lines(deposterize_v, &job, lines, smooth);
		scale_lines(deposterize_h, &job, smooth, lines);
		scale_lines(deposterize_v, &job, lines, smooth);
		src = smooth;
	}

	switch (type)
	{
		case TEXTURE_SCALER_XBRZ:
			job.out   = out;
			job.pitch = pitch;
			scale_lines(xbrz_lines, &job, src, scaler->scratch);
			break;
		case TEXTURE_SCALER_BICUBIC:
			/* (this is Catmull-Rom) */
			scale_cubic(&job, src, out, pitch, 0.0f, 0.5f);
			break;
		default:
			scale_hybrid(&job, src, scaler->scratch, out, pitch, type == TEXTURE_SCALER_HYBRID_BICUBIC);
			break;
	}
}
