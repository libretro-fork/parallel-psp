#include <string.h>

#include "Core/Loaders.h"
#include "Core/Util/SafePath.h"

#include "unittest/UnitTest.h"

/* A string and how long it is */
#define TEXT(s) s, sizeof(s) - 1

static bool TestHasParentDirComponent(void)
{
	EXPECT_TRUE(path_has_parent(TEXT("../../evil.txt")));
	EXPECT_TRUE(path_has_parent(TEXT("game/../../evil.txt")));
	EXPECT_TRUE(path_has_parent(TEXT("..")));
	EXPECT_TRUE(path_has_parent(TEXT("sub/..")));
	EXPECT_TRUE(path_has_parent(TEXT("..\\evil.txt")));
	EXPECT_TRUE(path_has_parent(TEXT("a/b/../..")));
	EXPECT_FALSE(path_has_parent(TEXT("normal.txt")));
	EXPECT_FALSE(path_has_parent(TEXT("game/evil.txt")));
	EXPECT_FALSE(path_has_parent(TEXT("a.b/c.d")));
	EXPECT_FALSE(path_has_parent(TEXT("")));
	EXPECT_FALSE(path_has_parent(TEXT("/absolute/path.txt")));
	return true;
}

static bool TestIsSafePathComponent(void)
{
	EXPECT_TRUE(path_is_safe_name(TEXT("ULUS10041")));
	EXPECT_TRUE(path_is_safe_name(TEXT("NPJH-50465")));
	EXPECT_TRUE(path_is_safe_name(TEXT("a.b")));
	EXPECT_TRUE(path_is_safe_name(TEXT("My Game")));
	EXPECT_FALSE(path_is_safe_name(TEXT("")));
	EXPECT_FALSE(path_is_safe_name(TEXT(".")));
	EXPECT_FALSE(path_is_safe_name(TEXT("..")));
	EXPECT_FALSE(path_is_safe_name(TEXT("...")));
	EXPECT_FALSE(path_is_safe_name(TEXT(".. ")));
	EXPECT_FALSE(path_is_safe_name(TEXT("../ULUS10041")));
	EXPECT_FALSE(path_is_safe_name(TEXT("..\\ULUS10041")));
	EXPECT_FALSE(path_is_safe_name(TEXT("C:")));
	EXPECT_FALSE(path_is_safe_name(TEXT("ULUS10041:stream")));
	EXPECT_FALSE(path_is_safe_name(TEXT("ULUS\0/..")));
	EXPECT_FALSE(path_is_safe_name(TEXT("ULUS\n10041")));
	return true;
}

bool TestZipSlip(void)
{
	return TestHasParentDirComponent() && TestIsSafePathComponent();
}
