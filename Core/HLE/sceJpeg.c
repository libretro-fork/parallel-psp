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

#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceJpeg.h"
#include <stdlib.h>

#include "Common/Data/Format/JPEG.h"
#include "Core/HLE/ErrorCodes.h"
#include "GPU/GPUC.h"

/* A pixel of a decoded picture, as 0xRRGGBB. */
static INLINE u32 RGBAt(const u8 *rgb, int at) {
	rgb += at * 3;
	return ((u32)rgb[0] << 16) | ((u32)rgb[1] << 8) | rgb[2];
}

static int mjpegInited = 0;
static int mjpegWidth = 0;
static int mjpegHeight = 0;

void __JpegInit(void) {
	mjpegInited = 0;
	mjpegWidth = 0;
	mjpegHeight = 0;
}

void __JpegDoState(PointerWrap *p) {
	const int s = state_section(p, "sceJpeg", 1, 2);
	if (!s)
		return;

	STATE_DO(p, mjpegWidth);
	STATE_DO(p, mjpegHeight);
	if (s >= 2) {
		STATE_DO(p, mjpegInited);
	} else {
		mjpegInited = -1;
	}

	state_section_end(p, "sceJpeg");
}

static int getWidthHeight(int width, int height) {
	return (width << 16) | height;
}

/* TODO: sceJpegCsc and sceJpegMJpegCsc use different factors. */
static u32 convertYCbCrToABGR(int y, int cb, int cr) {
	int r;
	int g;
	int b;
	/* see http://en.wikipedia.org/wiki/Yuv#Y.27UV444_to_RGB888_conversion for more information. */
	cb = cb - 128;
	cr = cr - 128;
	r = y + cr + (cr >> 2) + (cr >> 3) + (cr >> 5);
	g = y - ((cb >> 2) + (cb >> 4) + (cb >> 5)) - ((cr >> 1) + (cr >> 3) + (cr >> 4) + (cr >> 5));
	b = y + cb + (cb >> 1) + (cb >> 2) + (cb >> 6);

	/* clamp rgb value. */
	if (r > 0xFF)
		r = 0xFF;
	else if(r < 0)
		r = 0;
	if (g > 0xFF)
		g = 0xFF;
	else if (g < 0)
		g = 0;
	if (b > 0xFF)
		b = 0xFF;
	else if (b < 0)
		b = 0;
	return (b << 16) | (g << 8) | (r << 0);
}

static int JpegCsc(u32 imageAddr, u32 yCbCrAddr, int widthHeight, int bufferWidth, uint32_t chroma, int *usec) {
	int height;
	int width;
	uint8_t widthShift;
	uint8_t heightShift;
	int sizeY;
	int sizeCb;
	uint64_t destSize;
	u32 *imageBuffer;
	const u8 *Y;
	const u8 *Cb;
	const u8 *Cr;
	if ((chroma & 0x000FFFFF) != 0x00020202 && (chroma & 0x000FFFFF) != 0x00020201 && (chroma & 0x000FFFFF) != 0x00020101)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_COLORSPACE, "invalid colorspace");
	if (bufferWidth < 0)
		bufferWidth = 0;

	height = widthHeight & 0xFFFF;
	width = (widthHeight >> 16) & 0xFFFF;
	if (height == 0)
		height = 1;

	widthShift = ((chroma >> 8) & 0x03) - 1;
	heightShift = (chroma & 0x03) - 1;
	sizeY = width * height;
	sizeCb = sizeY >> (widthShift + heightShift);

	destSize = ((uint64_t)bufferWidth * (height - 1) + width) * 4;
	if (destSize > 0x3FFFFFFF || !IsValidRange(imageAddr, (uint32_t)destSize))
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_VALUE, "invalid dest address or size");
	if (sizeY > 0x3FFFFFFF || !IsValidRange(yCbCrAddr, sizeY + sizeCb + sizeCb))
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_VALUE, "invalid src address or size");

	imageBuffer = (u32 *)GetPointerWriteUnchecked(imageAddr);
	Y = (const u8 *)GetPointerUnchecked(yCbCrAddr);
	Cb = Y + sizeY;
	Cr = Cb + sizeCb;

	/* Very approximate estimate based on tests on a PSP.  Usually under. */
	*usec += 60 + 6 * height + width / 2 + width / 4;

	if ((widthHeight & 0x00010001) == 0 && height > 1) {
		int y;
		for (y = 0; y < height; y += 2) {
			int x;
			for (x = 0; x < width; x += 2) {
				u8 y0 = Y[width * y + x];
				u8 y1 = Y[width * y + x + 1];
				u8 y2 = Y[width * (y + 1) + x];
				u8 y3 = Y[width * (y + 1) + x + 1];
				u8 cb = Cb[(width >> widthShift) * (y >> heightShift) + (x >> widthShift)];
				u8 cr = Cr[(width >> widthShift) * (y >> heightShift) + (x >> widthShift)];

				imageBuffer[bufferWidth * y + x] = convertYCbCrToABGR(y0, cb, cr);
				imageBuffer[bufferWidth * y + x + 1] = convertYCbCrToABGR(y1, cb, cr);
				imageBuffer[bufferWidth * (y + 1) + x] = convertYCbCrToABGR(y2, cb, cr);
				imageBuffer[bufferWidth * (y + 1) + x + 1] = convertYCbCrToABGR(y3, cb, cr);
			}
		}
	} else {
		int y;
		for (y = 0; y < height; ++y) {
			int x;
			for (x = 0; x < width; ++x) {
				u8 yy = Y[width * y + x];
				u8 cb = Cb[(width >> widthShift) * (y >> heightShift) + (x >> widthShift)];
				u8 cr = Cr[(width >> widthShift) * (y >> heightShift) + (x >> widthShift)];

				imageBuffer[bufferWidth * y + x] = convertYCbCrToABGR(yy, cb, cr);
			}
		}
	}

	if ((widthHeight & 0xFFFF) == 0)
		return hleLogDebug(LOG_ME, -1);
	return hleLogDebug(LOG_ME, 0);
}

static int JpegMJpegCsc(u32 imageAddr, u32 yCbCrAddr, int widthHeight, int bufferWidth, int *usec) {
	int height = widthHeight & 0xFFFF;
	int width = (widthHeight >> 16) & 0xFFFF;
	int sizeY;
	int sizeCb;
	uint32_t destSize;
	u32 *imageBuffer;
	const u8 *Y;
	const u8 *Cb;
	const u8 *Cr;
	if (bufferWidth < 0)
		bufferWidth = bufferWidth > -901 ? 901 + bufferWidth : 0;
	if (height == 0)
		height = 1;

	sizeY = width * height;
	sizeCb = sizeY >> 2;

	if (width > 720 || height > 480)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_SIZE, "invalid size, max 720x480");
	if (bufferWidth > 1024)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_SIZE, "invalid stride, max 1024");
	destSize = (bufferWidth * (height - 1) + width) * 4;
	if (!IsValidRange(imageAddr, destSize))
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_INVALID_POINTER, "invalid dest address or size");

	imageBuffer = (u32 *)GetPointerWriteUnchecked(imageAddr);
	Y = (const u8 *)GetPointerUnchecked(yCbCrAddr);
	Cb = Y + sizeY;
	Cr = Cb + sizeCb;

	/* Very approximate estimate based on tests on a PSP.  Usually under.
	 * The PSP behaves strangely for heights below 16, not rescheduling and writing fewer bytes. */
	if (height >= 16) {
		*usec += 9 * height;
	}

	if (!IsValidRange(yCbCrAddr, sizeY + sizeCb + sizeCb)) {
		int y;
		/* Seems to write based on zeros?  Maybe reuses some other value? */
		for (y = 0; y < height; ++y) {
			int x;
			for (x = 0; x < width; ++x) {
				imageBuffer[bufferWidth * y + x] = convertYCbCrToABGR(0, 0, 0);
			}
		}
	} else if ((widthHeight & 0x00010001) == 0 && height > 1) {
		int y;
		for (y = 0; y < height; y += 2) {
			int x;
			for (x = 0; x < width; x += 2) {
				u8 y0 = Y[width * y + x];
				u8 y1 = Y[width * y + x + 1];
				u8 y2 = Y[width * (y + 1) + x];
				u8 y3 = Y[width * (y + 1) + x + 1];
				u8 cb = Cb[(width >> 1) * (y >> 1) + (x >> 1)];
				u8 cr = Cr[(width >> 1) * (y >> 1) + (x >> 1)];

				imageBuffer[bufferWidth * y + x] = convertYCbCrToABGR(y0, cb, cr);
				imageBuffer[bufferWidth * y + x + 1] = convertYCbCrToABGR(y1, cb, cr);
				imageBuffer[bufferWidth * (y + 1) + x] = convertYCbCrToABGR(y2, cb, cr);
				imageBuffer[bufferWidth * (y + 1) + x + 1] = convertYCbCrToABGR(y3, cb, cr);
			}
		}
	} else {
		int y;
		for (y = 0; y < height; ++y) {
			int x;
			for (x = 0; x < width; ++x) {
				u8 yy = Y[width * y + x];
				u8 cb = Cb[(width >> 1) * (y >> 1) + (x >> 1)];
				u8 cr = Cr[(width >> 1) * (y >> 1) + (x >> 1)];

				imageBuffer[bufferWidth * y + x] = convertYCbCrToABGR(yy, cb, cr);
			}
		}
	}

	return hleLogDebug(LOG_ME, 0);
}

static int sceJpegMJpegCsc(u32 imageAddr, u32 yCbCrAddr, int widthHeight, int bufferWidth) {
	int usec;
	int result;
	int width;
	int height;
	if (mjpegInited == 0)
		return hleLogError(LOG_ME, 0x80000001, "not yet inited");

	usec = 0;
	result = JpegMJpegCsc(imageAddr, yCbCrAddr, widthHeight, bufferWidth, &usec);

	width = (widthHeight >> 16) & 0xFFF;
	height = widthHeight & 0xFFF;
	if (result >= 0)
		gpu_wrote_pixels(imageAddr, width * height * 4, width, GE_CMODE_32BIT_ABGR8888);

	if (usec != 0)
		return hleDelayResult(result, "jpeg csc", usec);
	return result;
}

static u32 convertARGBtoABGR(u32 argb) {
	return ((argb & 0xFF00FF00)) | ((argb & 0x000000FF) << 16) | ((argb & 0x00FF0000) >> 16);
}

static int DecodeJpeg(u32 jpegAddr, int jpegSize, u32 imageAddr, int *usec) {
	const u8 *buf;
	int width;
	int height;
	unsigned char *jpegBuf;
	const u8 *imageBuffer;
	u32 *abgr;
	int y;
	if (!IsValidRange(jpegAddr, jpegSize))
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_NO_SOI, "invalid jpeg address");
	if (jpegSize == 0)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_DATA, "invalid jpeg data");

	buf = GetPointerUnchecked(jpegAddr);
	if (jpegSize < 2 || buf[0] != 0xFF || buf[1] != 0xD8)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_NO_SOI, "no SOI found, invalid data");

	/* (as RGB whatever the file holds: a grey one too) */
	width = 0;
	height = 0;
	jpegBuf = JpegDecodeRGB(buf, jpegSize, &width, &height);

	if (jpegBuf == NULL) {
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_DATA, "unable to decompress jpeg");
	}

	*usec += (width * height) / 14;

	if (!IsValidRange(imageAddr, mjpegWidth * mjpegHeight * 4)) {
		free(jpegBuf);
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_INVALID_POINTER, "invalid output address");
	}
	/* Note: even if you Delete, the size is still allowed. */
	if (width > mjpegWidth || height > mjpegHeight) {
		free(jpegBuf);
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_SIZE, "invalid output address");
	}
	if (mjpegInited == 0) {
		/* If you finish after setting the size, then call this - you get an interesting error. */
		free(jpegBuf);
		return hleLogError(LOG_ME, 0x80000001, "mjpeg not inited");
	}

	*usec += (width * height) / 110;

	imageBuffer = jpegBuf;
	abgr = (u32 *)GetPointerWriteUnchecked(imageAddr);
	for (y = 0; y < height; ++y) {
		int x;
		for (x = 0; x < width; x++) {
			abgr[x] = convertARGBtoABGR(RGBAt(imageBuffer, x));
		}
		imageBuffer += width * 3;
		abgr += mjpegWidth;
	}

	free(jpegBuf);
	return hleLogDebug(LOG_ME, getWidthHeight(width, height));
}

static int sceJpegDecodeMJpeg(u32 jpegAddr, int jpegSize, u32 imageAddr, int dhtMode) {
	int usec;
	int result;
	if ((jpegAddr | jpegSize | (jpegAddr + jpegSize)) & 0x80000000)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_PRIV_REQUIRED, "invalid jpeg address");
	if (imageAddr & 0x80000000)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_PRIV_REQUIRED, "invalid output address");

	usec = 300;
	result = DecodeJpeg(jpegAddr, jpegSize, imageAddr, &usec);
	return hleDelayResult(result, "jpeg decode", usec);
}

static int sceJpegDecodeMJpegSuccessively(u32 jpegAddr, int jpegSize, u32 imageAddr, int dhtMode) {
	int usec;
	int result;
	if ((jpegAddr | jpegSize | (jpegAddr + jpegSize)) & 0x80000000)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_PRIV_REQUIRED, "invalid jpeg address");
	if (imageAddr & 0x80000000)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_PRIV_REQUIRED, "invalid output address");

	usec = 300;
	result = DecodeJpeg(jpegAddr, jpegSize, imageAddr, &usec);
	return hleDelayResult(result, "jpeg decode", usec);
}

static int sceJpegCsc(u32 imageAddr, u32 yCbCrAddr, int widthHeight, int bufferWidth, int colourInfo) {
	int usec = 0;
	int result = JpegCsc(imageAddr, yCbCrAddr, widthHeight, bufferWidth, colourInfo, &usec);
	if (usec != 0)
		return hleDelayResult(result, "jpeg csc", usec);
	return result;
}

static int getYCbCrBufferSize(int w, int h) {
	/* Return necessary buffer size for conversion: 12 bits per pixel */
	return ((w * h) >> 1) * 3;
}

static int JpegGetOutputInfo(u32 jpegAddr, int jpegSize, u32 colourInfoAddr) {
	const u8 *buf;
	int width;
	int height;
	unsigned char *jpegBuf;
	if (!IsValidRange(jpegAddr, jpegSize))
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_NO_SOI, "invalid jpeg address");
	if (jpegSize == 0)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_DATA, "invalid jpeg data");

	buf = GetPointerUnchecked(jpegAddr);
	if (jpegSize < 2 || buf[0] != 0xFF || buf[1] != 0xD8)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_NO_SOI, "no SOI found, invalid data");

	/* (as RGB whatever the file holds: a grey one too) */
	width = 0;
	height = 0;
	jpegBuf = JpegDecodeRGB(buf, jpegSize, &width, &height);

	if (jpegBuf == NULL) {
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_DATA, "unable to decompress jpeg");
	}

	free(jpegBuf);

	/* Buffer to store info about the color space in use.
	 * - Bits 24 to 32 (Always empty): 0x00
	 * - Bits 16 to 24 (Color mode): 0x00 (Unknown), 0x01 (Greyscale) or 0x02 (YCbCr)
	 * - Bits 8 to 16 (Vertical chroma subsampling value): 0x00, 0x01 or 0x02
	 * - Bits 0 to 8 (Horizontal chroma subsampling value): 0x00, 0x01 or 0x02 */
	if (IsValid4AlignedAddress(colourInfoAddr)) {
		/* Note: can't actually seem to get any other subsampling values or color modes to work on a PSP. */
		WriteUnchecked_U32(0x00020202, colourInfoAddr);
	}

	return hleLogDebug(LOG_ME, getYCbCrBufferSize(width, height));
}

static int sceJpegGetOutputInfo(u32 jpegAddr, int jpegSize, u32 colourInfoAddr, int dhtMode) {
	int result;
	if ((jpegAddr | jpegSize | (jpegAddr + jpegSize)) & 0x80000000)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_PRIV_REQUIRED, "invalid jpeg address");

	result = JpegGetOutputInfo(jpegAddr, jpegSize, colourInfoAddr);
	/* Time taken varies a bit, this is the low end.  Depends on data.
	 * Note that errors delay as well. */
	return hleDelayResult(result, "jpeg get output info", 250);
}

static u32 convertRGBToYCbCr(u32 rgb) {
	/* see http://en.wikipedia.org/wiki/Yuv#Y.27UV444_to_RGB888_conversion for more information. */
	u8  r = (rgb >> 16) & 0xFF;
	u8  g = (rgb >>  8) & 0xFF;
	u8  b = (rgb >>  0) & 0xFF;
	int  y = 0.299f * r + 0.587f * g + 0.114f * b + 0;
	int cb = -0.169f * r - 0.331f * g + 0.499f * b + 128.0f;
	int cr = 0.499f * r - 0.418f * g - 0.0813f * b + 128.0f;

	/* clamp yCbCr values */
	if (y > 0xFF)
		y = 0xFF;
	else if (y < 0)
		y = 0;
	if (cb > 0xFF)
		cb = 0xFF;
	else if (cb < 0)
		cb = 0;
	if (cr > 0xFF)
		cr = 0xFF;
	else if (cr < 0)
		cr = 0;
	/* TODO: No real need to pack here, we immediately unpack in the caller. */
	return (y << 16) | (cb << 8) | cr;
}

static int JpegConvertRGBToYCbCr(const void *data, u8 *output, int width, int height) {
	const u8 *imageBuffer = (const u8 *)data;
	int sizeY = width * height;
	int sizeCb = sizeY >> 2;
	u8 *Y = output;
	u8 *Cb = Y + sizeY;
	u8 *Cr = Cb + sizeCb;

	if ((width & 1) == 0 && (height & 1) == 0) {
		int y;
		for (y = 0; y < height; y += 2) {
			int x;
			for (x = 0; x < width; x += 2) {
				u32 rgb0 = RGBAt(imageBuffer, width * y + x);
				u32 rgb1 = RGBAt(imageBuffer, width * y + x + 1);
				u32 rgb2 = RGBAt(imageBuffer, width * (y + 1) + x);
				u32 rgb3 = RGBAt(imageBuffer, width * (y + 1) + x + 1);

				u32 yCbCr0 = convertRGBToYCbCr(rgb0);
				u32 yCbCr1 = convertRGBToYCbCr(rgb1);
				u32 yCbCr2 = convertRGBToYCbCr(rgb2);
				u32 yCbCr3 = convertRGBToYCbCr(rgb3);

				Y[width * y + x] = (yCbCr0 >> 16) & 0xFF;
				Y[width * y + x + 1] = (yCbCr1 >> 16) & 0xFF;
				Y[width * (y + 1) + x] = (yCbCr2 >> 16) & 0xFF;
				Y[width * (y + 1) + x + 1] = (yCbCr3 >> 16) & 0xFF;
				Cb[(width >> 1) * (y >> 1) + (x >> 1)] = (yCbCr0 >> 8) & 0xFF;
				Cr[(width >> 1) * (y >> 1) + (x >> 1)] = yCbCr0 & 0xFF;
			}
		}
	} else {
		int y;
		for (y = 0; y < height; ++y) {
			int x;
			for (x = 0; x < width; ++x) {
				u32 rgb = RGBAt(imageBuffer, width * y + x);
				u32 yCbCr = convertRGBToYCbCr(rgb);
				Y[width * y + x] = (yCbCr >> 16) & 0xFF;
				if ((y & 1) == 0 && (x & 1) == 0) {
					/* Ideally, would average, but I suppose these just came from a JPEG, so they ought to match. */
					Cb[(width >> 1) * (y >> 1) + (x >> 1)] = (yCbCr >> 8) & 0xFF;
					Cr[(width >> 1) * (y >> 1) + (x >> 1)] = yCbCr & 0xFF;
				}
			}
		}
	}
	return getWidthHeight(width, height);
}

static int JpegDecodeMJpegYCbCr(u32 jpegAddr, int jpegSize, u32 yCbCrAddr, int yCbCrSize, int *usec) {
	const u8 *buf;
	int width;
	int height;
	unsigned char *jpegBuf;
	if (!IsValidRange(jpegAddr, jpegSize))
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_NO_SOI, "invalid jpeg address");
	if (jpegSize == 0)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_DATA, "invalid jpeg data");

	buf = GetPointerUnchecked(jpegAddr);
	if (jpegSize < 2 || buf[0] != 0xFF || buf[1] != 0xD8)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_NO_SOI, "no SOI found, invalid data");

	/* (as RGB whatever the file holds: a grey one too) */
	width = 0;
	height = 0;
	jpegBuf = JpegDecodeRGB(buf, jpegSize, &width, &height);

	if (jpegBuf == NULL) {
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_DATA, "unable to decompress jpeg");
	}

	if (yCbCrSize < getYCbCrBufferSize(width, height)) {
		free(jpegBuf);
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_OUT_OF_MEMORY, "buffer not large enough");
	}

	if (IsValidRange(yCbCrAddr, getYCbCrBufferSize(width, height))) {
		JpegConvertRGBToYCbCr(jpegBuf, GetPointerWriteUnchecked(yCbCrAddr), width, height);
	} else {
		/* There's some weird behavior on the PSP where it writes data around the last passed address. */
		WARN_LOG(LOG_ME, "JpegDecodeMJpegYCbCr: Invalid output address (%08x / %08x) for %dx%d", yCbCrAddr, yCbCrSize, width, height);
	}

	free(jpegBuf);

	/* Rough estimate based on observed timing. */
	*usec += (width * height) / 14;
	return hleLogDebug(LOG_ME, getWidthHeight(width, height));
}

static int sceJpegDecodeMJpegYCbCr(u32 jpegAddr, int jpegSize, u32 yCbCrAddr, int yCbCrSize, int dhtMode) {
	int usec;
	int result;
	if ((jpegAddr | jpegSize | (jpegAddr + jpegSize)) & 0x80000000)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_PRIV_REQUIRED, "invalid jpeg address");
	if ((yCbCrAddr | yCbCrSize | (yCbCrAddr + yCbCrSize)) & 0x80000000)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_PRIV_REQUIRED, "invalid output address");
	if (!IsValidRange(jpegAddr, jpegSize))
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_VALUE, "invalid jpeg address");

	usec = 300;
	result = JpegDecodeMJpegYCbCr(jpegAddr, jpegSize, yCbCrAddr, yCbCrSize, &usec);
	return hleDelayResult(result, "jpeg decode", usec);
}

static int sceJpegDecodeMJpegYCbCrSuccessively(u32 jpegAddr, int jpegSize, u32 yCbCrAddr, int yCbCrSize, int dhtMode) {
	int usec;
	int result;
	if ((jpegAddr | jpegSize | (jpegAddr + jpegSize)) & 0x80000000)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_PRIV_REQUIRED, "invalid jpeg address");
	if ((yCbCrAddr | yCbCrSize | (yCbCrAddr + yCbCrSize)) & 0x80000000)
		return hleLogError(LOG_ME, SCE_KERNEL_ERROR_PRIV_REQUIRED, "invalid output address");

	/* Do as same way as sceJpegDecodeMJpegYCbCr() but with smaller block size */
	usec = 300;
	result = JpegDecodeMJpegYCbCr(jpegAddr, jpegSize, yCbCrAddr, yCbCrSize, &usec);
	return hleDelayResult(result, "jpeg decode", usec);
}

static int sceJpeg_9B36444C(void) {
	ERROR_LOG(LOG_ME, "UNIMPL sceJpeg_9B36444C()");
	return 0;
}

static int sceJpegCreateMJpeg(int width, int height) {
	if (mjpegInited == 0)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_STATE, "not yet inited");
	if (mjpegInited == 2)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_STATE, "already created");
	if (width > 1024)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_SIZE, "width outside bounds");

	mjpegInited = 2;
	mjpegWidth = width;
	mjpegHeight = height;

	return hleLogInfo(LOG_ME, 0);
}

static int sceJpegDeleteMJpeg(void) {
	if (mjpegInited == 0)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_STATE, "not yet inited");
	if (mjpegInited == 1)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_STATE, "not yet created");

	mjpegInited = 1;
	return hleLogInfo(LOG_ME, 0);
}

static int sceJpegInitMJpeg(void) {
	if (mjpegInited == 1 || mjpegInited == 2)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_ALREADY_INIT, "already inited");

	/* If it was -1, it's from an old save state, avoid double init error but assume inited. */
	if (mjpegInited == 0)
		mjpegInited = 1;
	return hleDelayResult(hleLogDebug(LOG_ME, 0), "mjpeg init", 130);
}

static int sceJpegFinishMJpeg(void) {
	if (mjpegInited == 0)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_STATE, "already inited");
	if (mjpegInited == 2)
		return hleLogError(LOG_ME, SCE_JPEG_ERROR_INVALID_STATE, "mjpeg not deleted");

	/* Even from an old save state, if we see this we leave compat mode. */
	mjpegInited = 0;
	return hleDelayResult(hleLogDebug(LOG_ME, 0), "mjpeg finish", 120);
}

static int sceJpegMJpegCscWithColorOption(void) {
	ERROR_LOG(LOG_ME, "UNIMPL sceJpegMJpegCscWithColorOption()");
	return 0;
}

static int sceJpegDecompressAllImage(void) {
	ERROR_LOG(LOG_ME, "UNIMPL sceJpegDecompressAllImage()");
	return 0;
}

void JpegNotifyLoadStatus(int state) {
	if (state == -1) {
		/* Reset our state on unload. */
		__JpegInit();
	}
}

HLE_WRAP0(HLE_RET, sceJpegDecompressAllImage)
HLE_WRAP4(HLE_RET, sceJpegMJpegCsc, N, N, N, N)
HLE_WRAP4(HLE_RET, sceJpegDecodeMJpeg, N, N, N, N)
HLE_WRAP5(HLE_RET, sceJpegDecodeMJpegYCbCrSuccessively, N, N, N, N, N)
HLE_WRAP0(HLE_RET, sceJpegDeleteMJpeg)
HLE_WRAP4(HLE_RET, sceJpegDecodeMJpegSuccessively, N, N, N, N)
HLE_WRAP5(HLE_RET, sceJpegCsc, N, N, N, N, N)
HLE_WRAP0(HLE_RET, sceJpegFinishMJpeg)
HLE_WRAP4(HLE_RET, sceJpegGetOutputInfo, N, N, N, N)
HLE_WRAP5(HLE_RET, sceJpegDecodeMJpegYCbCr, N, N, N, N, N)
HLE_WRAP0(HLE_RET, sceJpeg_9B36444C)
HLE_WRAP2(HLE_RET, sceJpegCreateMJpeg, N, N)
HLE_WRAP0(HLE_RET, sceJpegInitMJpeg)
HLE_WRAP0(HLE_RET, sceJpegMJpegCscWithColorOption)

static const HLEFunction sceJpeg[] = {
	{0x0425B986, &Wrap_sceJpegDecompressAllImage, "sceJpegDecompressAllImage", 'i', ""},
	{0x04B5AE02, &Wrap_sceJpegMJpegCsc, "sceJpegMJpegCsc", 'i', "xxxi"},
	{0x04B93CEF, &Wrap_sceJpegDecodeMJpeg, "sceJpegDecodeMJpeg", 'x', "xixi"},
	{0x227662D7, &Wrap_sceJpegDecodeMJpegYCbCrSuccessively, "sceJpegDecodeMJpegYCbCrSuccessively", 'x', "xixii"},
	{0x48B602B7, &Wrap_sceJpegDeleteMJpeg, "sceJpegDeleteMJpeg", 'i', ""},
	{0x64B6F978, &Wrap_sceJpegDecodeMJpegSuccessively, "sceJpegDecodeMJpegSuccessively", 'x', "xixi"},
	{0x67F0ED84, &Wrap_sceJpegCsc, "sceJpegCsc", 'i', "xxxix"},
	{0x7D2F3D7F, &Wrap_sceJpegFinishMJpeg, "sceJpegFinishMJpeg", 'i', ""},
	{0x8F2BB012, &Wrap_sceJpegGetOutputInfo, "sceJpegGetOutputInfo", 'x', "xipi"},
	{0x91EED83C, &Wrap_sceJpegDecodeMJpegYCbCr, "sceJpegDecodeMJpegYCbCr", 'x', "xixii"},
	{0x9B36444C, &Wrap_sceJpeg_9B36444C, "sceJpeg_9B36444C", 'i', ""},
	{0x9D47469C, &Wrap_sceJpegCreateMJpeg, "sceJpegCreateMJpeg", 'i', "ii"},
	{0xAC9E70E6, &Wrap_sceJpegInitMJpeg, "sceJpegInitMJpeg", 'i', ""},
	{0xA06A75C4, &Wrap_sceJpegMJpegCscWithColorOption, "sceJpegMJpegCscWithColorOption", 'i', ""},
};

void Register_sceJpeg(void) {
	RegisterHLEModule("sceJpeg", ARRAY_SIZE(sceJpeg), sceJpeg);
}
