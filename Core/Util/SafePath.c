#include "Core/Util/SafePath.h"

#define IS_SEPARATOR(c) ((c) == '/' || (c) == '\\')

bool path_has_parent(const char *path, size_t len)
{
	size_t start = 0;
	size_t i;

	for (i = 0; i <= len; i++)
	{
		if (i < len && !IS_SEPARATOR(path[i]))
			continue;
		if (i - start == 2 && path[start] == '.' && path[start + 1] == '.')
			return true;
		start = i + 1;
	}
	return false;
}

bool path_has_separator(const char *path, size_t len)
{
	size_t i;

	for (i = 0; i < len; i++)
		if (IS_SEPARATOR(path[i]))
			return true;
	return (len == 1 && path[0] == '.') || (len == 2 && path[0] == '.' && path[1] == '.');
}

bool path_is_safe_name(const char *name, size_t len)
{
	size_t i;

	/* The trailing dot check also catches "." and "..". */
	if (len == 0 || name[len - 1] == ' ' || name[len - 1] == '.')
		return false;
	for (i = 0; i < len; i++)
	{
		const unsigned char c = (unsigned char)name[i];

		if (c < 0x20 || c == 0x7F || c == ':' || IS_SEPARATOR(c))
			return false;
	}
	return true;
}
