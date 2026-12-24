#include <stdlib.h>
#include <string.h>

#include "Core/HLE/UidList.h"

void uid_list_free(uid_list_t *list)
{
	free(list->ids);
	memset(list, 0, sizeof(*list));
}

bool uid_list_resize(uid_list_t *list, int count)
{
	if (count > list->capacity)
	{
		int capacity = list->capacity ? list->capacity : 8;
		SceUID *ids;

		while (capacity < count)
			capacity *= 2;
		ids = (SceUID *)realloc(list->ids, capacity * sizeof(*ids));
		if (!ids)
			return false;
		list->ids      = ids;
		list->capacity = capacity;
	}
	if (count > list->count)
		memset(&list->ids[list->count], 0, (count - list->count) * sizeof(*list->ids));
	list->count = count;
	return true;
}

void uid_list_add(uid_list_t *list, SceUID id)
{
	if (uid_list_resize(list, list->count + 1))
		list->ids[list->count - 1] = id;
}

void uid_list_remove_at(uid_list_t *list, int i)
{
	list->count--;
	memmove(&list->ids[i], &list->ids[i + 1], (list->count - i) * sizeof(*list->ids));
}

int uid_list_find(const uid_list_t *list, SceUID id)
{
	int i;

	for (i = 0; i < list->count; i++)
	{
		if (list->ids[i] == id)
			return i;
	}
	return -1;
}

void uid_list_do_state(PointerWrap *p, uid_list_t *list)
{
	const int count = state_count(p, list->count, sizeof(*list->ids));

	if (!uid_list_resize(list, count))
	{
		state_fail(p);
		return;
	}
	if (count > 0)
		state_do(p, list->ids, count * sizeof(*list->ids));
}
