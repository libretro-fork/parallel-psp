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

#include <string.h>

#include "Common/LogC.h"
#include "Core/HLE/KernelObject.h"

/* Where the search for a free one starts, below are those of objects that are long gone. */
#define KERNEL_OBJECT_FIRST 0x10

static const kernel_type_t *const kernel_types[] = {
	&kernel_thread_type,
	&kernel_semaphore_type,
	&kernel_event_flag_type,
	&kernel_mbx_type,
	&kernel_vpl_type,
	&kernel_fpl_type,
	&kernel_msg_pipe_type,
	&kernel_callback_type,
	&kernel_thread_event_handler_type,
	&kernel_alarm_type,
	&kernel_vtimer_type,
	&kernel_mutex_type,
	&kernel_lwmutex_type,
	&kernel_tlspl_type,
	&kernel_module_type,
	&kernel_memory_type,
	&kernel_file_type,
	&kernel_dir_listing_type,
	&kernel_heap_type
};

KernelObject *kernel_object_pool[KERNEL_OBJECT_MAX];
static int next_index = KERNEL_OBJECT_FIRST;
static bool is_loading;

KernelObject *kernel_object_any(SceUID uid)
{
	if (uid < KERNEL_OBJECT_OFFSET || uid >= KERNEL_OBJECT_OFFSET + KERNEL_OBJECT_MAX)
		return NULL;
	return kernel_object_pool[uid - KERNEL_OBJECT_OFFSET];
}

KernelObject *kernel_object_get(SceUID uid, const kernel_type_t *type, u32 *error)
{
	KernelObject *o = kernel_object_any(uid);

	if (o && o->type == type)
	{
		*error = 0;
		return o;
	}
	if (o)
		WARN_LOG(LOG_sceKernel, "Kernel: Wrong object type for %d (%08x), was %s, should have been %s", uid, uid, o->type->name, type->name);
	*error = type->missing;
	return NULL;
}

SceUID kernel_object_add(KernelObject *o, const kernel_type_t *type)
{
	int i = KERNEL_OBJECT_FIRST;

	o->type = type;
	if (next_index >= KERNEL_OBJECT_FIRST && next_index < KERNEL_OBJECT_MAX)
		i = next_index++;
	for (; i < KERNEL_OBJECT_MAX; i++)
	{
		if (!kernel_object_pool[i])
		{
			kernel_object_pool[i] = o;
			o->uid                = i + KERNEL_OBJECT_OFFSET;
			return o->uid;
		}
	}
	ERROR_LOG(LOG_sceKernel, "Unable to allocate kernel object, too many objects slots in use.");
	return 0;
}

u32 kernel_object_destroy(SceUID uid, const kernel_type_t *type)
{
	u32 error;
	KernelObject *o = kernel_object_get(uid, type, &error);

	if (o)
	{
		kernel_object_pool[uid - KERNEL_OBJECT_OFFSET] = NULL;
		type->destroy(o);
	}
	return error;
}

KernelObject *kernel_object_next(const KernelObject *o, const kernel_type_t *type)
{
	int i;

	for (i = o ? o->uid - KERNEL_OBJECT_OFFSET + 1 : 0; i < KERNEL_OBJECT_MAX; i++)
	{
		if (kernel_object_pool[i] && kernel_object_pool[i]->type == type)
			return kernel_object_pool[i];
	}
	return NULL;
}

int kernel_object_list(int id, SceUID *uids, int count)
{
	int total = 0;
	int i;

	for (i = 0; i < KERNEL_OBJECT_MAX; i++)
	{
		const KernelObject *o = kernel_object_pool[i];

		if (!o || o->type->id != id)
			continue;
		if (total < count)
			uids[total] = o->uid;
		total++;
	}
	return total;
}

int kernel_object_count(void)
{
	int count = 0;
	int i;

	for (i = 0; i < KERNEL_OBJECT_MAX; i++)
	{
		if (kernel_object_pool[i])
			count++;
	}
	return count;
}

void kernel_object_clear(void)
{
	int i;

	for (i = 0; i < KERNEL_OBJECT_MAX; i++)
	{
		KernelObject *o = kernel_object_pool[i];

		if (!o)
			continue;
		kernel_object_pool[i] = NULL;
		o->type->destroy(o);
	}
	next_index = KERNEL_OBJECT_FIRST;
}

bool kernel_object_is_loading(void)
{
	return is_loading;
}

static const kernel_type_t *kernel_type_find(int id)
{
	size_t i;

	if (id == SCE_KERNEL_TMID_Tlspl_v0)
		id = SCE_KERNEL_TMID_Tlspl;
	for (i = 0; i < sizeof(kernel_types) / sizeof(kernel_types[0]); i++)
	{
		if (kernel_types[i]->id == id)
			return kernel_types[i];
	}
	return NULL;
}

void kernel_object_do_state(PointerWrap *p)
{
	const bool loading = state_loading(p);
	static u8 occupied[KERNEL_OBJECT_MAX];
	int count = KERNEL_OBJECT_MAX;
	int i;

	if (!state_section(p, "KernelObjectPool", 1, 1))
		return;

	STATE_DO(p, count);
	if (count != KERNEL_OBJECT_MAX)
	{
		state_fail(p);
		ERROR_LOG(LOG_sceKernel, "Unable to load state: different kernel object storage.");
		return;
	}

	if (loading)
	{
		is_loading = true;
		kernel_object_clear();
		is_loading = false;
		memset(occupied, 0, sizeof(occupied));
	}
	else
	{
		for (i = 0; i < KERNEL_OBJECT_MAX; i++)
			occupied[i] = kernel_object_pool[i] != NULL;
	}
	STATE_DO(p, next_index);
	STATE_DO(p, occupied);

	for (i = 0; i < KERNEL_OBJECT_MAX; i++)
	{
		KernelObject *o = kernel_object_pool[i];
		int id          = o ? o->type->id : 0;

		if (!occupied[i])
			continue;
		STATE_DO(p, id);
		if (loading)
		{
			const kernel_type_t *type = kernel_type_find(id);

			/* What follows can't be read without knowing what it is. */
			o = type ? type->create() : NULL;
			if (!o)
			{
				ERROR_LOG(LOG_SaveState, "Unable to load state: could not find object type %d.", id);
				state_fail(p);
				return;
			}
			o->type               = type;
			o->uid                = i + KERNEL_OBJECT_OFFSET;
			kernel_object_pool[i] = o;
		}
		o->type->do_state(p, o);
		if (state_failed(p))
			return;
	}
	state_section_end(p, "KernelObjectPool");
}
