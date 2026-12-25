#include <cstring>
#include <string>

#include <encodings/crc32.h>

#include "Common/File/FileUtil.h"
#include "Common/File/Path.h"
#include "Common/File/VFS/ZipFileReader.h"
#include "Core/Loaders.h"
#include "Core/Util/SafePath.h"

#include "UnitTest.h"

static bool TestHasParentDirComponent() {
	EXPECT_TRUE(path_has_parent("../../evil.txt", strlen("../../evil.txt")));
	EXPECT_TRUE(path_has_parent("game/../../evil.txt", strlen("game/../../evil.txt")));
	EXPECT_TRUE(path_has_parent("..", strlen("..")));
	EXPECT_TRUE(path_has_parent("sub/..", strlen("sub/..")));
	EXPECT_TRUE(path_has_parent("..\\evil.txt", strlen("..\\evil.txt")));
	EXPECT_TRUE(path_has_parent("a/b/../..", strlen("a/b/../..")));
	EXPECT_FALSE(path_has_parent("normal.txt", strlen("normal.txt")));
	EXPECT_FALSE(path_has_parent("game/evil.txt", strlen("game/evil.txt")));
	EXPECT_FALSE(path_has_parent("a.b/c.d", strlen("a.b/c.d")));
	EXPECT_FALSE(path_has_parent("", strlen("")));
	EXPECT_FALSE(path_has_parent("/absolute/path.txt", strlen("/absolute/path.txt")));
	return true;
}

// Creates a zip archive at the given path with one stored entry of the given name.
static void Put16(std::string &s, uint32_t v) { s += (char)(v & 0xFF); s += (char)((v >> 8) & 0xFF); }
static void Put32(std::string &s, uint32_t v) { Put16(s, v & 0xFFFF); Put16(s, v >> 16); }

static bool TestIsSafePathComponent() {
	EXPECT_TRUE(path_is_safe_name("ULUS10041", strlen("ULUS10041")));
	EXPECT_TRUE(path_is_safe_name("NPJH-50465", strlen("NPJH-50465")));
	EXPECT_TRUE(path_is_safe_name("a.b", strlen("a.b")));
	EXPECT_TRUE(path_is_safe_name("My Game", strlen("My Game")));
	EXPECT_FALSE(path_is_safe_name("", strlen("")));
	EXPECT_FALSE(path_is_safe_name(".", strlen(".")));
	EXPECT_FALSE(path_is_safe_name("..", strlen("..")));
	EXPECT_FALSE(path_is_safe_name("...", strlen("...")));
	EXPECT_FALSE(path_is_safe_name(".. ", strlen(".. ")));
	EXPECT_FALSE(path_is_safe_name("../ULUS10041", strlen("../ULUS10041")));
	EXPECT_FALSE(path_is_safe_name("..\\ULUS10041", strlen("..\\ULUS10041")));
	EXPECT_FALSE(path_is_safe_name("C:", strlen("C:")));
	EXPECT_FALSE(path_is_safe_name("ULUS10041:stream", strlen("ULUS10041:stream")));
	EXPECT_FALSE(path_is_safe_name("ULUS\0/..", 8));
	EXPECT_FALSE(path_is_safe_name("ULUS\n10041", strlen("ULUS\n10041")));
	return true;
}

bool TestZipSlip() {
	if (!TestHasParentDirComponent())
		return false;
	if (!TestIsSafePathComponent())
		return false;
	return true;
}
