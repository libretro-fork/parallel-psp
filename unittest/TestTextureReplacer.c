/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* Texture packs: folders and ZIP files of them, what their INI files say, and the types of textures in them. */

#include <stdlib.h>

#include <encodings/crc32.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "Common/CommonFuncs.h"
#include "Common/Data/Format/PNGLoad.h"
#include "Common/File/HostFile.h"
#include "Common/Thread/Workers.h"
#include "Core/Config.h"
#include "GPU/Common/TextureReplacer.h"
#include "unittest/TestKtx2.h"
#include "unittest/UnitTest.h"

#define PACK "unittest_texture_pack"

/* The fake hashes in textures.ini are designed to be readable: the address
 * part starts with A, the CLUT hash with C, and the contents hash with 1. */
#define KEY(n) ((u64)(0xA0000000u | n) << 32 | (0xC0000000u | n))
#define HASH(n) (0x10000000u | n)
enum
{
	A = 1,
	B,  /* two mip levels */
	C,  /* hashrange */
	D,  /* ignored (empty filename) */
	E,  /* file missing */
	F,  /* same file as A, own hashrange */
	G   /* ignoreAddress pack, hashrange */
};

/* A file that is put together here */
typedef struct bytes
{
	u8 *data;
	size_t size;
} bytes_t;

typedef struct pack_file
{
	const char *name;
	bytes_t bytes;
} pack_file_t;

static void append(bytes_t *b, const void *data, size_t size)
{
	u8 *more = (u8 *)test_alloc(b->size + size);

	if (b->size)
		memcpy(more, b->data, b->size);
	memcpy(more + b->size, data, size);
	free(b->data);
	b->data = more;
	b->size += size;
}

static void append32(bytes_t *b, u32 value) { append(b, &value, 4); }

static bool write_data(const char *name, const void *data, size_t size)
{
	char path[256];

	sprintf(path, "%s/%s", PACK, name);
	return filestream_write_file(path, data, (int64_t)size);
}

static bool write_text(const char *name, const char *text) { return write_data(name, text, strlen(text)); }

/* Its data is freed. */
static bool write_bytes(const char *name, bytes_t b)
{
	const bool ok = write_data(name, b.data, b.size);

	free(b.data);
	return ok;
}

static bool delete_pack(void)
{
	char path[HOST_PATH_SIZE];

	strcpy(path, PACK);
	host_delete_dir(path, sizeof(path));
	return !path_is_valid(PACK);
}

static bool load(texture_replacer_t *r, const char *game)
{
	char error[256];

	return texture_replacer_load(r, PACK, game, error, sizeof(error));
}

/* Until the worker is done with it. */
static bool poll_to_end(replaced_texture_t *texture)
{
	while (!replaced_texture_poll(texture, 1))
		if (replaced_texture_state(texture) == REPLACEMENT_UNLOADED)
			return false;
	return true;
}

static bytes_t make_png(int w, int h, u32 color)
{
	u8 *pixels = (u8 *)test_alloc((size_t)w * h * 4);
	bytes_t png;
	int i;

	for (i = 0; i < w * h; i++)
	{
		pixels[i * 4] = (u8)(color >> 24);
		pixels[i * 4 + 1] = (u8)(color >> 16);
		pixels[i * 4 + 2] = (u8)(color >> 8);
		pixels[i * 4 + 3] = (u8)color;
	}
	png.data = pngEncode(pixels, w, h, 4, &png.size);
	free(pixels);
	return png;
}

/* BC1, a level after the other, with their number in all bytes. cut is what is missing from the end. */
static bytes_t make_dds(int w, int h, int levels, int cut)
{
	static u8 level[4096];
	bytes_t dds = { NULL, 0 };
	u32 header[32];
	int i;

	memset(header, 0, sizeof(header));
	memcpy(header, "DDS ", 4);
	header[1] = 124;
	header[3] = h;
	header[4] = w;
	header[7] = levels;
	header[20] = 4;
	memcpy(&header[21], "DXT1", 4);
	append(&dds, header, sizeof(header));
	for (i = 0; i < levels; i++)
	{
		memset(level, i + 1, sizeof(level));
		append(&dds, level, (size_t)((w + 3) / 4) * ((h + 3) / 4) * 8);
		w = w > 1 ? w / 2 : 1;
		h = h > 1 ? h / 2 : 1;
	}
	dds.size -= cut;
	return dds;
}

/* Its members are stored. */
static bytes_t make_zip(const pack_file_t *files, int count)
{
	bytes_t zip = { NULL, 0 }, directory = { NULL, 0 };
	u32 at;
	int i;

	for (i = 0; i < count; i++)
	{
		const size_t name_size = strlen(files[i].name);
		u32 common[6];

		common[0] = 0;  /* flags, method */
		common[1] = 0;  /* time */
		common[2] = encoding_crc32(0, files[i].bytes.data, files[i].bytes.size);
		common[3] = common[4] = (u32)files[i].bytes.size;
		common[5] = (u32)name_size;
		at = (u32)zip.size;
		append(&zip, "PK\3\4\x14\0", 6);
		append(&zip, common, sizeof(common));
		append(&zip, files[i].name, name_size);
		append(&zip, files[i].bytes.data, files[i].bytes.size);
		append(&directory, "PK\1\2\x14\0\x14\0", 8);
		append(&directory, common, sizeof(common));
		append(&directory, "\0\0\0\0\0\0\0\0\0\0", 10);
		append32(&directory, at);
		append(&directory, files[i].name, name_size);
	}
	at = (u32)zip.size;
	append(&zip, directory.data, directory.size);
	append(&zip, "PK\5\6\0\0\0\0", 8);
	append32(&zip, (u32)count * 0x10001);
	append32(&zip, (u32)directory.size);
	append32(&zip, at);
	append(&zip, "\0\0", 2);
	free(directory.data);
	return zip;
}

static replaced_texture_t *find(texture_replacer_t *r, int n, int w, int h)
{
	return texture_replacer_find(r, KEY(n), HASH(n), w, h);
}

static bool has_size(const replaced_texture_t *t, int level, int w, int h)
{
	return t->levels[level].full_width == w && t->levels[level].full_height == h;
}

/* The 512 by 512 one, of which the image is a quarter: the rest of it is black. */
static bool copies(replaced_texture_t *t)
{
	enum { PITCH = 512 * 4 + 16 };
	u32 *copy = (u32 *)test_alloc(PITCH * 512);

	memset(copy, 0xAA, PITCH * 512);
	EXPECT_TRUE(replaced_texture_copy(t, 0, (u8 *)copy, PITCH));
	EXPECT_EQ_HEX(copy[PITCH / 4 * 255 + 255], 0xFFFF0000);
	EXPECT_EQ_HEX(copy[PITCH / 4 * 255 + 256], 0);
	EXPECT_EQ_HEX(copy[PITCH / 4 * 511 + 511], 0);
	EXPECT_EQ_HEX(copy[PITCH / 4 * 511 + 512], 0xAAAAAAAA);
	free(copy);
	return true;
}

static bool test_lookups(texture_replacer_t *r)
{
	replaced_texture_t *a = find(r, A, 64, 64), *b = find(r, B, 64, 64), *c = find(r, C, 512, 512), *e, *f;

	EXPECT_TRUE(!find(r, D, 16, 16));
	/* A file that is missing still makes a texture (loads as NOT_FOUND). */
	e = find(r, E, 16, 16);
	/* The same file as A, but its own hashrange and no filtering, so it can't share A's texture. */
	f = find(r, F, 64, 64);
	EXPECT_TRUE(a && b && c && e && f && f != a);
	EXPECT_TRUE(find(r, A, 64, 64) == a);
	/* Not in the ini at all */
	EXPECT_TRUE(!texture_replacer_find(r, (u64)0x20000000 << 32 | 0x20000000, 0x20000000, 16, 16));

	/* Load the actual textures using the workers. */
	workers_start(1);
	EXPECT_TRUE(poll_to_end(a));
	EXPECT_EQ_INT(a->level_count, 1);
	EXPECT_TRUE(has_size(a, 0, 64, 64));
	EXPECT_EQ_INT(a->filter, TEX_FILTER_FORCE_NEAREST);
	EXPECT_TRUE(a->solid);

	/* One of the levels isn't solid. */
	EXPECT_TRUE(poll_to_end(b));
	EXPECT_EQ_INT(b->level_count, 2);
	EXPECT_TRUE(has_size(b, 0, 64, 64) && has_size(b, 1, 32, 32));
	EXPECT_FALSE(b->solid);

	/* The hashrange maps 512x512 -> 256x256, upscaled back to 512x512. */
	EXPECT_TRUE(poll_to_end(c));
	EXPECT_EQ_INT(c->level_count, 1);
	EXPECT_TRUE(has_size(c, 0, 512, 512));
	EXPECT_TRUE(copies(c));

	/* The hashrange maps 64x64 -> 32x32, so the 64x64 image covers 128x128. */
	EXPECT_TRUE(poll_to_end(f));
	EXPECT_TRUE(has_size(f, 0, 128, 128));
	EXPECT_EQ_INT(f->filter, 0);

	EXPECT_TRUE(poll_to_end(e));
	EXPECT_TRUE(replaced_texture_state(e) == REPLACEMENT_NOT_FOUND);
	workers_stop();
	return true;
}

/* The other types of files, which are found by their names. */
static bool test_types(texture_replacer_t *r)
{
	static u8 uastc[KTX2_UASTC_SIZE];
	u8 copy[64 * 32 / 2];
	replaced_texture_t *t;
	int i;

	ktx2_make_uastc(uastc);
	EXPECT_TRUE(delete_pack() && host_make_dir(PACK));
	EXPECT_TRUE(write_bytes("A0000001C000000110000001.dds", make_dds(64, 32, 3, 0)));
	EXPECT_TRUE(write_bytes("A0000002C000000210000002.DDS", make_dds(64, 32, 3, 100)));
	EXPECT_TRUE(write_data("A0000003C000000310000003.ktx2", ktx2_etc1s, sizeof(ktx2_etc1s)));
	EXPECT_TRUE(write_data("A0000004C000000410000004.ktx2", uastc, sizeof(uastc)));
	EXPECT_TRUE(write_data("A0000005C000000510000005.ktx2", uastc, sizeof(uastc) / 2));
	EXPECT_TRUE(write_text("A0000006C000000610000006.png", "\x89PNG"));
	EXPECT_TRUE(write_text("A0000007C000000710000007.txt", "no"));
	EXPECT_TRUE(load(r, ""));

	workers_start(1);
	t = find(r, A, 64, 32);
	EXPECT_TRUE(t && poll_to_end(t));
	EXPECT_TRUE(t->level_count == 3 && t->format == REPLACED_BC1 && has_size(t, 2, 16, 8));
	EXPECT_TRUE(t->levels[2].data[0] == 3 && t->levels[2].size == 4 * 2 * 8);
	EXPECT_TRUE(replaced_texture_copy(t, 0, copy, 0));
	for (i = 0; i < (int)sizeof(copy); i++)
		EXPECT_EQ_INT(copy[i], 1);

	/* It ends in the second level, and the third isn't there. */
	t = find(r, B, 64, 32);
	EXPECT_TRUE(t && poll_to_end(t));
	EXPECT_EQ_INT(t->level_count, 2);
	EXPECT_TRUE(t->levels[1].data[0] == 2 && t->levels[1].data[t->levels[1].size - 1] == 0);

	t = find(r, C, 64, 64);
	EXPECT_TRUE(t && poll_to_end(t));
	EXPECT_TRUE(t->level_count == 1 && t->format == REPLACED_BC1 && t->solid && has_size(t, 0, 64, 64));
	/* There is no BC7. */
	t = find(r, D, 64, 64);
	EXPECT_TRUE(t && poll_to_end(t));
	EXPECT_TRUE(t->level_count == 1 && t->format == REPLACED_RGBA8 && !t->solid && t->levels[0].size == 64 * 64 * 4);
	/* Damaged */
	t = find(r, E, 64, 64);
	EXPECT_TRUE(t && poll_to_end(t) && replaced_texture_state(t) == REPLACEMENT_NOT_FOUND);
	t = find(r, F, 64, 64);
	EXPECT_TRUE(t && poll_to_end(t) && replaced_texture_state(t) == REPLACEMENT_NOT_FOUND);
	EXPECT_TRUE(!find(r, G, 64, 64));
	workers_stop();
	return true;
}

/* ignoreAddress matches files without the address, but hash ranges still apply per address. */
static bool test_ignore_address(texture_replacer_t *r)
{
	static const char ini[] =
		"[options]\nhash = xxh32\nignoreAddress = true\nversion = 1\n\n"
		"[hashes]\n00000000C000000710000007 = tex_c.png\n\n"
		"[hashranges]\nA0000007,512,512 = 256,256\n";
	replaced_texture_t *g;

	EXPECT_TRUE(write_text("textures.ini", ini) && write_bytes("tex_c.png", make_png(256, 256, 0x0000FFFF)));
	EXPECT_TRUE(load(r, ""));
	g = find(r, G, 512, 512);
	EXPECT_TRUE(g);
	EXPECT_TRUE(find(r, G, 512, 512) == g);
	workers_start(1);
	EXPECT_TRUE(poll_to_end(g));
	EXPECT_TRUE(has_size(g, 0, 512, 512));
	workers_stop();
	return true;
}

/* An ini for one game, which mustn't be outside of the pack. */
static bool test_game_ini(texture_replacer_t *r)
{
	static const char main_ini[] =
		"[options]\nhash = quick\n[games]\nGOOD = good.ini\nBAD = ../bad.ini\nNONE = none.ini\n"
		"[hashes]\nA0000001C000000110000001 = tex_a.png\nA0000002C000000210000002 = ../tex.png\n";
	static const char good_ini[] =
		"[options]\nhash = xxh64\n[hashes]\nA0000001C000000110000001 =\nA0000003C000000310000003 = tex_c.png\n";
	char error[256];

	EXPECT_TRUE(write_text("textures.ini", main_ini) && write_text("good.ini", good_ini));
	EXPECT_TRUE(load(r, "OTHER"));
	EXPECT_TRUE(find(r, A, 64, 64));
	EXPECT_TRUE(load(r, "GOOD"));
	EXPECT_TRUE(!find(r, A, 64, 64) && find(r, C, 64, 64));
	EXPECT_FALSE(texture_replacer_load(r, PACK, "BAD", error, sizeof(error)));
	EXPECT_TRUE(error[0] != 0);
	EXPECT_FALSE(texture_replacer_load(r, PACK, "NONE", error, sizeof(error)));
	EXPECT_TRUE(error[0] != 0 && !texture_replacer_enabled(r));
	return true;
}

static bool test_packs(texture_replacer_t *r, const pack_file_t *files, int count)
{
	int i;

	EXPECT_TRUE(delete_pack() && host_make_dir(PACK));
	for (i = 0; i < count; i++)
		EXPECT_TRUE(write_data(files[i].name, files[i].bytes.data, files[i].bytes.size));
	EXPECT_TRUE(load(r, ""));
	RET(test_lookups(r));

	/* Reloading the ini forgets what the old one said about each texture. */
	EXPECT_TRUE(texture_replacer_tracked(r) != 0);
	EXPECT_TRUE(load(r, ""));
	EXPECT_EQ_INT(texture_replacer_tracked(r), 0);

	/* The same from a ZIP file */
	EXPECT_TRUE(delete_pack() && host_make_dir(PACK) && write_bytes("textures.zip", make_zip(files, count)));
	EXPECT_TRUE(load(r, ""));
	RET(test_lookups(r));
	/* One without an INI file */
	EXPECT_TRUE(write_bytes("textures.zip", make_zip(files + 1, 1)));
	EXPECT_FALSE(load(r, ""));

	return test_types(r) && test_ignore_address(r) && test_game_ini(r);
}

bool TestTextureReplacer(void)
{
	static const char ini[] =
		"[options]\nhash = quick\nversion = 1\n\n"
		"[hashes]\n"
		"A0000001C000000110000001 = tex_a.png\n"
		"A0000002C000000210000002 = tex_b0.png\n"
		"A0000002C000000210000002_1 = tex_b1.png\n"
		"A0000003C000000310000003 = tex_c.png\n"
		"A0000004C000000410000004 =\n"
		"A0000005C000000510000005 = missing.png\n"
		"A0000006C000000610000006 = tex_a.png\n"
		"\n"
		"[hashranges]\nA0000003,512,512 = 256,256\nA0000006,64,64 = 32,32\n\n"
		"[filtering]\nA0000001C000000110000001 = nearest\n";
	pack_file_t files[5] = { { "textures.ini" }, { "tex_a.png" }, { "tex_b0.png" }, { "tex_b1.png" }, { "tex_c.png" } };
	texture_replacer_t *replacer = texture_replacer_new(REPLACED_HAS_BC123);
	bool ok;
	int i;

	EXPECT_TRUE(replacer);
	memset(&files[0].bytes, 0, sizeof(files[0].bytes));
	append(&files[0].bytes, ini, sizeof(ini) - 1);
	files[1].bytes = make_png(64, 64, 0xFF0000FF);
	files[2].bytes = make_png(64, 64, 0x00FF00FF);
	files[3].bytes = make_png(32, 32, 0x00FF0080);
	files[4].bytes = make_png(256, 256, 0x0000FFFF);
	ok = test_packs(replacer, files, 5);
	for (i = 0; i < 5; i++)
		free(files[i].bytes.data);
	texture_replacer_free(replacer);
	delete_pack();
	return ok;
}
