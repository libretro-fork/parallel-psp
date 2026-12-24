/* A list of SceUIDs, in save states as the C++ containers were: the number, and each of them. */

#pragma once

#include <boolean.h>

#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/KernelObject.h"

typedef struct
{
	SceUID *ids;
	int count;
	int capacity;
} uid_list_t;

#ifdef __cplusplus
extern "C" {
#endif

void uid_list_free(uid_list_t *list);
/* That many, and the new ones are 0. False if there is no memory for them. */
bool uid_list_resize(uid_list_t *list, int count);
void uid_list_add(uid_list_t *list, SceUID id);
void uid_list_remove_at(uid_list_t *list, int i);
/* The index of the first, or -1. */
int uid_list_find(const uid_list_t *list, SceUID id);
void uid_list_do_state(PointerWrap *p, uid_list_t *list);

#ifdef __cplusplus
}
#endif
