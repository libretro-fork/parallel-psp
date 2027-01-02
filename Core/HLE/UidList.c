#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/HLE/UidList.h"

void uid_list_free(uid_list_t *list)
{
	pool_free(list->ids);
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
		ids = (SceUID *)pool_resize(list->ids, capacity * sizeof(*ids));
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

int uid_pairs_find(const uid_list_t *list, SceUID key)
{
	int from = 0;
	int to   = list->count / 2;

	while (from < to)
	{
		const int middle = (from + to) / 2;

		if (list->ids[middle * 2] < key)
			from = middle + 1;
		else
			to = middle;
	}
	return from * 2;
}

bool uid_pairs_is(const uid_list_t *list, int i, SceUID key)
{
	return i < list->count && list->ids[i] == key;
}

void uid_pairs_add(uid_list_t *list, SceUID key, SceUID id)
{
	int i = uid_pairs_find(list, key);

	while (uid_pairs_is(list, i, key))
		i += 2;
	if (!uid_list_resize(list, list->count + 2))
		return;
	memmove(&list->ids[i + 2], &list->ids[i], (list->count - 2 - i) * sizeof(*list->ids));
	list->ids[i]     = key;
	list->ids[i + 1] = id;
}

void uid_pairs_remove_at(uid_list_t *list, int i)
{
	uid_list_remove_at(list, i + 1);
	uid_list_remove_at(list, i);
}
