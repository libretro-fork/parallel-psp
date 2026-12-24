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

/* What a SceUID stands for: threads, semaphores, open files and so on. An object is a struct that
 * starts with a KernelObject; what can be done with it whatever it is, is in its kernel_type_t. */

#pragma once

#include <stddef.h>
#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"

/* These are in save states, and those up to 0x1000 are what games get to see. */
enum TMIDType {
	SCE_KERNEL_TMID_Thread             = 1,
	SCE_KERNEL_TMID_Semaphore          = 2,
	SCE_KERNEL_TMID_EventFlag          = 3,
	SCE_KERNEL_TMID_Mbox               = 4,
	SCE_KERNEL_TMID_Vpl                = 5,
	SCE_KERNEL_TMID_Fpl                = 6,
	SCE_KERNEL_TMID_Mpipe              = 7,
	SCE_KERNEL_TMID_Callback           = 8,
	SCE_KERNEL_TMID_ThreadEventHandler = 9,
	SCE_KERNEL_TMID_Alarm              = 10,
	SCE_KERNEL_TMID_VTimer             = 11,
	SCE_KERNEL_TMID_Mutex              = 12,
	SCE_KERNEL_TMID_LwMutex            = 13,
	SCE_KERNEL_TMID_Tlspl              = 14,
	SCE_KERNEL_TMID_SleepThread        = 64,
	SCE_KERNEL_TMID_DelayThread        = 65,
	SCE_KERNEL_TMID_SuspendThread      = 66,
	SCE_KERNEL_TMID_DormantThread      = 67,
	/* This is kept for old savestates.  Not the real value. */
	SCE_KERNEL_TMID_Tlspl_v0           = 0x1001,

	/* Not official, but need ids for save states. */
	PPSSPP_KERNEL_TMID_Module          = 0x100001,
	PPSSPP_KERNEL_TMID_PMB             = 0x100002,
	PPSSPP_KERNEL_TMID_File            = 0x100003,
	PPSSPP_KERNEL_TMID_DirList         = 0x100004,
	PPSSPP_KERNEL_TMID_Heap            = 0x100005
};

typedef int SceUID;

#define KERNELOBJECT_MAX_NAME_LENGTH 31

typedef struct KernelObject KernelObject;

typedef struct
{
	int id;                /* TMIDType */
	const char *name;
	u32 missing;           /* the error for a SceUID that is not one of these */
	KernelObject *(*create)(void);    /* empty, for a state to be loaded into */
	void (*destroy)(KernelObject *o);
	void (*do_state)(PointerWrap *p, KernelObject *o);
} kernel_type_t;

struct KernelObject
{
	const kernel_type_t *type;
	SceUID uid;
#ifdef __cplusplus
	SceUID GetUID() const { return uid; }
#endif
};

enum {
	KERNEL_OBJECT_MAX    = 4096,
	KERNEL_OBJECT_OFFSET = 0x100    /* the SceUID of the first */
};

#ifdef __cplusplus
extern "C" {
#endif

/* NULL where there is none. */
extern KernelObject *kernel_object_pool[KERNEL_OBJECT_MAX];

/* Gives it a SceUID, and is the owner from then on. 0 if there are too many. */
SceUID kernel_object_add(KernelObject *o, const kernel_type_t *type);
/* The missing error, or 0. */
u32 kernel_object_destroy(SceUID uid, const kernel_type_t *type);
/* NULL, with an error, if it isn't there or not of this type. */
KernelObject *kernel_object_get(SceUID uid, const kernel_type_t *type, u32 *error);
/* Whatever it is, or NULL. */
KernelObject *kernel_object_any(SceUID uid);
static INLINE bool kernel_object_is(SceUID uid, const kernel_type_t *type)
{
	const KernelObject *o = kernel_object_any(uid);

	return o && o->type == type;
}
/* The next one of this type after the given one, or the first after NULL. */
KernelObject *kernel_object_next(const KernelObject *o, const kernel_type_t *type);
/* Writes the SceUIDs of that type, as many as fit. Returns how many there are. */
int kernel_object_list(int id, SceUID *uids, int count);
int kernel_object_count(void);
void kernel_object_clear(void);
void kernel_object_do_state(PointerWrap *p);

extern const kernel_type_t kernel_thread_type;
extern const kernel_type_t kernel_semaphore_type;
extern const kernel_type_t kernel_event_flag_type;
extern const kernel_type_t kernel_mbx_type;
extern const kernel_type_t kernel_vpl_type;
extern const kernel_type_t kernel_fpl_type;
extern const kernel_type_t kernel_msg_pipe_type;
extern const kernel_type_t kernel_callback_type;
extern const kernel_type_t kernel_thread_event_handler_type;
extern const kernel_type_t kernel_alarm_type;
extern const kernel_type_t kernel_vtimer_type;
extern const kernel_type_t kernel_mutex_type;
extern const kernel_type_t kernel_lwmutex_type;
extern const kernel_type_t kernel_tlspl_type;
extern const kernel_type_t kernel_module_type;
extern const kernel_type_t kernel_memory_type;
extern const kernel_type_t kernel_file_type;
extern const kernel_type_t kernel_dir_listing_type;
extern const kernel_type_t kernel_heap_type;

#ifdef __cplusplus
}

/* For objects that are still C++: they derive from KernelObject, without virtual functions, and
 * have a Type() that returns the address of what this defines. */
#define KERNEL_OBJECT_TYPE(var, T, id, name, missing) \
	extern "C" const kernel_type_t var = { id, name, (u32)(missing), \
		[]() -> KernelObject * { return new T(); }, \
		[](KernelObject *o) { delete static_cast<T *>(o); }, \
		[](PointerWrap *p, KernelObject *o) { static_cast<T *>(o)->DoState(*p); } }

class KernelObjectPool {
public:
	template <class T>
	SceUID Create(T *obj) { return kernel_object_add(obj, T::Type()); }
	template <class T>
	u32 Destroy(SceUID handle) { return kernel_object_destroy(handle, T::Type()); }
	template <class T>
	T *Get(SceUID handle, u32 &outError) { return static_cast<T *>(kernel_object_get(handle, T::Type(), &outError)); }
	// Only where it is sure to be one.
	template <class T>
	T *GetFast(SceUID handle) { return static_cast<T *>(kernel_object_pool[handle - KERNEL_OBJECT_OFFSET]); }
};

inline KernelObjectPool kernelObjects;
#endif
