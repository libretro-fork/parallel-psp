/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */
#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <encodings/rzstd.h>
#include <encodings/xxh3.h>
#include <retro_miscellaneous.h>

#include "Common/Data/Collections/Pool.h"
#include "Common/Data/Color/RGBAUtil.h"
#include "Common/Data/Encoding/Utf8Char.h"
#include "Common/Data/Format/PNGLoad.h"
#include "Common/Data/Format/ZIMLoad.h"
#include "Common/File/VFS/Asset.h"
#include "Common/LogC.h"
#include "Core/ConfigC.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HDRemaster.h"
#include "Core/HLE/KernelC.h"
#include "Core/MemMapC.h"
#include "Core/Util/PPGeDraw.h"
#include "GPU/ge_constants.h"
#include "GPU/GPUC.h"

/* The atlas: ppge_atlas.zim has the picture, and ppge_atlas.meta what is where in it. That is
 * atlas_header_t, then the images, then for each font atlas_font_t, its ranges and its characters.
 * The arrays are compressed, with the size of that in front. */

#define ATLAS_MAGIC 0x414C5441  /* "ATLA" */

typedef struct
{
	int magic;
	int version;
	int num_fonts;
	int num_images;
} atlas_header_t;

typedef struct
{
	float u1, v1, u2, v2;
	int w, h;
	char name[32];
} atlas_image_t;

typedef struct
{
	float padding;
	float height;
	float ascend;
	float distslope;
	int num_ranges;
	int num_chars;
	char name[32];
} atlas_font_t;

typedef struct
{
	int start;
	int end;
	int result_index;
} atlas_range_t;

typedef struct
{
	float sx, sy, ex, ey;      /* texture coordinates */
	float ox, oy;              /* from the origin */
	float wx;                  /* how far the origin moves */
	unsigned short pw, ph;     /* in pixels */
} atlas_char_t;

static struct
{
	void *memory;              /* what the pointers point into, NULL without an atlas */
	const atlas_image_t *images;
	const atlas_range_t *ranges;
	const atlas_char_t *chars;
	int num_images;
	atlas_font_t font;         /* the first one, which is all that is used */
	u8 *pixels;                /* 4 bits each */
	int width;
	int height;
} atlas;

u32 g_ppgeAtlasFakeSize;

/* What the GE reads */
typedef struct
{
	u16 u, v;
	u32 color;
	float x, y, z;
} ppge_vertex_t;

typedef struct
{
	float u, v;
	u32 color;
	float x, y, z;
} ppge_remaster_vertex_t;

/* PspGeListArgs, in guest memory */
typedef struct
{
	u32 size;
	u32 context;
	u32 num_stacks;
	u32 stack_addr;
} ppge_list_args_t;

/* Enough for a frame. What is more isn't drawn. */
#define LIST_SIZE    0x10000
#define DATA_SIZE    0x10000
#define CONTEXT_SIZE (512 * 4)
#define PALETTE_SIZE 32

static u32 list_args_ptr;
static u32 context_ptr;
static u32 palette_ptr;

static u32 list_ptr;
static u32 list_write_ptr;
static u32 data_ptr;
static u32 data_write_ptr;

static u32 vertex_start;
static u32 vertex_count;

/* The text that is about to be drawn. No more of it fits a frame. */
#define MAX_GLYPHS (DATA_SIZE / (2 * sizeof(ppge_vertex_t)))

typedef struct
{
	float x;
	float y;
	const atlas_char_t *c;
} ppge_glyph_t;

typedef struct
{
	float max_width;
	float line_height;
	float scale;
	int num_lines;
} ppge_metrics_t;

static ppge_glyph_t glyphs[MAX_GLYPHS];
static size_t num_glyphs;
static ppge_metrics_t metrics;

/* What a state of an older version has as pictures of text, only to be freed. */
static u32 *state_images;
static int num_state_images;

static ppge_image_t *loaded_images;

static void decimate_images(int age);

/* Only 0xFFFFFF of data is used. Room is kept for the end of the list. */
static void write_command(u8 cmd, u32 data)
{
	if (list_write_ptr + 4 > list_ptr + LIST_SIZE - (cmd == GE_CMD_FINISH || cmd == GE_CMD_END ? 0 : 8))
		return;
	WriteUnchecked_U32(((u32)cmd << 24) | (data & 0xFFFFFF), list_write_ptr);
	list_write_ptr += 4;
}

static void begin_vertices(void)
{
	vertex_count = 0;
	vertex_start = data_write_ptr;
}

static void write_vertex(float x, float y, float u, float v, u32 color)
{
	if (g_RemasterMode)
	{
		ppge_remaster_vertex_t vertex;

		vertex.u     = u;
		vertex.v     = v;
		vertex.color = color;
		vertex.x     = x;
		vertex.y     = y;
		vertex.z     = 0.0f;
		MemcpyToGuestUnchecked(data_write_ptr, &vertex, sizeof(vertex));
		data_write_ptr += sizeof(vertex);
	}
	else
	{
		ppge_vertex_t vertex;

		vertex.u     = (u16)u;
		vertex.v     = (u16)v;
		vertex.color = color;
		vertex.x     = x;
		vertex.y     = y;
		vertex.z     = 0.0f;
		MemcpyToGuestUnchecked(data_write_ptr, &vertex, sizeof(vertex));
		data_write_ptr += sizeof(vertex);
	}
	vertex_count++;
}

/* u and v are in pixels. */
static void write_rectangle(float x1, float y1, float x2, float y2, float u1, float v1, float u2, float v2, u32 color)
{
	if (data_write_ptr + 2 * sizeof(ppge_remaster_vertex_t) > data_ptr + DATA_SIZE)
		return;
	write_vertex(x1, y1, u1, v1, color);
	write_vertex(x2, y2, u2, v2, color);
}

static void draw_rectangles(void)
{
	if (vertex_count != 0)
	{
		write_command(GE_CMD_BASE, (vertex_start >> 8) & 0xFF0000);
		write_command(GE_CMD_VADDR, vertex_start);
		write_command(GE_CMD_PRIM, (GE_PRIM_RECTANGLES << 16) | vertex_count);
	}
	vertex_start = 0;
}

static void free_state_images(void)
{
	int i;

	for (i = 0; i < num_state_images; i++)
		block_free(&kernelMemory, state_images[i]);
	free(state_images);
	state_images     = NULL;
	num_state_images = 0;
}

static u32 allocate(u32 size, bool from_top, const char *name)
{
	u32 ptr = block_alloc(&kernelMemory, &size, from_top, name);

	if (ptr == (u32)-1)
	{
		/* Images can be loaded again. */
		free_state_images();
		decimate_images(4);
		ptr = block_alloc(&kernelMemory, &size, from_top, name);
	}
	return ptr == (u32)-1 ? 0 : ptr;
}

static ppge_list_args_t *list_args(void)
{
	return GUEST_PTR(ppge_list_args_t, list_args_ptr);
}

static void setup_list_args(void)
{
	ppge_list_args_t *args = list_args();

	if (args)
		return;
	list_args_ptr = allocate(sizeof(ppge_list_args_t), false, "PPGe List Args");
	args          = list_args();
	if (args)
	{
		args->size = 8;
		if (context_ptr == 0)
			context_ptr = allocate(CONTEXT_SIZE, false, "PPGe Saved Context");
		args->context = context_ptr;
	}
}

static u32 read_u32(const u8 *data)
{
	u32 value;

	memcpy(&value, data, sizeof(value));
	return value;
}

/* Reads one of the arrays, and moves on to what follows it. */
static bool read_array(const u8 *data, size_t size, size_t *offset, bool compressed, void *out, size_t out_size)
{
	size_t written = 0;
	size_t length  = out_size;

	if (compressed)
	{
		if (size - *offset < 4)
			return false;
		length   = read_u32(data + *offset);
		*offset += 4;
	}
	if (length > size - *offset)
		return false;
	data    += *offset;
	*offset += length;
	if (!compressed)
	{
		memcpy(out, data, out_size);
		return true;
	}
	return rzstd_decode((u8 *)out, out_size, data, length, &written) == RZSTD_PROCESS_END && written == out_size;
}

static bool read_atlas(const u8 *data, size_t size)
{
	atlas_header_t header;
	atlas_font_t font;
	size_t images_size, ranges_size, chars_size, font_at;
	size_t offset = sizeof(header);
	bool compressed;
	u8 *memory;

	if (size < sizeof(header))
		return false;
	memcpy(&header, data, sizeof(header));
	if (header.magic != ATLAS_MAGIC || header.num_images < 0 || header.num_images > 0x1000 || header.num_fonts < 1)
		return false;
	compressed  = header.version >= 1;
	images_size = header.num_images * sizeof(atlas_image_t);

	/* The font comes first here, for one allocation. */
	font_at = offset + images_size;
	if (compressed)
	{
		if (size - offset < 4)
			return false;
		font_at = offset + 4 + read_u32(data + offset);
	}
	if (font_at > size || size - font_at < sizeof(font))
		return false;
	memcpy(&font, data + font_at, sizeof(font));
	if (font.num_ranges < 0 || font.num_ranges > 0x10000 || font.num_chars < 0 || font.num_chars > 0x110000)
		return false;
	ranges_size = font.num_ranges * sizeof(atlas_range_t);
	chars_size  = font.num_chars * sizeof(atlas_char_t);

	memory = (u8 *)malloc(images_size + ranges_size + chars_size + 1);
	if (!memory)
		return false;
	if (!read_array(data, size, &offset, compressed, memory, images_size))
	{
		free(memory);
		return false;
	}
	offset += sizeof(font);
	if (!read_array(data, size, &offset, compressed, memory + images_size, ranges_size)
	 || !read_array(data, size, &offset, compressed, memory + images_size + ranges_size, chars_size))
	{
		free(memory);
		return false;
	}
	atlas.memory     = memory;
	atlas.images     = (const atlas_image_t *)memory;
	atlas.ranges     = (const atlas_range_t *)(memory + images_size);
	atlas.chars      = (const atlas_char_t *)(memory + images_size + ranges_size);
	atlas.num_images = header.num_images;
	atlas.font       = font;
	return true;
}

static void free_atlas(void)
{
	free(atlas.memory);
	free(atlas.pixels);
	memset(&atlas, 0, sizeof(atlas));
	g_ppgeAtlasFakeSize = 0;
}

static void load_atlas(void)
{
	u8 *image[ZIM_MAX_MIP_LEVELS];
	int width[ZIM_MAX_MIP_LEVELS];
	int height[ZIM_MAX_MIP_LEVELS];
	int flags, i;
	size_t size;
	u8 *meta, *shrunk;

	free_atlas();
	if (!LoadZIM("ppge_atlas.zim", width, height, &flags, image))
	{
		ERROR_LOG(LOG_sceGe, "Failed to load ppge_atlas.zim, which belongs in the system directory. Dialogs won't be drawn.");
		return;
	}
	meta = asset_read("ppge_atlas.meta", &size);
	if (!meta || !read_atlas(meta, size))
		ERROR_LOG(LOG_sceGe, "Failed to load ppge_atlas.meta");
	asset_free(meta);

	/* To a 4-bit texture, in place. It's white anyway, so one channel of each 16-bit pixel is enough. */
	size = (size_t)width[0] * height[0] / 2;
	for (i = 0; i < (int)size; i++)
		image[0][i] = (u8)((image[0][i * 4] & 0xF) | (image[0][i * 4 + 2] << 4));
	shrunk              = (u8 *)realloc(image[0], size);
	atlas.pixels        = shrunk ? shrunk : image[0];
	atlas.width         = width[0];
	atlas.height        = height[0];
	g_ppgeAtlasFakeSize = (u32)size;
}

void __PPGeInit(void)
{
	static const u16 palette[PALETTE_SIZE / 2] =
	{
		0x0FFF, 0x1FFF, 0x2FFF, 0x3FFF, 0x4FFF, 0x5FFF, 0x6FFF, 0x7FFF,
		0x8FFF, 0x9FFF, 0xAFFF, 0xBFFF, 0xCFFF, 0xDFFF, 0xEFFF, 0xFFFF
	};

	load_atlas();
	list_ptr = allocate(LIST_SIZE, false, "PPGe Display List");
	data_ptr = allocate(DATA_SIZE, false, "PPGe Vertex Data");
	setup_list_args();
	palette_ptr = allocate(PALETTE_SIZE, false, "PPGe Texture Palette");
	MemcpyToGuest(palette_ptr, palette, PALETTE_SIZE);

	INFO_LOG(LOG_sceGe, "PPGe drawing library initialized. DL: %08x Data: %08x Atlas (%i) Args: %08x", list_ptr, data_ptr, g_ppgeAtlasFakeSize, list_args_ptr);
}

void __PPGeDoState(PointerWrap *p)
{
	/* These are what older versions had: the atlas in kernel memory, with its size and hash, and the
	 * size of what was allocated. */
	u32 atlas_ptr    = 0;
	int atlas_size   = 0;
	u64 atlas_hash   = 0;
	u32 context_size = CONTEXT_SIZE;
	u32 list_size    = LIST_SIZE;
	u32 data_size    = DATA_SIZE;
	char none[24];
	int count, i;
	const int ver = state_section(p, "PPGeDraw", 1, 4);

	if (!ver)
		return;

	STATE_DO(p, atlas_ptr);
	STATE_DO(p, atlas_size);
	STATE_DO(p, atlas_size);
	STATE_DO(p, palette_ptr);
	/* The kernel's memory is already that of the state. */
	if (state_loading(p) && atlas_ptr)
		block_free(&kernelMemory, atlas_ptr);
	if (ver >= 4)
		STATE_DO(p, atlas_hash);

	STATE_DO(p, context_ptr);
	STATE_DO(p, context_size);
	if (ver == 1)
		list_args_ptr = 0;
	else
		STATE_DO(p, list_args_ptr);

	if (state_loading(p))
	{
		free(state_images);
		state_images     = NULL;
		num_state_images = 0;
	}
	if (ver >= 3)
	{
		count = state_count(p, num_state_images, sizeof(u32));
		if (state_loading(p) && count > 0)
		{
			state_images = (u32 *)malloc(count * sizeof(u32));
			if (state_images)
				num_state_images = count;
			else
				state_fail(p);
		}
		if (num_state_images > 0)
			state_do(p, state_images, num_state_images * sizeof(u32));
	}

	STATE_DO(p, list_ptr);
	STATE_DO(p, list_write_ptr);
	STATE_DO(p, list_size);
	STATE_DO(p, data_ptr);
	STATE_DO(p, data_write_ptr);
	STATE_DO(p, data_size);
	STATE_DO(p, vertex_start);
	STATE_DO(p, vertex_count);

	/* Text, of which there is none between frames: lines of two floats and a pointer for each character, and
	 * their size. */
	count = state_count(p, 0, 4);
	for (i = 0; i < count && !state_failed(p); i++)
		state_skip(p, (size_t)state_count(p, 0, 8 + sizeof(void *)) * (8 + sizeof(void *)));
	memset(&none, 0, sizeof(none));
	STATE_DO(p, none);

	state_section_end(p, "PPGeDraw");
}

void __PPGeShutdown(void)
{
	free_atlas();

	if (data_ptr)
		block_free(&kernelMemory, data_ptr);
	if (list_ptr)
		block_free(&kernelMemory, list_ptr);
	if (list_args())
		block_free(&kernelMemory, list_args_ptr);
	if (context_ptr)
		block_free(&kernelMemory, context_ptr);
	if (palette_ptr)
		block_free(&kernelMemory, palette_ptr);

	data_ptr      = 0;
	list_ptr      = 0;
	context_ptr   = 0;
	list_args_ptr = 0;
	palette_ptr   = 0;
	num_glyphs    = 0;

	free_state_images();
}

const u8 *PPGeAtlasGetData(void)
{
	return atlas.pixels;
}

void PPGeBegin(void)
{
	if (!list_ptr)
		return;

	list_write_ptr = list_ptr;
	data_write_ptr = data_ptr;

	write_command(GE_CMD_OFFSETADDR, 0);
	write_command(GE_CMD_ALPHABLENDENABLE, 1);
	write_command(GE_CMD_BLENDMODE, 2 | (3 << 4));
	write_command(GE_CMD_ALPHATESTENABLE, 0);
	write_command(GE_CMD_COLORTESTENABLE, 0);
	write_command(GE_CMD_ZTESTENABLE, 0);
	write_command(GE_CMD_LIGHTINGENABLE, 0);
	write_command(GE_CMD_FOGENABLE, 0);
	write_command(GE_CMD_STENCILTESTENABLE, 0);
	write_command(GE_CMD_CULLFACEENABLE, 0);
	write_command(GE_CMD_CLEARMODE, 0);  /* Normal mode */
	write_command(GE_CMD_MASKRGB, 0);
	write_command(GE_CMD_MASKALPHA, 0);
	write_command(GE_CMD_DITHERENABLE, 0);

	PPGeSetDefaultTexture();

	PPGeScissorReset();
	write_command(GE_CMD_MINZ, 0);
	write_command(GE_CMD_MAXZ, 0xFFFF);

	/* Through mode, so we don't have to bother with matrices */
	write_command(GE_CMD_VERTEXTYPE, (g_RemasterMode ? GE_VTYPE_TC_FLOAT : GE_VTYPE_TC_16BIT) | GE_VTYPE_COL_8888 | GE_VTYPE_POS_FLOAT | GE_VTYPE_THROUGH);
}

void PPGeEnd(void)
{
	if (!list_ptr)
		return;

	write_command(GE_CMD_FINISH, 0);
	write_command(GE_CMD_END, 0);

	/* An older state may not have them. */
	setup_list_args();

	if (data_write_ptr > data_ptr)
		gpu_run_own_list(list_ptr, list_write_ptr, list_args_ptr);
}

void PPGeScissor(int x1, int y1, int x2, int y2)
{
	if (!list_ptr)
		return;
	write_command(GE_CMD_SCISSOR1, (y1 << 10) | x1);
	write_command(GE_CMD_SCISSOR2, ((y2 - 1) << 10) | (x2 - 1));
}

void PPGeScissorReset(void)
{
	PPGeScissor(0, 0, 480, 272);
}

/* NULL if the font doesn't have it. */
static const atlas_char_t *find_char(u32 ch)
{
	const int code = (int)ch;
	int i;

	for (i = 0; i < atlas.font.num_ranges; i++)
	{
		const atlas_range_t *range = &atlas.ranges[i];

		if (code >= range->start && code < range->end)
		{
			const int index = range->result_index + code - range->start;

			if (index < 0 || index >= atlas.font.num_chars)
				return NULL;
			if (atlas.chars[index].ex == 0.0f && atlas.chars[index].ey == 0.0f)
				return NULL;
			return &atlas.chars[index];
		}
	}
	return NULL;
}

static const atlas_char_t *get_char(u32 ch)
{
	const atlas_char_t *c = find_char(ch);

	if (c)
		return c;
	/* From http://unicode.org/cldr/charts/supplemental/character_fallback_substitutions.html
	 * All of these are spaces. */
	if (ch == 0x00A0 || (ch >= 0x2000 && ch <= 0x200A) || ch == 0x202F || ch == 0x205F || ch == 0x3000)
		c = find_char(' ');
	else
		c = find_char(0xFFFD);
	return c ? c : find_char('?');
}

/* These can be wrapped anywhere. */
static bool is_cjk(u32 ch)
{
	return (ch >= 0x1100 && ch <= 0x11FF)    /* Hangul Jamo */
		|| (ch >= 0x2E80 && ch <= 0x2FFF)     /* Kangxi Radicals etc. */
		|| (ch >= 0x3040 && ch <= 0x4DB5)     /* Hiragana, Katakana, CJK Compatibility, Extension A etc. */
		|| (ch >= 0x4E00 && ch <= 0x9FBB)     /* CJK Unified Ideographs */
		|| (ch >= 0xAC00 && ch <= 0xD7AF)     /* Hangul Syllables */
		|| (ch >= 0xF900 && ch <= 0xFAD9)     /* CJK Compatibility Ideographs */
		|| (ch >= 0x20000 && ch <= 0x2A6D6)   /* CJK Unified Ideographs Extension B */
		|| (ch >= 0x2F800 && ch <= 0x2FA1D);  /* CJK Compatibility Supplement */
}

/* TODO: This is very incomplete. */
static bool is_clingy(u32 ch)
{
	switch (ch)
	{
		case ',':
		case '.':
		case ':':
		case '!':
		case ')':
		case '?':
		case 0x3001:  /* IDEOGRAPHIC COMMA */
		case 0x3002:  /* IDEOGRAPHIC FULL STOP */
		case 0x06D4:  /* ARABIC FULL STOP */
		case 0xFF01:  /* FULLWIDTH EXCLAMATION MARK */
		case 0xFF09:  /* FULLWIDTH RIGHT PARENTHESIS */
		case 0xFF1F:  /* FULLWIDTH QUESTION MARK */
			return true;
		default:
			return false;
	}
}

int PPGeTextLength(const char *text, size_t max_size)
{
	const size_t size = strnlen(text, max_size);
	int i             = 0;

	while ((size_t)i < size)
	{
		const u8 c = (u8)text[i];

		if ((c >= 0x80 && c <= 0xC1) || c >= 0xF5)
			break;
		u8_nextchar(text, &i, size);
	}
	return i;
}

/* count of them */
static void add_glyphs(float x, float y, float scale, const atlas_char_t *c, int count)
{
	x += c->ox * scale;
	y += c->oy * scale;
	for (; count > 0 && num_glyphs < MAX_GLYPHS; count--)
	{
		ppge_glyph_t *glyph = &glyphs[num_glyphs++];

		glyph->x = x;
		glyph->y = y;
		glyph->c = c;
		x       += c->wx * scale;
	}
}

/* The next word: how many characters of it are drawn, their width, and that of a space after it. Returns where what
 * follows it begins. */
static int next_word(const char *text, int size, int pos, float scale, int *num_chars, float *width, float *space)
{
	*num_chars = 0;
	*width     = 0.0f;
	*space     = 0.0f;
	while (pos < size)
	{
		const int start       = pos;
		const u32 ch          = u8_nextchar(text, &pos, size);
		const atlas_char_t *c = get_char(ch);

		if (!c)
			continue;
		if (ch == ' ' || ch == 0x3000)
		{
			*space = c->wx * scale;
			break;
		}
		if (ch == '\t' || ch == '\r' || ch == '\n')
			break;
		if (*num_chars > 0 && is_cjk(ch))
			return start;
		++*num_chars;
		*width += c->wx * scale;
		if (is_clingy(ch))
			break;
	}
	return pos;
}

/* Breaks the text into lines, with its glyphs in glyphs unless it's only measured. */
static ppge_metrics_t break_lines(const char *text, int size, float x, float y, int align, float scale, float line_height_scale, int wrap_type, float wrap_width, bool measure)
{
	const atlas_char_t *dot = get_char('.');
	const size_t first      = num_glyphs;
	const float line_height = atlas.font.height * line_height_scale;
	ppge_metrics_t result;
	float wrap_cutoff = 8.0f;  /* what an ellipsis takes */
	float max_width   = 0.0f;
	const float start_x = x;
	float threshold, height;
	int num_lines     = 1;
	int pos           = 0;

	y += atlas.font.ascend * scale;
	/* TODO: Can we wrap it smartly on the screen edge? */
	if (wrap_width <= 0)
		wrap_width = 480.0f;
	if (dot)
		wrap_cutoff = dot->wx * scale * 3.0f;
	threshold = start_x + wrap_width - wrap_cutoff;

	while (pos < size)
	{
		float line_width = 0.0f;
		bool skip_rest   = false;

		while (pos < size)
		{
			float width, space;
			int num_chars, i;
			const int after   = next_word(text, size, pos, scale, &num_chars, &width, &space);
			bool use_ellipsis = false;
			u32 ch;

			if (wrap_type > 0 && (line_width + width > wrap_width || skip_rest))
			{
				/* TODO: Should check if we have had at least one other word instead. */
				if ((wrap_type & PPGE_LINE_WRAP_WORD) && line_width > 0)
				{
					num_lines++;
					break;
				}
				if (wrap_type & PPGE_LINE_USE_ELLIPSIS)
				{
					use_ellipsis = true;
					if (skip_rest)
						num_chars = 0;
					else if (width < wrap_cutoff)
						x = threshold;  /* The word is too short, so just backspace! */
					width      = 0.0f;
					space      = 0.0f;
					line_width = wrap_width;
				}
			}
			for (i = 0; i < num_chars; i++)
			{
				const atlas_char_t *c = get_char(u8_nextchar(text, &pos, size));

				if (!c)
					continue;
				if (use_ellipsis && x >= threshold && dot)
				{
					if (!measure)
						add_glyphs(x, y, scale, dot, 3);
					skip_rest = true;
					break;
				}
				if (!measure)
					add_glyphs(x, y, scale, c, 1);
				x += c->wx * scale;
			}
			line_width += width;

			ch = pos >= size ? 0 : u8_nextchar(text, &pos, size);
			if (space > 0)
			{
				const atlas_char_t *c = get_char(ch);

				if (!measure && c)
					add_glyphs(x, y, scale, c, 1);
				x          += space;
				line_width += space;
				if (wrap_type > 0 && line_width > wrap_width)
					line_width = wrap_width;
			}
			else if (ch == '\n')
			{
				num_lines++;
				break;
			}
			pos = after;
		}
		y += line_height;
		x  = start_x;
		if (line_width > max_width)
			max_width = line_width;
	}

	height = (float)num_lines * line_height;
	if (align)
	{
		const float move_x = (align & PPGE_ALIGN_HCENTER) ? max_width / 2.0f : (align & PPGE_ALIGN_RIGHT) ? max_width : 0.0f;
		const float move_y = (align & PPGE_ALIGN_VCENTER) ? height / 2.0f : (align & PPGE_ALIGN_BOTTOM) ? height : 0.0f;
		size_t i;

		for (i = first; i < num_glyphs; i++)
		{
			glyphs[i].x -= move_x;
			glyphs[i].y -= move_y;
		}
	}

	result.max_width   = max_width;
	result.line_height = line_height;
	result.scale       = scale;
	result.num_lines   = num_lines;
	return result;
}

void PPGeMeasureText(float *w, float *h, const char *text, float scale, int wrap_type, int wrap_width)
{
	ppge_metrics_t size;

	memset(&size, 0, sizeof(size));
	if (atlas.memory)
		size = break_lines(text, PPGeTextLength(text, (size_t)-1), 0.0f, 0.0f, PPGE_ALIGN_LEFT, scale, scale, wrap_type, (float)wrap_width, true);
	if (w)
		*w = size.max_width;
	if (h)
		*h = size.line_height * size.num_lines;
}

static void prepare_text(const char *text, int size, float x, float y, int align, float scale, float line_height_scale, int wrap_type, int wrap_width)
{
	num_glyphs = 0;
	memset(&metrics, 0, sizeof(metrics));
	if (atlas.memory)
		metrics = break_lines(text, size, x, y, align, scale, line_height_scale, wrap_type, (float)wrap_width, false);
}

static void draw_text(u32 color)
{
	/* The software renderer needs windows into an atlas that is larger than 512x512. */
	const bool use_window = config_software_rendering() && (atlas.width > 512 || atlas.height > 512);
	const float scale     = metrics.scale;
	size_t i;

	if (list_ptr && !use_window)
	{
		const float width  = (float)atlas.width;
		const float height = (float)atlas.height;

		write_command(GE_CMD_TEXBUFWIDTH0, atlas.width | ((PPGE_ATLAS_FAKE_ADDRESS & 0x0F000000) >> 8));
		begin_vertices();
		for (i = 0; i < num_glyphs; i++)
		{
			const ppge_glyph_t *glyph = &glyphs[i];
			const atlas_char_t *c     = glyph->c;

			write_rectangle(glyph->x, glyph->y, glyph->x + c->pw * scale, glyph->y + c->ph * scale, c->sx * width, c->sy * height, c->ex * width, c->ey * height, color);
		}
		draw_rectangles();
	}
	else if (list_ptr)
	{
		/* They are half as far apart as they are large, in case a character straddles a boundary. */
		const float max_x   = atlas.width / 256.0f;
		const float max_y   = atlas.height / 256.0f;
		const float scale_x = atlas.width / 512.0f;
		const float scale_y = atlas.height / 512.0f;
		int window_x        = 0;
		int window_y        = 0;

		write_command(GE_CMD_TEXWRAP, 0);
		write_command(GE_CMD_TEXSIZE0, 9 | (9 << 8));
		write_command(GE_CMD_TEXBUFWIDTH0, atlas.width | ((PPGE_ATLAS_FAKE_ADDRESS & 0x0F000000) >> 8));
		begin_vertices();
		for (i = 0; i < num_glyphs; i++)
		{
			const ppge_glyph_t *glyph = &glyphs[i];
			const atlas_char_t *c     = glyph->c;
			const int wanted_x        = (int)(c->sx * max_x);
			const int wanted_y        = (int)(c->sy * max_y);

			if (wanted_x != window_x || wanted_y != window_y)
			{
				draw_rectangles();
				/* The upper part of the address is already set. */
				write_command(GE_CMD_TEXADDR0, (PPGE_ATLAS_FAKE_ADDRESS & 0xFFFFF0) + (atlas.width * wanted_y * 256 + wanted_x * 256) / 2);
				window_x = wanted_x;
				window_y = wanted_y;
				begin_vertices();
			}
			write_rectangle(glyph->x, glyph->y, glyph->x + c->pw * scale, glyph->y + c->ph * scale,
				(c->sx - window_x / max_x) * scale_x * 512.0f, (c->sy - window_y / max_y) * scale_y * 512.0f,
				(c->ex - window_x / max_x) * scale_x * 512.0f, (c->ey - window_y / max_y) * scale_y * 512.0f, color);
		}
		draw_rectangles();
	}
	num_glyphs = 0;
	if (use_window)
		PPGeSetDefaultTexture();
}

void PPGeDrawText(const char *text, float x, float y, const ppge_style_t *style)
{
	const int size = PPGeTextLength(text, (size_t)-1);

	if (size == 0)
		return;
	if (style->has_shadow)
	{
		prepare_text(text, size, x + 1, y + 2, style->align, style->scale, style->scale, PPGE_LINE_USE_ELLIPSIS, 0);
		draw_text(style->shadow_color);
	}
	prepare_text(text, size, x, y, style->align, style->scale, style->scale, PPGE_LINE_USE_ELLIPSIS, 0);
	draw_text(style->color);
}

static int strip_trailing_white(const char *text, int size)
{
	while (size > 0 && strchr(" \t\r\n", text[size - 1]))
		size--;
	return size;
}

/* The size of the first so many lines of the text */
static int crop_lines(const char *text, int size, int num_lines)
{
	int i;

	for (i = 0; i < size && num_lines > 0; i++)
	{
		if (text[i] == '\n')
			num_lines--;
	}
	return i;
}

void PPGeDrawTextWrapped(const char *text, float x, float y, float wrap_width, float wrap_height, const ppge_style_t *style)
{
	enum { WRAP = PPGE_LINE_USE_ELLIPSIS | PPGE_LINE_WRAP_WORD };
	char cropped[1024];
	const float shadow_x    = style->has_shadow ? 1.0f : 0.0f;
	const float shadow_y    = style->has_shadow ? 2.0f : 0.0f;
	const int width         = (int)wrap_width;
	float scale             = style->scale;
	float line_height_scale = style->scale;
	int size                = PPGeTextLength(text, (size_t)-1);
	float height;

	if (wrap_height != 0.0f)
		size = strip_trailing_white(text, size);
	prepare_text(text, size, x + shadow_x, y + shadow_y, style->align, scale, line_height_scale, WRAP, width);

	height = metrics.line_height * metrics.num_lines;
	if (wrap_height != 0.0f && height > wrap_height)
	{
		/* How much smaller it can still be read */
		const float max_height = wrap_height * (config_render_zoom() == 1 ? 1.3f : 2.0f);

		if (height > max_height)
		{
			const int max_lines = (int)(max_height / metrics.line_height);

			/* On a PSP, it adds the ellipsis without scaling it down. */
			height = (max_lines + 1) * metrics.line_height;
			size   = strip_trailing_white(text, crop_lines(text, size, max_lines));
			if (size > (int)sizeof(cropped) - 5)
			{
				size = (int)sizeof(cropped) - 5;
				while (size > 0 && ((u8)text[size] & 0xC0) == 0x80)
					size--;
			}
			memcpy(cropped, text, size);
			memcpy(cropped + size, "\n...", 5);
			text  = cropped;
			size += 4;
		}

		/* Try to keep the font as large as possible, so reduce the line height some. */
		line_height_scale = style->scale * wrap_height / height;
		scale             = line_height_scale * 1.15f;
		prepare_text(text, size, x + shadow_x, y + shadow_y, style->align, scale, line_height_scale, WRAP, width);
	}
	if (style->has_shadow)
	{
		draw_text(style->shadow_color);
		prepare_text(text, size, x, y, style->align, scale, line_height_scale, WRAP, width);
	}
	draw_text(style->color);
}

void PPGeDrawRect(float x1, float y1, float x2, float y2, u32 color)
{
	if (!list_ptr)
		return;

	write_command(GE_CMD_TEXTUREMAPENABLE, 0);
	begin_vertices();
	write_rectangle(x1, y1, x2, y2, 0.0f, 0.0f, 0.0f, 0.0f, color);
	draw_rectangles();
	write_command(GE_CMD_TEXTUREMAPENABLE, 1);
}

void PPGeDrawAtlasImage(const char *name, float x, float y, float w, float h, const ppge_style_t *style)
{
	const atlas_image_t *image = NULL;
	float u1, v1, u2, v2;
	int i;

	if (!list_ptr)
		return;
	for (i = 0; i < atlas.num_images && !image; i++)
	{
		if (strncmp(atlas.images[i].name, name, sizeof(atlas.images[i].name)) == 0)
			image = &atlas.images[i];
	}
	if (!image)
		return;

	u1 = image->u1 * atlas.width;
	v1 = image->v1 * atlas.height;
	u2 = image->u2 * atlas.width;
	v2 = image->v2 * atlas.height;
	begin_vertices();
	if (style->has_shadow)
	{
		const u32 color = alphaMul(style->shadow_color, 0.35f);

		/* 0, 0 is the image itself. */
		for (i = 1; i < 9; i++)
		{
			const float dx = (i % 3) * 0.5f;
			const float dy = (float)(i / 3);

			write_rectangle(x + dx, y + dy, x + dx + w, y + dy + h, u1, v1, u2, v2, color);
		}
	}
	write_rectangle(x, y, x + w, y + h, u1, v1, u2, v2, style->color);
	draw_rectangles();
}

void PPGeDrawImage(float x, float y, float w, float h, float u1, float v1, float u2, float v2, int tw, int th, u32 color)
{
	if (!list_ptr)
		return;
	begin_vertices();
	write_rectangle(x, y, x + w, y + h, u1 * tw, v1 * th, u2 * tw, v2 * th, color);
	draw_rectangles();
}

/* A value such that (1 << value) >= x */
static int get_pow2(int x)
{
	int result = 0;

	while ((1 << result) < x)
		result++;
	return result;
}

static void set_texture(u32 address, int width, int height, int format)
{
	write_command(GE_CMD_TEXSIZE0, get_pow2(width) | (get_pow2(height) << 8));
	write_command(GE_CMD_TEXMAPMODE, 0 | (1 << 8));
	write_command(GE_CMD_TEXMODE, 0);
	write_command(GE_CMD_TEXFORMAT, format);
	write_command(GE_CMD_TEXFILTER, (1 << 8) | 1);           /* mag = LINEAR min = LINEAR */
	write_command(GE_CMD_TEXWRAP, (1 << 8) | 1);             /* clamp texture wrapping */
	write_command(GE_CMD_TEXFUNC, (0 << 16) | (1 << 8) | 0); /* RGBA texture reads, modulate, no color doubling */
	write_command(GE_CMD_TEXADDR0, address & 0xFFFFF0);
	write_command(GE_CMD_TEXBUFWIDTH0, width | ((address & 0xFF000000) >> 8));
	write_command(GE_CMD_TEXFLUSH, 0);
}

void PPGeSetDefaultTexture(void)
{
	if (!list_ptr)
		return;
	write_command(GE_CMD_TEXTUREMAPENABLE, 1);
	write_command(GE_CMD_CLUTADDR, palette_ptr & 0xFFFFF0);
	write_command(GE_CMD_CLUTADDRUPPER, (palette_ptr & 0xFF000000) >> 8);
	write_command(GE_CMD_CLUTFORMAT, 0x00FF02);
	write_command(GE_CMD_LOADCLUT, 2);
	set_texture(PPGE_ATLAS_FAKE_ADDRESS, atlas.width, atlas.height, GE_TFMT_CLUT4);
}

void PPGeDisableTexture(void)
{
	if (list_ptr)
		write_command(GE_CMD_TEXTUREMAPENABLE, 0);
}

ppge_image_t *ppge_image_from_file(const char *path)
{
	ppge_image_t *image = (ppge_image_t *)pool_alloc(sizeof(*image));

	if (image)
		strncpy(image->path, path, sizeof(image->path) - 1);
	return image;
}

ppge_image_t *ppge_image_from_memory(u32 png, size_t size)
{
	ppge_image_t *image = (ppge_image_t *)pool_alloc(sizeof(*image));

	if (!image)
		return NULL;
	image->png  = png;
	image->size = size;
	if (!IsValidRange(png, (u32)size))
		WARN_LOG(LOG_sceGe, "An image in an invalid memory range %08x (%08x bytes). Will not be drawn.", png, (u32)size);
	return image;
}

void ppge_image_forget(ppge_image_t *image)
{
	ppge_image_t **link = &loaded_images;

	while (*link && *link != image)
		link = &(*link)->next;
	if (*link)
		*link = image->next;
	image->next        = NULL;
	image->texture     = 0;
	image->load_failed = false;
}

void ppge_image_resume(ppge_image_t *image, ppge_image_t *from)
{
	const u32 size = (u32)image->width * image->height * 4;

	/* Another use of one that goes on already. */
	if (from->texture != 0 && from->texture == image->texture)
		from->texture = 0;
	if (from->texture == 0 || image->texture != 0 || !image->hash || from->width != image->width || from->height != image->height
			|| from->png != image->png || from->size != image->size || strcmp(from->path, image->path)
			|| !IsValidRange(from->texture, size) || xxh3_64(GetPointerUnchecked(from->texture), size, 0) != image->hash)
		return;
	image->texture    = from->texture;
	image->last_frame = from->last_frame;
	image->next       = loaded_images;
	loaded_images     = image;
	from->texture     = 0;
}

static void unload_image(ppge_image_t *image)
{
	if (image->texture != 0)
	{
		block_free(&kernelMemory, image->texture);
		ppge_image_forget(image);
	}
}

void ppge_image_free(ppge_image_t *image)
{
	if (!image)
		return;
	unload_image(image);
	pool_free(image);
}

static void decimate_images(int age)
{
	const int too_old   = gpu_flip_count() - age;
	ppge_image_t *image = loaded_images;

	while (image)
	{
		ppge_image_t *next = image->next;

		if (image->last_frame < too_old)
			unload_image(image);
		image = next;
	}
}

static bool load_image(ppge_image_t *image)
{
	enum { MAX_FILE_SIZE = 16 * 1024 * 1024 };
	u8 *pixels = NULL;
	u32 data_size, line_size;
	bool ok;

	unload_image(image);
	image->load_failed = false;
	image->width       = 0;
	image->height      = 0;

	if (image->path[0] == '\0')
	{
		const u8 *png = image->size < MAX_FILE_SIZE ? GetPointerRangeOrException(image->png, (u32)image->size) : NULL;

		if (!png)
		{
			ERROR_LOG(LOG_sceGe, "Trying to load an image from an invalid range: %08x, %08x bytes", image->png, (u32)image->size);
			return false;
		}
		ok = pngLoadPtr(png, image->size, &image->width, &image->height, &pixels, PNG_MAX_SIZE, PNG_MAX_SIZE);
	}
	else
	{
		size_t size;
		u8 *png = pspfs_read_file(image->path, &size, false);

		if (!png)
		{
			WARN_LOG(LOG_sceGe, "Cannot load the image %s", image->path);
			image->load_failed = true;
			return false;
		}
		ok = pngLoadPtr(png, size, &image->width, &image->height, &pixels, PNG_MAX_SIZE, PNG_MAX_SIZE);
		free(png);
	}
	if (!ok)
	{
		WARN_LOG(LOG_sceGe, "Bad image - not a valid png");
		image->load_failed = true;
		return false;
	}

	/* With a line of nothing after it. */
	line_size      = image->width * 4;
	data_size      = line_size * image->height;
	image->texture = allocate(data_size + line_size, true, "Savedata Icon");
	if (image->texture == 0)
	{
		free(pixels);
		/* load_failed stays off: there may be more memory later. */
		WARN_LOG(LOG_sceGe, "Bad image - unable to allocate space for texture");
		return false;
	}
	MemcpyToGuest(image->texture, pixels, data_size);
	image->hash = xxh3_64(pixels, data_size, 0);
	MemsetGuest(image->texture + data_size, 0, line_size);
	free(pixels);

	image->last_frame = gpu_flip_count();
	image->next       = loaded_images;
	loaded_images     = image;
	return true;
}

/* How many frames an image that isn't drawn stays loaded */
#define IMAGE_AGE 30

bool ppge_image_valid(ppge_image_t *image)
{
	if (image->load_failed || (image->size && !IsValidRange(image->png, (u32)image->size)))
		return false;
	if (image->texture == 0)
	{
		decimate_images(IMAGE_AGE);
		return load_image(image);
	}
	return true;
}

void ppge_image_set_texture(ppge_image_t *image)
{
	if (image->texture == 0 && !image->load_failed)
	{
		decimate_images(IMAGE_AGE);
		load_image(image);
	}

	if (image->texture != 0 && list_ptr)
	{
		image->last_frame = gpu_flip_count();
		write_command(GE_CMD_TEXTUREMAPENABLE, 1);
		set_texture(image->texture, image->width, image->height, GE_TFMT_8888);
	}
	else
		PPGeDisableTexture();
}

void ppge_image_do_state(PointerWrap *p, ppge_image_t *image)
{
	const int ver = state_section(p, "PPGeImage", 1, 2);

	if (!ver)
		return;
	state_string(p, image->path, sizeof(image->path));
	STATE_DO(p, image->png);
	STATE_DO(p, image->size);
	STATE_DO(p, image->texture);
	STATE_DO(p, image->width);
	STATE_DO(p, image->height);
	STATE_DO(p, image->last_frame);
	if (ver >= 2)
		STATE_DO(p, image->load_failed);
	else
		image->load_failed = false;
	state_section_end(p, "PPGeImage");
}

void PPGeNotifyFrame(void)
{
	free_state_images();
	decimate_images(IMAGE_AGE);
}
