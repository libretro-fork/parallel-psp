#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <encodings/crc32.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "Common/Data/Format/PNGLoad.h"
#include "Common/File/HostFile.h"
#include "Common/Log.h"
#include "Common/Thread/Workers.h"
#include "Core/Config.h"
#include "GPU/Common/TextureReplacer.h"

#include "UnitTest.h"

extern const uint8_t ktx2Etc1s[418];
extern const uint8_t ktx2Uastc[4368];

static const char *const PACK = "unittest_texture_pack";

// The fake hashes in textures.ini are designed to be readable: the address
// part starts with A, the CLUT hash with C, and the contents hash with 1.
static const u64 KEY_A = 0xA0000001C0000001ULL;  // addr 0xA0000001, clut 0xC0000001
static const u32 HASH_A = 0x10000001;
static const u64 KEY_B = 0xA0000002C0000002ULL;  // two mip levels
static const u32 HASH_B = 0x10000002;
static const u64 KEY_C = 0xA0000003C0000003ULL;  // hashrange
static const u32 HASH_C = 0x10000003;
static const u64 KEY_D = 0xA0000004C0000004ULL;  // ignored (empty filename)
static const u32 HASH_D = 0x10000004;
static const u64 KEY_E = 0xA0000005C0000005ULL;  // file missing
static const u32 HASH_E = 0x10000005;
static const u64 KEY_F = 0xA0000006C0000006ULL;  // same file as A, own hashrange
static const u32 HASH_F = 0x10000006;
static const u64 KEY_G = 0xA0000007C0000007ULL;  // ignoreAddress pack, hashrange
static const u32 HASH_G = 0x10000007;

static bool Write(const char *name, const void *data, size_t size) {
	return filestream_write_file((std::string(PACK) + "/" + name).c_str(), data, (int64_t)size);
}

static bool DeletePack() {
	char path[HOST_PATH_SIZE];
	snprintf(path, sizeof(path), "%s", PACK);
	host_delete_dir(path, sizeof(path));
	return !path_is_valid(PACK);
}

// Until the worker is done with it.
static bool PollToEnd(replaced_texture_t *texture) {
	while (!replaced_texture_poll(texture, 1)) {
		if (replaced_texture_state(texture) == REPLACEMENT_UNLOADED)
			return false;
	}
	return true;
}

static std::string TestPNG(int w, int h, u32 color) {
	std::vector<u8> buf((size_t)w * h * 4);
	for (int i = 0; i < w * h; i++) {
		buf[i * 4] = (color >> 24) & 0xFF;
		buf[i * 4 + 1] = (color >> 16) & 0xFF;
		buf[i * 4 + 2] = (color >> 8) & 0xFF;
		buf[i * 4 + 3] = color & 0xFF;
	}
	size_t size = 0;
	u8 *png = pngEncode(buf.data(), w, h, 4, &size);
	std::string file((const char *)png, size);
	free(png);
	return file;
}

static void Put32(std::string &s, u32 value) {
	s.append((const char *)&value, 4);
}

// BC1, a level after the other, with their number in all bytes. cut is what is missing from the end.
static std::string TestDDS(int w, int h, int levels, int cut) {
	u32 header[32]{};
	memcpy(header, "DDS ", 4);
	header[1] = 124;
	header[3] = h;
	header[4] = w;
	header[7] = levels;
	header[20] = 4;
	memcpy(&header[21], "DXT1", 4);
	std::string file((const char *)header, sizeof(header));
	for (int i = 0; i < levels; i++) {
		file.append((size_t)((w + 3) / 4) * ((h + 3) / 4) * 8, (char)(i + 1));
		w = w > 1 ? w / 2 : 1;
		h = h > 1 ? h / 2 : 1;
	}
	return file.substr(0, file.size() - cut);
}

// Its members are stored.
static std::string TestZIP(const std::vector<std::pair<std::string, std::string>> &files) {
	std::string zip, directory;
	for (const auto &file : files) {
		std::string common;
		Put32(common, 0);  // flags, method
		Put32(common, 0);  // time
		Put32(common, encoding_crc32(0, (const u8 *)file.second.data(), file.second.size()));
		Put32(common, (u32)file.second.size());
		Put32(common, (u32)file.second.size());
		Put32(common, (u32)file.first.size());
		const u32 at = (u32)zip.size();
		zip += std::string("PK\3\4\x14\0", 6) + common + file.first + file.second;
		directory += std::string("PK\1\2\x14\0\x14\0", 8) + common + std::string(10, '\0');
		Put32(directory, at);
		directory += file.first;
	}
	const u32 at = (u32)zip.size();
	zip += directory + std::string("PK\5\6\0\0\0\0", 8);
	Put32(zip, (u32)files.size() * 0x10001);
	Put32(zip, (u32)directory.size());
	Put32(zip, at);
	return zip + std::string(2, '\0');
}

static std::vector<std::pair<std::string, std::string>> TestPack() {
	static const char *iniContent =
		"[options]\n"
		"hash = quick\n"
		"version = 1\n"
		"\n"
		"[hashes]\n"
		"A0000001C000000110000001 = tex_a.png\n"
		"A0000002C000000210000002 = tex_b0.png\n"
		"A0000002C000000210000002_1 = tex_b1.png\n"
		"A0000003C000000310000003 = tex_c.png\n"
		"A0000004C000000410000004 =\n"
		"A0000005C000000510000005 = missing.png\n"
		"A0000006C000000610000006 = tex_a.png\n"
		"\n"
		"[hashranges]\n"
		"A0000003,512,512 = 256,256\n"
		"A0000006,64,64 = 32,32\n"
		"\n"
		"[filtering]\n"
		"A0000001C000000110000001 = nearest\n";

	return {
		{ "textures.ini", iniContent },
		{ "tex_a.png", TestPNG(64, 64, 0xFF0000FF) },
		{ "tex_b0.png", TestPNG(64, 64, 0x00FF00FF) },
		{ "tex_b1.png", TestPNG(32, 32, 0x00FF0080) },
		{ "tex_c.png", TestPNG(256, 256, 0x0000FFFF) },
	};
}

static replaced_texture_t *Find(texture_replacer_t *r, u64 key, u32 hash, int size) {
	return texture_replacer_find(r, key, hash, size, size);
}

static bool HasSize(const replaced_texture_t *t, int level, int w, int h) {
	return t->levels[level].full_width == w && t->levels[level].full_height == h;
}

static bool TestLookups(texture_replacer_t *replacer) {
	// Key A: single mip, found.
	replaced_texture_t *texA = Find(replacer, KEY_A, HASH_A, 64);
	// Key B: two mip levels, found.
	replaced_texture_t *texB = Find(replacer, KEY_B, HASH_B, 64);
	// Key C: found via hashrange.
	replaced_texture_t *texC = Find(replacer, KEY_C, HASH_C, 512);
	// Key D: explicitly ignored (empty filename).
	EXPECT_TRUE(Find(replacer, KEY_D, HASH_D, 16) == nullptr);
	// Key E: file missing, still creates a texture object (loads as NOT_FOUND).
	replaced_texture_t *texE = Find(replacer, KEY_E, HASH_E, 16);
	// Key F: the same file as A, but its own hashrange and no filtering, so it can't share A's texture.
	replaced_texture_t *texF = Find(replacer, KEY_F, HASH_F, 64);
	EXPECT_TRUE(texA && texB && texC && texE && texF && texF != texA);
	EXPECT_TRUE(Find(replacer, KEY_A, HASH_A, 64) == texA);
	// Unknown key: not in the ini at all.
	EXPECT_TRUE(Find(replacer, 0x2000000020000000ULL, 0x20000000, 16) == nullptr);

	// Load the actual textures using the workers.
	workers_start(1);

	// Key A: 64x64 single level, nearest filtering.
	EXPECT_TRUE(PollToEnd(texA));
	EXPECT_EQ_INT(texA->level_count, 1);
	EXPECT_TRUE(HasSize(texA, 0, 64, 64));
	EXPECT_EQ_INT(texA->filter, TEX_FILTER_FORCE_NEAREST);
	EXPECT_TRUE(texA->solid);

	// Key B: two mip levels, 64x64 and 32x32, and one of them isn't solid.
	EXPECT_TRUE(PollToEnd(texB));
	EXPECT_EQ_INT(texB->level_count, 2);
	EXPECT_TRUE(HasSize(texB, 0, 64, 64) && HasSize(texB, 1, 32, 32));
	EXPECT_FALSE(texB->solid);

	// Key C: hashrange maps 512x512 -> 256x256, upscaled back to 512x512.
	EXPECT_TRUE(PollToEnd(texC));
	EXPECT_EQ_INT(texC->level_count, 1);
	EXPECT_TRUE(HasSize(texC, 0, 512, 512));
	// The rest of it is black.
	const int pitch = 512 * 4 + 16;
	std::vector<u8> copy((size_t)pitch * 512, 0xAA);
	EXPECT_TRUE(replaced_texture_copy(texC, 0, copy.data(), pitch));
	EXPECT_EQ_HEX(*(const u32 *)&copy[pitch * 255 + 255 * 4], 0xFFFF0000);
	EXPECT_EQ_HEX(*(const u32 *)&copy[pitch * 255 + 256 * 4], 0);
	EXPECT_EQ_HEX(*(const u32 *)&copy[pitch * 511 + 511 * 4], 0);
	EXPECT_EQ_HEX(*(const u32 *)&copy[pitch * 511 + 512 * 4], 0xAAAAAAAA);

	// Key F: hashrange maps 64x64 -> 32x32, so the 64x64 image covers 128x128.
	EXPECT_TRUE(PollToEnd(texF));
	EXPECT_TRUE(HasSize(texF, 0, 128, 128));
	EXPECT_EQ_INT(texF->filter, 0);

	// Key E: missing file should end up NOT_FOUND.
	EXPECT_TRUE(PollToEnd(texE));
	EXPECT_TRUE(replaced_texture_state(texE) == REPLACEMENT_NOT_FOUND);

	workers_stop();
	return true;
}

// The other types of files, which are found by their names.
static bool TestTypes(texture_replacer_t *r) {
	const std::string dds = TestDDS(64, 32, 3, 0), cut = TestDDS(64, 32, 3, 100);
	EXPECT_TRUE(DeletePack() && host_make_dir(PACK));
	EXPECT_TRUE(Write("A0000001C000000110000001.dds", dds.data(), dds.size()));
	EXPECT_TRUE(Write("A0000002C000000210000002.DDS", cut.data(), cut.size()));
	EXPECT_TRUE(Write("A0000003C000000310000003.ktx2", ktx2Etc1s, sizeof(ktx2Etc1s)));
	EXPECT_TRUE(Write("A0000004C000000410000004.ktx2", ktx2Uastc, sizeof(ktx2Uastc)));
	EXPECT_TRUE(Write("A0000005C000000510000005.ktx2", ktx2Uastc, sizeof(ktx2Uastc) / 2));
	EXPECT_TRUE(Write("A0000006C000000610000006.png", "\x89PNG", 4));
	EXPECT_TRUE(Write("A0000007C000000710000007.txt", "no", 2));
	char error[256];
	EXPECT_TRUE(texture_replacer_load(r, PACK, "", error, sizeof(error)));

	workers_start(1);
	replaced_texture_t *t = texture_replacer_find(r, KEY_A, HASH_A, 64, 32);
	EXPECT_TRUE(t && PollToEnd(t));
	EXPECT_TRUE(t->level_count == 3 && t->format == REPLACED_BC1 && HasSize(t, 2, 16, 8));
	EXPECT_TRUE(t->levels[2].data[0] == 3 && t->levels[2].size == 4 * 2 * 8);
	std::vector<u8> copy(64 * 32 / 2);
	EXPECT_TRUE(replaced_texture_copy(t, 0, copy.data(), 0));
	EXPECT_TRUE(copy == std::vector<u8>(64 * 32 / 2, 1));

	// It ends in the second level, and the third isn't there.
	t = texture_replacer_find(r, KEY_B, HASH_B, 64, 32);
	EXPECT_TRUE(t && PollToEnd(t));
	EXPECT_EQ_INT(t->level_count, 2);
	EXPECT_TRUE(t->levels[1].data[0] == 2 && t->levels[1].data[t->levels[1].size - 1] == 0);

	t = Find(r, KEY_C, HASH_C, 64);
	EXPECT_TRUE(t && PollToEnd(t));
	EXPECT_TRUE(t->level_count == 1 && t->format == REPLACED_BC1 && t->solid && HasSize(t, 0, 64, 64));
	// There is no BC7.
	t = Find(r, KEY_D, HASH_D, 64);
	EXPECT_TRUE(t && PollToEnd(t));
	EXPECT_TRUE(t->level_count == 1 && t->format == REPLACED_RGBA8 && !t->solid && t->levels[0].size == 64 * 64 * 4);
	// Damaged
	t = Find(r, KEY_E, HASH_E, 64);
	EXPECT_TRUE(t && PollToEnd(t) && replaced_texture_state(t) == REPLACEMENT_NOT_FOUND);
	t = Find(r, KEY_F, HASH_F, 64);
	EXPECT_TRUE(t && PollToEnd(t) && replaced_texture_state(t) == REPLACEMENT_NOT_FOUND);
	EXPECT_TRUE(Find(r, KEY_G, HASH_G, 64) == nullptr);
	workers_stop();
	return true;
}

// ignoreAddress matches files without the address, but hash ranges still apply per address.
static bool TestIgnoreAddress(texture_replacer_t *r) {
	static const char *iniContent =
		"[options]\n"
		"hash = xxh32\n"
		"ignoreAddress = true\n"
		"version = 1\n"
		"\n"
		"[hashes]\n"
		"00000000C000000710000007 = tex_c.png\n"
		"\n"
		"[hashranges]\n"
		"A0000007,512,512 = 256,256\n";
	const std::string png = TestPNG(256, 256, 0x0000FFFF);
	EXPECT_TRUE(Write("textures.ini", iniContent, strlen(iniContent)) && Write("tex_c.png", png.data(), png.size()));
	char error[256];
	EXPECT_TRUE(texture_replacer_load(r, PACK, "", error, sizeof(error)));

	replaced_texture_t *texG = Find(r, KEY_G, HASH_G, 512);
	EXPECT_TRUE(texG != nullptr);
	EXPECT_TRUE(Find(r, KEY_G, HASH_G, 512) == texG);
	workers_start(1);
	EXPECT_TRUE(PollToEnd(texG));
	EXPECT_TRUE(HasSize(texG, 0, 512, 512));
	workers_stop();
	return true;
}

// An ini for one game, which mustn't be outside of the pack.
static bool TestGameIni(texture_replacer_t *r) {
	static const char *mainIni = "[options]\nhash = quick\n[games]\nGOOD = good.ini\nBAD = ../bad.ini\nNONE = none.ini\n"
		"[hashes]\nA0000001C000000110000001 = tex_a.png\nA0000002C000000210000002 = ../tex.png\n";
	static const char *goodIni = "[options]\nhash = xxh64\n[hashes]\nA0000001C000000110000001 =\nA0000003C000000310000003 = tex_c.png\n";
	EXPECT_TRUE(Write("textures.ini", mainIni, strlen(mainIni)) && Write("good.ini", goodIni, strlen(goodIni)));
	char error[256];
	EXPECT_TRUE(texture_replacer_load(r, PACK, "OTHER", error, sizeof(error)));
	EXPECT_TRUE(Find(r, KEY_A, HASH_A, 64) != nullptr);
	EXPECT_TRUE(texture_replacer_load(r, PACK, "GOOD", error, sizeof(error)));
	EXPECT_TRUE(Find(r, KEY_A, HASH_A, 64) == nullptr && Find(r, KEY_C, HASH_C, 64) != nullptr);
	EXPECT_FALSE(texture_replacer_load(r, PACK, "BAD", error, sizeof(error)));
	EXPECT_TRUE(error[0] != 0);
	EXPECT_FALSE(texture_replacer_load(r, PACK, "NONE", error, sizeof(error)));
	EXPECT_TRUE(error[0] != 0 && !texture_replacer_enabled(r));
	return true;
}

static bool TestAll(texture_replacer_t *r) {
	const auto files = TestPack();
	EXPECT_TRUE(DeletePack() && host_make_dir(PACK));
	for (const auto &file : files)
		EXPECT_TRUE(Write(file.first.c_str(), file.second.data(), file.second.size()));
	char error[256];
	EXPECT_TRUE(texture_replacer_load(r, PACK, "", error, sizeof(error)));
	if (!TestLookups(r))
		return false;

	// Reloading the ini forgets what the old one said about each texture.
	EXPECT_TRUE(texture_replacer_tracked(r) != 0);
	EXPECT_TRUE(texture_replacer_load(r, PACK, "", error, sizeof(error)));
	EXPECT_EQ_INT(texture_replacer_tracked(r), 0);

	// The same from a ZIP file
	const std::string zip = TestZIP(files);
	EXPECT_TRUE(DeletePack() && host_make_dir(PACK) && Write("textures.zip", zip.data(), zip.size()));
	EXPECT_TRUE(texture_replacer_load(r, PACK, "", error, sizeof(error)));
	if (!TestLookups(r))
		return false;
	const std::string noIni = TestZIP({ files[1] });
	EXPECT_TRUE(Write("textures.zip", noIni.data(), noIni.size()));
	EXPECT_FALSE(texture_replacer_load(r, PACK, "", error, sizeof(error)));

	return TestTypes(r) && TestIgnoreAddress(r) && TestGameIni(r);
}

bool TestTextureReplacer() {
	texture_replacer_t *replacer = texture_replacer_new(REPLACED_HAS_BC123);
	const bool ok = replacer && TestAll(replacer);
	texture_replacer_free(replacer);
	DeletePack();
	return ok;
}
