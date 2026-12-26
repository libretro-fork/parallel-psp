#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <formats/image.h>
#include <formats/rpng.h>
#include <libretro.h>  /* RETRO_VFS_FILE_ACCESS_* */
#include <retro_endianness.h>
#include <streams/file_stream.h>
#include <streams/interface_stream.h>

#include "Common/Data/Format/PNGLoad.h"
#include "Common/LogC.h"

bool png_header_size(const png_header_t *header, int *width, int *height)
{
	if (header->magic != 0x474e5089 || header->ihdr_tag != 0x52444849)
		return false;
	*width  = (int)SWAP32(header->be_width);
	*height = (int)SWAP32(header->be_height);
	return *width > 0 && *height > 0 && *width <= PNG_MAX_SIZE && *height <= PNG_MAX_SIZE;
}

bool pngLoadPtr(const u8 *file, size_t size, int *width, int *height, u8 **pixels, int max_width, int max_height)
{
	png_header_t header;
	rpng_t *rpng;
	u32 *data  = NULL;
	unsigned w = 0;
	unsigned h = 0;
	int result = IMAGE_PROCESS_ERROR;
	int header_width, header_height;

	*pixels = NULL;
	if (size < sizeof(header))
		return false;
	/* Before anything is allocated, so that no file can ask for a huge one */
	memcpy(&header, file, sizeof(header));
	if (!png_header_size(&header, &header_width, &header_height) || header_width > max_width || header_height > max_height)
	{
		DEBUG_LOG(LOG_IO, "PNG rejected (max %dx%d)", max_width, max_height);
		return false;
	}

	rpng = rpng_alloc();
	if (!rpng)
		return false;
	/* It only reads through this pointer. */
	if (rpng_set_buf_ptr(rpng, (void *)file, size) && rpng_start(rpng))
	{
		while (rpng_iterate_image(rpng))
			;
		if (rpng_is_valid(rpng))
		{
			do
				result = rpng_process_image(rpng, (void **)&data, size, &w, &h, true);
			while (result == IMAGE_PROCESS_NEXT);
		}
	}
	rpng_free(rpng);

	if (result != IMAGE_PROCESS_END || !data || (int)w != header_width || (int)h != header_height)
	{
		free(data);
		ERROR_LOG(LOG_IO, "PNG decode failed");
		return false;
	}
	*width  = (int)w;
	*height = (int)h;
	*pixels = (u8 *)data;
	return true;
}

u8 *pngEncode(const void *pixels, int width, int height, int bytes_per_pixel, size_t *size)
{
	const size_t raw   = (size_t)width * height * bytes_per_pixel;
	/* More than the worst case: the encoder writes to a stream, which has all of it. */
	const size_t bound = raw + raw / 16 + (size_t)height * 8 + 4096;
	const u8 *from     = (const u8 *)pixels;
	u8 *file           = (u8 *)malloc(bound);
	u8 *bgr            = NULL;
	int64_t written    = 0;
	intfstream_t *stream;
	size_t i;

	*size = 0;
	/* It takes 24-bit pixels as BGR. */
	if (bytes_per_pixel == 3 && file)
	{
		bgr = (u8 *)malloc(raw ? raw : 1);
		for (i = 0; bgr && i < raw; i += 3)
		{
			bgr[i]     = from[i + 2];
			bgr[i + 1] = from[i + 1];
			bgr[i + 2] = from[i];
		}
		from = bgr;
	}
	stream = file && from ? intfstream_open_memory(file, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE, bound) : NULL;
	if (stream)
	{
		if (rpng_save_image_stream_fmt(from, stream, width, height, width * bytes_per_pixel, bytes_per_pixel == 3 ? RPNG_PIXFMT_BGR24 : RPNG_PIXFMT_RGBA32, NULL))
			written = intfstream_get_ptr(stream);
		intfstream_close(stream);
		free(stream);
	}
	free(bgr);
	if (written <= 0)
	{
		free(file);
		return NULL;
	}
	*size = (size_t)written;
	return file;
}

bool pngSave(const char *path, const void *pixels, int width, int height, int bytes_per_pixel)
{
	size_t size;
	u8 *file      = pngEncode(pixels, width, height, bytes_per_pixel, &size);
	const bool ok = file && filestream_write_file(path, file, (int64_t)size);

	free(file);
	if (!ok)
		ERROR_LOG(LOG_IO, "PNG encode failed: %s", path);
	return ok;
}
