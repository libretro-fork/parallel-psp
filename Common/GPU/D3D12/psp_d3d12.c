/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The Direct3D 12 device core: see psp_d3d12.h. C89. */

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
/* (the interface identifiers are defined here: no import library is needed) */
#define INITGUID
#include <windows.h>
#include <d3d12.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#include <libretro_d3d12.h>

#include "Common/GPU/D3D12/psp_d3d12.h"

#define PD3D12_SLOTS_MIN       3
#define PD3D12_SLOTS_MAX       16
#define PD3D12_CHUNKS_MAX      64
#define PD3D12_CHUNK_BYTES     (2u * 1024u * 1024u)
#define PD3D12_BACKBUFFERS_MAX 32
#define PD3D12_BARRIERS_MAX    16
/* Textures kept on release for the next of the same shape. A texture cache
 * drops them in bursts of hundreds, so the holder takes a burst; it is bounded
 * in count, in bytes and in age. */
#define PD3D12_RECYCLE_MAX     512
#define PD3D12_RECYCLE_BYTES   (32u * 1024u * 1024u)
#define PD3D12_RECYCLE_FRAMES  600u
#define PD3D12_RETIRED_MAX     160
#define PD3D12_SRV_MAX         32768
#define PD3D12_RTV_MAX         2048
#define PD3D12_DSV_MAX         2048
#define PD3D12_SAMPLERS_MAX    2048
#define PD3D12_SPEC_BLOCKS     4096
#define PD3D12_SPEC_BYTES      256
#define PD3D12_SPEC_WORDS      16
#define PD3D12_PSO_SLOTS       8192 /* a power of two */
#define PD3D12_PSO_MAX         6144
#define PD3D12_LISTS_MAX       192 /* command lists: the one recorded and those held */
#define PD3D12_HELD_MAX        2048 /* lists and draws that wait for a pipeline state */
#define PD3D12_JOBS_MAX        64  /* pipeline states being made */
#define PD3D12_WORKERS_MAX     3

#define PD3D12_FORMAT_R24G8_TYPELESS        44
#define PD3D12_FORMAT_D24_UNORM_S8_UINT     45
#define PD3D12_FORMAT_R24_UNORM_X8_TYPELESS 46

#define PD3D12_STATE_SHADER (D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
#define PD3D12_STATE_BUFFER (D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | D3D12_RESOURCE_STATE_INDEX_BUFFER)

#define DIRTY_TARGET   1u
#define DIRTY_VIEWPORT 2u
#define DIRTY_SCISSOR  4u
#define DIRTY_BLEND    8u
#define DIRTY_STENCIL  16u
#define DIRTY_VB       32u
#define DIRTY_IB       64u
#define DIRTY_ALL      127u

#define DEAD_TEXTURE  0
#define DEAD_BUFFER   1
#define DEAD_PIPELINE 2
#define DEAD_LAYOUT   3

/* What is released once the queue has run the list that may use it. */
typedef struct pd3d12_dead
{
	struct pd3d12_dead *next;
	UINT64 fence;
	int kind;
} pd3d12_dead_t;

typedef struct pd3d12_heap
{
	ID3D12DescriptorHeap *heap;
	SIZE_T cpu;
	UINT64 gpu;
	unsigned stride;
	unsigned capacity;
	unsigned next;
	unsigned free_count;
	uint16_t *free;
} pd3d12_heap_t;

struct pd3d12_texture
{
	pd3d12_dead_t dead;
	ID3D12Resource *resource;
	pd3d12_texture_desc_t desc;
	D3D12_RESOURCE_STATES state;
	int srv;
	int srv_array; /* a render target's, as an array of one */
	int rtv;
	int dsv;
};

struct pd3d12_buffer
{
	pd3d12_dead_t dead;
	ID3D12Resource *resource; /* not dynamic */
	uint8_t *shadow;          /* dynamic */
	size_t size;
	unsigned flags;
	D3D12_RESOURCE_STATES state;
	unsigned state_serial;    /* a buffer is back in the common state with each list */
	UINT64 address;           /* dynamic: where this list's copy is */
	unsigned address_serial;
};

struct pd3d12_layout
{
	pd3d12_dead_t dead;
	ID3D12RootSignature *root;
	unsigned count;
	uint8_t kind[PD3D12_PARAMS_MAX];
};

struct pd3d12_pso;
struct pd3d12_pipeline
{
	pd3d12_dead_t dead;
	ID3D12PipelineState *pso[2]; /* without and with depth */
	struct pd3d12_pso *wait[2];  /* the cache's place of a state still being made */
	bool cached[2];              /* the state is the cache's */
	pd3d12_layout_t *layout;
	unsigned topology;
	unsigned stride;
	unsigned spec_param;
	UINT64 spec_address;
};

typedef struct pd3d12_chunk
{
	ID3D12Resource *resource;
	uint8_t *map;
	UINT64 address;
	size_t size;
} pd3d12_chunk_t;

typedef struct pd3d12_slot
{
	ID3D12CommandAllocator *allocator;
	UINT64 fence;
	unsigned held; /* lists of this allocator that were not sent yet */
	pd3d12_chunk_t chunks[PD3D12_CHUNKS_MAX];
	unsigned chunk_count;
	unsigned chunk;
	size_t used;
} pd3d12_slot_t;

/* What a root parameter is given: the layout says which of the three it reads. */
typedef struct pd3d12_param
{
	pd3d12_texture_t *texture;
	UINT64 address;
	unsigned sampler;
} pd3d12_param_t;

/* A pipeline state by what it was made from. */
typedef struct pd3d12_pso
{
	pd3d12_pipeline_key_t key;
	ID3D12PipelineState *pso;
	unsigned job; /* one more than the job that makes it; 0 for none */
	bool failed;
} pd3d12_pso_t;

/* A pipeline state for a worker to make. The emulation thread fills it and
 * sets QUEUED; a worker sets DONE; the emulation thread collects and frees. */
#define JOB_FREE   0
#define JOB_QUEUED 1
#define JOB_DONE   2
typedef struct pd3d12_job
{
	volatile LONG state;
	pd3d12_pipeline_key_t key;
	ID3D12RootSignature *root;
	const void *vs, *ps;
	size_t vs_size, ps_size;
	pd3d12_pso_t *slot;
	bool seen;
	ID3D12PipelineState *pso;
	HRESULT hr;
} pd3d12_job_t;

/* A draw whose pipeline state was not made yet, as the list will be given it. */
typedef struct pd3d12_held_draw
{
	pd3d12_pso_t *state;
	ID3D12RootSignature *root;
	D3D12_CPU_DESCRIPTOR_HANDLE rtv, dsv;
	D3D12_VERTEX_BUFFER_VIEW vb;
	D3D12_INDEX_BUFFER_VIEW ib;
	UINT64 params[PD3D12_PARAMS_MAX];
	uint8_t kinds[PD3D12_PARAMS_MAX];
	D3D12_VIEWPORT viewport;
	D3D12_RECT scissor;
	float blend_factor[4];
	unsigned param_count;
	unsigned stencil_ref;
	unsigned topology;
	unsigned count, first;
	int base_vertex;
	bool indexed;
	bool has_dsv;
} pd3d12_held_draw_t;

/* What waits for a pipeline state, in the order it is sent: a closed list
 * (list >= 0, of the slot's allocator) or the draw that waits. */
typedef struct pd3d12_held
{
	int list;
	unsigned slot;
	pd3d12_held_draw_t draw;
} pd3d12_held_t;

typedef HRESULT (WINAPI *pd3d12_serialize_t)(const D3D12_ROOT_SIGNATURE_DESC *, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob **, ID3DBlob **);

/* Ended ones may still be written. */
typedef struct
{
	ID3D12Resource *buffer;
	UINT64 size;
	UINT64 fence;
	unsigned pitch;
	unsigned w;
	unsigned h;
	bool used;
	bool mapped;
} pd3d12_read_t;

struct pd3d12
{
	pd3d12_log_t log;
	void *user;
	struct retro_hw_render_interface_d3d12 iface;
	bool v2;
	bool in_frame;
	bool target_backbuffer;
	bool warned_room;

	ID3D12Device *device;
	ID3D12CommandQueue *queue;
	ID3D12GraphicsCommandList *list;
	ID3D12Fence *fence;
	HANDLE event;
	UINT64 submitted;

	/* the lists: one is recorded, the held ones wait, the rest are free */
	ID3D12GraphicsCommandList *lists[PD3D12_LISTS_MAX];
	unsigned list_count;
	int list_free[PD3D12_LISTS_MAX];
	unsigned list_free_count;
	int list_index;
	bool list_used; /* the list recorded has more than what a draw binds */
	pd3d12_held_t *held;
	unsigned held_head, held_count;
	pd3d12_held_draw_t pending; /* the draw apply() found waiting */
	ID3D12CommandAllocator *replay_allocator;
	UINT64 replay_fence;

	/* the workers that make pipeline states */
	pd3d12_job_t *jobs;
	unsigned job_head, job_tail; /* the emulation thread's */
	volatile LONG job_claim;     /* the workers' */
	volatile LONG job_quit;
	HANDLE job_sem, job_event;
	HANDLE workers[PD3D12_WORKERS_MAX];
	unsigned worker_count;
	pd3d12_serialize_t serialize;

	pd3d12_slot_t slots[PD3D12_SLOTS_MAX];
	unsigned slot_count;
	unsigned slot;
	unsigned serial;

	pd3d12_heap_t srv;
	pd3d12_heap_t samp;
	pd3d12_heap_t rtv;
	pd3d12_heap_t dsv;

	pd3d12_sampler_desc_t samplers[PD3D12_SAMPLERS_MAX];
	unsigned sampler_count;

	pd3d12_dead_t *dead_head;
	pd3d12_dead_t *dead_tail;
	pd3d12_texture_t *recycle[PD3D12_RECYCLE_MAX];
	unsigned recycle_frame[PD3D12_RECYCLE_MAX]; /* the frame each was released in */
	unsigned recycle_count;
	unsigned recycle_bytes;
	/* textures the frontend was handed: released some frames after they were let go */
	pd3d12_texture_t *retired[PD3D12_RETIRED_MAX];
	unsigned retired_frames[PD3D12_RETIRED_MAX];
	unsigned retired_count;
	unsigned retire_frames;

	ID3D12Resource *spec;
	uint8_t *spec_map;
	UINT64 spec_address;
	unsigned spec_count;

	pd3d12_pso_t *psos;
	unsigned pso_count;
	bool warned_psos;

	ID3D12Resource *readback;
	UINT64 readback_size;
	bool readback_mapped;   /* lent by pd3d12_texture_read_lend() until the next read */
	pd3d12_read_t reads[PD3D12_READS_MAX];

	pd3d12_texture_t *backbuffers[PD3D12_BACKBUFFERS_MAX];
	pd3d12_texture_t *bb_depth;
	unsigned bb_width, bb_height, bb_format, bb_flags;
	unsigned bb_index;

	D3D12_RESOURCE_BARRIER barriers[PD3D12_BARRIERS_MAX];
	unsigned barrier_count;

	/* what is wanted */
	pd3d12_texture_t *target_color;
	pd3d12_texture_t *target_depth;
	pd3d12_pipeline_t *pipeline;
	pd3d12_param_t params[PD3D12_PARAMS_MAX];
	pd3d12_buffer_t *vb, *ib;
	UINT64 vb_address, ib_address;
	size_t vb_size, ib_size, vb_offset, ib_offset;
	D3D12_VIEWPORT viewport;
	D3D12_RECT scissor;
	float blend_factor[4];
	unsigned stencil_ref;
	/* what the list has */
	ID3D12PipelineState *bound_pso;
	ID3D12RootSignature *bound_root;
	unsigned bound_topology;
	unsigned bound_stride;
	unsigned dirty;
	unsigned param_dirty;

	pd3d12_stats_t stats;
};

static void pd3d12_logf(pd3d12_t *d, int level, const char *format, ...)
{
	/* (short formats with numbers only: C89 has no bounded vsprintf) */
	char text[512];
	va_list ap;
	if (d->log == NULL)
		return;
	va_start(ap, format);
	vsprintf(text, format, ap);
	va_end(ap);
	d->log(d->user, level, text);
}

/* ---- Descriptor heaps ---- */

static bool heap_open(pd3d12_t *d, pd3d12_heap_t *h, D3D12_DESCRIPTOR_HEAP_TYPE type, unsigned capacity, bool shader)
{
	D3D12_DESCRIPTOR_HEAP_DESC desc;
	D3D12_CPU_DESCRIPTOR_HANDLE cpu;
	D3D12_GPU_DESCRIPTOR_HANDLE gpu;
	memset(&desc, 0, sizeof(desc));
	desc.Type = type;
	desc.NumDescriptors = capacity;
	desc.Flags = shader ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
	if (FAILED(ID3D12Device_CreateDescriptorHeap(d->device, &desc, &IID_ID3D12DescriptorHeap, (void **)&h->heap)))
		return false;
	h->free = (uint16_t *)malloc(capacity * sizeof(uint16_t));
	if (h->free == NULL)
		return false;
	/* (the methods return their structure through a pointer, whatever the header says) */
	((void (STDMETHODCALLTYPE *)(ID3D12DescriptorHeap *, D3D12_CPU_DESCRIPTOR_HANDLE *))
			h->heap->lpVtbl->GetCPUDescriptorHandleForHeapStart)(h->heap, &cpu);
	h->cpu = cpu.ptr;
	h->gpu = 0;
	if (shader)
	{
		((void (STDMETHODCALLTYPE *)(ID3D12DescriptorHeap *, D3D12_GPU_DESCRIPTOR_HANDLE *))
				h->heap->lpVtbl->GetGPUDescriptorHandleForHeapStart)(h->heap, &gpu);
		h->gpu = gpu.ptr;
	}
	h->stride = ID3D12Device_GetDescriptorHandleIncrementSize(d->device, type);
	h->capacity = capacity;
	h->next = 0;
	h->free_count = 0;
	return true;
}

static void heap_close(pd3d12_heap_t *h)
{
	if (h->heap != NULL)
		ID3D12DescriptorHeap_Release(h->heap);
	free(h->free);
	memset(h, 0, sizeof(*h));
}

static int heap_take(pd3d12_heap_t *h)
{
	if (h->free_count != 0)
		return h->free[--h->free_count];
	if (h->next < h->capacity)
		return (int)h->next++;
	return -1;
}

static void heap_give(pd3d12_heap_t *h, int index)
{
	if (index >= 0 && h->free_count < h->capacity)
		h->free[h->free_count++] = (uint16_t)index;
}

static D3D12_CPU_DESCRIPTOR_HANDLE heap_cpu(const pd3d12_heap_t *h, int index)
{
	D3D12_CPU_DESCRIPTOR_HANDLE handle;
	handle.ptr = h->cpu + (SIZE_T)index * h->stride;
	return handle;
}

static D3D12_GPU_DESCRIPTOR_HANDLE heap_gpu(const pd3d12_heap_t *h, int index)
{
	D3D12_GPU_DESCRIPTOR_HANDLE handle;
	handle.ptr = h->gpu + (UINT64)index * h->stride;
	return handle;
}

/* ---- Release, once the queue is past ---- */

static void dead_free(pd3d12_t *d, pd3d12_dead_t *dead)
{
	switch (dead->kind)
	{
		case DEAD_TEXTURE:
		{
			pd3d12_texture_t *t = (pd3d12_texture_t *)dead;
			if (t->resource != NULL)
				ID3D12Resource_Release(t->resource);
			heap_give(&d->srv, t->srv);
			heap_give(&d->srv, t->srv_array);
			heap_give(&d->rtv, t->rtv);
			heap_give(&d->dsv, t->dsv);
			break;
		}
		case DEAD_BUFFER:
		{
			pd3d12_buffer_t *b = (pd3d12_buffer_t *)dead;
			if (b->resource != NULL)
				ID3D12Resource_Release(b->resource);
			free(b->shadow);
			break;
		}
		case DEAD_PIPELINE:
		{
			pd3d12_pipeline_t *p = (pd3d12_pipeline_t *)dead;
			if (p->pso[0] != NULL && !p->cached[0])
				ID3D12PipelineState_Release(p->pso[0]);
			if (p->pso[1] != NULL && !p->cached[1])
				ID3D12PipelineState_Release(p->pso[1]);
			break;
		}
		default:
		{
			pd3d12_layout_t *l = (pd3d12_layout_t *)dead;
			if (l->root != NULL)
				ID3D12RootSignature_Release(l->root);
			break;
		}
	}
	free(dead);
}

static void dead_add(pd3d12_t *d, pd3d12_dead_t *dead, int kind)
{
	dead->next = NULL;
	dead->kind = kind;
	/* the list being recorded may use it, and is sent after what is held */
	dead->fence = d->submitted + d->held_count + 1;
	if (d->dead_tail != NULL)
		d->dead_tail->next = dead;
	else
		d->dead_head = dead;
	d->dead_tail = dead;
}

static void dead_reap(pd3d12_t *d, UINT64 done)
{
	while (d->dead_head != NULL && d->dead_head->fence <= done)
	{
		pd3d12_dead_t *dead = d->dead_head;
		d->dead_head = dead->next;
		if (d->dead_head == NULL)
			d->dead_tail = NULL;
		dead_free(d, dead);
	}
}

/* ---- The list, its allocators and their upload memory ---- */

static void wait_fence(pd3d12_t *d, UINT64 value)
{
	if (ID3D12Fence_GetCompletedValue(d->fence) >= value)
		return;
	d->stats.fence_waits++;
	if (SUCCEEDED(ID3D12Fence_SetEventOnCompletion(d->fence, value, d->event)))
		WaitForSingleObject(d->event, INFINITE);
}

static bool buffer_resource(pd3d12_t *d, D3D12_HEAP_TYPE type, UINT64 size, D3D12_RESOURCE_STATES state, ID3D12Resource **out)
{
	D3D12_HEAP_PROPERTIES heap;
	D3D12_RESOURCE_DESC desc;
	memset(&heap, 0, sizeof(heap));
	heap.Type = type;
	memset(&desc, 0, sizeof(desc));
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = size;
	desc.Height = 1;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	return SUCCEEDED(ID3D12Device_CreateCommittedResource(d->device, &heap, D3D12_HEAP_FLAG_NONE, &desc, state, NULL,
			&IID_ID3D12Resource, (void **)out));
}

static bool chunk_open(pd3d12_t *d, pd3d12_chunk_t *c, size_t size)
{
	D3D12_RANGE none;
	void *map = NULL;
	none.Begin = 0;
	none.End = 0;
	if (!buffer_resource(d, D3D12_HEAP_TYPE_UPLOAD, size, D3D12_RESOURCE_STATE_GENERIC_READ, &c->resource))
		return false;
	if (FAILED(ID3D12Resource_Map(c->resource, 0, &none, &map)) || map == NULL)
	{
		ID3D12Resource_Release(c->resource);
		c->resource = NULL;
		return false;
	}
	c->map = (uint8_t *)map;
	c->address = ID3D12Resource_GetGPUVirtualAddress(c->resource);
	c->size = size;
	d->stats.chunks++;
	return true;
}

static bool slot_open(pd3d12_t *d, pd3d12_slot_t *s)
{
	memset(s, 0, sizeof(*s));
	if (FAILED(ID3D12Device_CreateCommandAllocator(d->device, D3D12_COMMAND_LIST_TYPE_DIRECT,
			&IID_ID3D12CommandAllocator, (void **)&s->allocator)))
		return false;
	if (!chunk_open(d, &s->chunks[0], PD3D12_CHUNK_BYTES))
		return false;
	s->chunk_count = 1;
	d->stats.slots++;
	return true;
}

static void slot_close(pd3d12_slot_t *s)
{
	unsigned i;
	for (i = 0; i < s->chunk_count; i++)
		if (s->chunks[i].resource != NULL)
			ID3D12Resource_Release(s->chunks[i].resource);
	if (s->allocator != NULL)
		ID3D12CommandAllocator_Release(s->allocator);
	memset(s, 0, sizeof(*s));
}

static void list_start(pd3d12_t *d)
{
	ID3D12DescriptorHeap *heaps[2];
	heaps[0] = d->srv.heap;
	heaps[1] = d->samp.heap;
	ID3D12GraphicsCommandList_SetDescriptorHeaps(d->list, 2, heaps);
	d->bound_pso = NULL;
	d->bound_root = NULL;
	d->bound_topology = 0;
	d->bound_stride = 0;
	d->dirty = DIRTY_ALL;
	d->param_dirty = ~0u;
	d->list_used = false;
}

static bool hold_drain(pd3d12_t *d, bool block);

static int list_take(pd3d12_t *d)
{
	return d->list_free[--d->list_free_count];
}

/* Sends a closed list. A list can be recorded again once it was sent. */
static void list_send(pd3d12_t *d, int index, pd3d12_slot_t *s)
{
	ID3D12CommandList *lists[1];
	lists[0] = (ID3D12CommandList *)d->lists[index];
	ID3D12CommandQueue_ExecuteCommandLists(d->queue, 1, lists);
	d->submitted++;
	ID3D12CommandQueue_Signal(d->queue, d->fence, d->submitted);
	if (s != NULL)
		s->fence = d->submitted;
	d->list_free[d->list_free_count++] = index;
}

/* Another list of the slot's allocator: what was pushed stays where it is. */
static void list_open(pd3d12_t *d)
{
	d->list_index = list_take(d);
	d->list = d->lists[d->list_index];
	ID3D12GraphicsCommandList_Reset(d->list, d->slots[d->slot].allocator, NULL);
	list_start(d);
}

/* An allocator whose list the queue has run; a new one while there may be more;
 * else the wait for the oldest. */
static void slot_acquire(pd3d12_t *d)
{
	UINT64 done = ID3D12Fence_GetCompletedValue(d->fence);
	unsigned i, pick = PD3D12_SLOTS_MAX, oldest = PD3D12_SLOTS_MAX;
	pd3d12_slot_t *s;
	dead_reap(d, done);
	for (i = 0; i < d->slot_count; i++)
	{
		/* (not the one just sent: what was pushed for it can still be read;
		 * nor one with a list that waits) */
		if (i == d->slot || d->slots[i].held != 0)
			continue;
		if (d->slots[i].fence <= done)
		{
			pick = i;
			break;
		}
		if (oldest == PD3D12_SLOTS_MAX || d->slots[i].fence < d->slots[oldest].fence)
			oldest = i;
	}
	if (pick == PD3D12_SLOTS_MAX && d->slot_count < PD3D12_SLOTS_MAX && slot_open(d, &d->slots[d->slot_count]))
		pick = d->slot_count++;
	if (pick == PD3D12_SLOTS_MAX && oldest == PD3D12_SLOTS_MAX)
	{
		/* every allocator has a list that waits: the states they wait for first */
		hold_drain(d, true);
		for (i = 0; i < d->slot_count; i++)
			if (i != d->slot && (oldest == PD3D12_SLOTS_MAX || d->slots[i].fence < d->slots[oldest].fence))
				oldest = i;
	}
	if (pick == PD3D12_SLOTS_MAX)
	{
		pick = oldest;
		if (ID3D12Fence_GetCompletedValue(d->fence) < d->slots[pick].fence)
			d->stats.slot_waits++;
		wait_fence(d, d->slots[pick].fence);
		dead_reap(d, ID3D12Fence_GetCompletedValue(d->fence));
	}
	s = &d->slots[pick];
	d->slot = pick;
	s->chunk = 0;
	s->used = 0;
	ID3D12CommandAllocator_Reset(s->allocator);
	d->serial++;
	list_open(d);
}

static void barriers_flush(pd3d12_t *d)
{
	if (d->barrier_count != 0)
	{
		d->list_used = true;
		ID3D12GraphicsCommandList_ResourceBarrier(d->list, d->barrier_count, d->barriers);
		d->barrier_count = 0;
	}
}

static void barrier(pd3d12_t *d, ID3D12Resource *resource, D3D12_RESOURCE_STATES *state, D3D12_RESOURCE_STATES to)
{
	D3D12_RESOURCE_BARRIER *b;
	if (*state == to)
		return;
	if (d->barrier_count == PD3D12_BARRIERS_MAX)
		barriers_flush(d);
	b = &d->barriers[d->barrier_count++];
	memset(b, 0, sizeof(*b));
	b->Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
	b->Transition.pResource = resource;
	b->Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
	b->Transition.StateBefore = *state;
	b->Transition.StateAfter = to;
	*state = to;
}

/* Closes the list being recorded. It is sent now, or after what is held. */
static void submit(pd3d12_t *d)
{
	barriers_flush(d);
	ID3D12GraphicsCommandList_Close(d->list);
	d->list = NULL;
	/* (no room to hold this one too: the wait for what is held) */
	hold_drain(d, d->held_count + 2 > PD3D12_HELD_MAX || d->list_free_count < 3);
	if (d->held_count == 0)
		list_send(d, d->list_index, &d->slots[d->slot]);
	else
	{
		pd3d12_held_t *h = &d->held[(d->held_head + d->held_count) % PD3D12_HELD_MAX];
		h->list = d->list_index;
		h->slot = d->slot;
		d->held_count++;
		d->slots[d->slot].held++;
	}
	d->list_index = -1;
}

void pd3d12_flush(pd3d12_t *d)
{
	submit(d);
	slot_acquire(d);
}

/* Room in the allocator's upload memory. */
static void *ring(pd3d12_t *d, size_t size, size_t align, pd3d12_chunk_t **chunk, size_t *offset)
{
	pd3d12_slot_t *s = &d->slots[d->slot];
	for (;;)
	{
		pd3d12_chunk_t *c = &s->chunks[s->chunk];
		size_t at = (s->used + align - 1) & ~(align - 1);
		if (at + size <= c->size)
		{
			s->used = at + size;
			*chunk = c;
			*offset = at;
			return c->map + at;
		}
		if (s->chunk + 1 == s->chunk_count)
		{
			if (s->chunk_count == PD3D12_CHUNKS_MAX
					|| !chunk_open(d, &s->chunks[s->chunk_count], size > PD3D12_CHUNK_BYTES ? size : PD3D12_CHUNK_BYTES))
			{
				if (!d->warned_room)
					pd3d12_logf(d, PD3D12_LOG_ERROR, "D3D12: no upload memory for %u bytes", (unsigned)size);
				d->warned_room = true;
				return NULL;
			}
			s->chunk_count++;
		}
		s->chunk++;
		s->used = 0;
	}
}

void *pd3d12_push(pd3d12_t *d, size_t size, size_t align, uint64_t *address)
{
	pd3d12_chunk_t *c;
	size_t offset;
	void *memory = ring(d, size, align, &c, &offset);
	if (memory != NULL && address != NULL)
		*address = c->address + offset;
	return memory;
}

/* ---- Formats ---- */

unsigned pd3d12_format_bytes(unsigned format)
{
	switch (format)
	{
		case DXGI_FORMAT_R32G32B32A32_FLOAT:
			return 16;
		case DXGI_FORMAT_R32G32B32_FLOAT:
			return 12;
		case DXGI_FORMAT_R16G16B16A16_FLOAT:
		case DXGI_FORMAT_R16G16B16A16_UNORM:
		case DXGI_FORMAT_R32G32_FLOAT:
			return 8;
		case DXGI_FORMAT_R8G8B8A8_UNORM:
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8A8_UNORM:
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DXGI_FORMAT_R10G10B10A2_UNORM:
		case DXGI_FORMAT_R32_FLOAT:
		case DXGI_FORMAT_R32_UINT:
		case DXGI_FORMAT_R16G16_FLOAT:
		case DXGI_FORMAT_R16G16_UNORM:
		case DXGI_FORMAT_D32_FLOAT:
		case PD3D12_FORMAT_R24G8_TYPELESS:
		case PD3D12_FORMAT_D24_UNORM_S8_UINT:
		case PD3D12_FORMAT_R24_UNORM_X8_TYPELESS:
			return 4;
		case DXGI_FORMAT_R16_UNORM:
		case DXGI_FORMAT_R16_FLOAT:
		case DXGI_FORMAT_R16_UINT:
		case DXGI_FORMAT_R8G8_UNORM:
		case DXGI_FORMAT_D16_UNORM:
		case DXGI_FORMAT_B5G6R5_UNORM:
		case DXGI_FORMAT_B5G5R5A1_UNORM:
		case DXGI_FORMAT_B4G4R4A4_UNORM:
			return 2;
		case DXGI_FORMAT_R8_UNORM:
		case DXGI_FORMAT_R8_UINT:
		case DXGI_FORMAT_A8_UNORM:
			return 1;
		default:
			return 0;
	}
}

/* Bytes of a 4x4 block of a compressed format. */
static unsigned format_block_bytes(unsigned format)
{
	switch (format)
	{
		case DXGI_FORMAT_BC1_UNORM:
		case DXGI_FORMAT_BC1_UNORM_SRGB:
		case DXGI_FORMAT_BC4_UNORM:
			return 8;
		case DXGI_FORMAT_BC2_UNORM:
		case DXGI_FORMAT_BC3_UNORM:
		case DXGI_FORMAT_BC5_UNORM:
		case DXGI_FORMAT_BC7_UNORM:
			return 16;
		default:
			return 0;
	}
}

unsigned pd3d12_format_support(pd3d12_t *d, unsigned format)
{
	D3D12_FEATURE_DATA_FORMAT_SUPPORT support;
	unsigned bits = 0;
	memset(&support, 0, sizeof(support));
	support.Format = (DXGI_FORMAT)format;
	if (FAILED(ID3D12Device_CheckFeatureSupport(d->device, D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))))
		return 0;
	if (support.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D)
		bits |= PD3D12_FMT_TEXTURE;
	if (support.Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET)
		bits |= PD3D12_FMT_RENDER_TARGET;
	if (support.Support1 & D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL)
		bits |= PD3D12_FMT_DEPTH;
	if (support.Support1 & D3D12_FORMAT_SUPPORT1_IA_VERTEX_BUFFER)
		bits |= PD3D12_FMT_VERTEX;
	return bits;
}

/* ---- Textures ---- */

static void texture_resource_desc(const pd3d12_texture_desc_t *desc, D3D12_RESOURCE_DESC *rd)
{
	memset(rd, 0, sizeof(*rd));
	rd->Dimension = (desc->flags & PD3D12_TEX_3D) ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	rd->Width = desc->width;
	rd->Height = desc->height;
	rd->DepthOrArraySize = (UINT16)((desc->flags & PD3D12_TEX_3D) ? desc->depth : 1);
	rd->MipLevels = (UINT16)desc->mips;
	rd->Format = (desc->flags & PD3D12_TEX_DEPTH) ? (DXGI_FORMAT)PD3D12_FORMAT_R24G8_TYPELESS : (DXGI_FORMAT)desc->format;
	rd->SampleDesc.Count = 1;
	if (desc->flags & PD3D12_TEX_RENDER_TARGET)
		rd->Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
	if (desc->flags & PD3D12_TEX_DEPTH)
		rd->Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
}

static pd3d12_texture_t *texture_new(pd3d12_t *d, const pd3d12_texture_desc_t *desc, D3D12_RESOURCE_STATES state)
{
	pd3d12_texture_t *t = (pd3d12_texture_t *)calloc(1, sizeof(*t));
	D3D12_HEAP_PROPERTIES heap;
	D3D12_RESOURCE_DESC rd;
	D3D12_CLEAR_VALUE clear;
	D3D12_SHADER_RESOURCE_VIEW_DESC view;
	bool cleared = (desc->flags & (PD3D12_TEX_RENDER_TARGET | PD3D12_TEX_DEPTH)) != 0;
	if (t == NULL)
		return NULL;
	t->desc = *desc;
	if (t->desc.mips == 0)
		t->desc.mips = 1;
	if (t->desc.depth == 0)
		t->desc.depth = 1;
	t->state = state;
	t->srv = heap_take(&d->srv);
	t->srv_array = ((desc->flags & PD3D12_TEX_RENDER_TARGET) && !(desc->flags & PD3D12_TEX_3D)) ? heap_take(&d->srv) : -1;
	t->rtv = (desc->flags & PD3D12_TEX_RENDER_TARGET) ? heap_take(&d->rtv) : -1;
	t->dsv = (desc->flags & PD3D12_TEX_DEPTH) ? heap_take(&d->dsv) : -1;
	memset(&heap, 0, sizeof(heap));
	heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	texture_resource_desc(&t->desc, &rd);
	memset(&clear, 0, sizeof(clear));
	clear.Format = (desc->flags & PD3D12_TEX_DEPTH) ? (DXGI_FORMAT)PD3D12_FORMAT_D24_UNORM_S8_UINT : (DXGI_FORMAT)desc->format;
	if (t->srv < 0 || ((desc->flags & PD3D12_TEX_RENDER_TARGET) && t->rtv < 0) || ((desc->flags & PD3D12_TEX_DEPTH) && t->dsv < 0)
			|| FAILED(ID3D12Device_CreateCommittedResource(d->device, &heap, D3D12_HEAP_FLAG_NONE, &rd, state,
					cleared ? &clear : NULL, &IID_ID3D12Resource, (void **)&t->resource)))
	{
		pd3d12_logf(d, PD3D12_LOG_ERROR, "D3D12: no %ux%u texture of format %u", desc->width, desc->height, desc->format);
		t->resource = NULL;
		dead_free(d, &t->dead);
		return NULL;
	}
	memset(&view, 0, sizeof(view));
	view.Format = (desc->flags & PD3D12_TEX_DEPTH) ? (DXGI_FORMAT)PD3D12_FORMAT_R24_UNORM_X8_TYPELESS : (DXGI_FORMAT)desc->format;
	view.Shader4ComponentMapping = desc->mapping ? desc->mapping : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	if (desc->flags & PD3D12_TEX_3D)
	{
		view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
		view.Texture3D.MipLevels = t->desc.mips;
	}
	else
	{
		view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
		view.Texture2D.MipLevels = t->desc.mips;
	}
	ID3D12Device_CreateShaderResourceView(d->device, t->resource, &view, heap_cpu(&d->srv, t->srv));
	if (t->srv_array >= 0)
	{
		memset(&view.Texture2DArray, 0, sizeof(view.Texture2DArray));
		view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
		view.Texture2DArray.MipLevels = t->desc.mips;
		view.Texture2DArray.ArraySize = 1;
		ID3D12Device_CreateShaderResourceView(d->device, t->resource, &view, heap_cpu(&d->srv, t->srv_array));
	}
	if (t->rtv >= 0)
		ID3D12Device_CreateRenderTargetView(d->device, t->resource, NULL, heap_cpu(&d->rtv, t->rtv));
	if (t->dsv >= 0)
	{
		D3D12_DEPTH_STENCIL_VIEW_DESC dv;
		memset(&dv, 0, sizeof(dv));
		dv.Format = (DXGI_FORMAT)PD3D12_FORMAT_D24_UNORM_S8_UINT;
		dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
		ID3D12Device_CreateDepthStencilView(d->device, t->resource, &dv, heap_cpu(&d->dsv, t->dsv));
	}
	return t;
}

/* An estimate is enough: the budget only keeps the holder from holding much. */
static unsigned recycle_size(const pd3d12_texture_t *t)
{
	return t->desc.width * t->desc.height * (t->desc.mips > 1 ? 6u : 4u);
}

static pd3d12_texture_t *recycle_remove(pd3d12_t *d, unsigned i)
{
	pd3d12_texture_t *t = d->recycle[i];
	d->recycle_bytes -= recycle_size(t);
	d->recycle_count--;
	d->recycle[i] = d->recycle[d->recycle_count];
	d->recycle_frame[i] = d->recycle_frame[d->recycle_count];
	return t;
}

static void recycle_drop_oldest(pd3d12_t *d)
{
	unsigned i, oldest = 0;
	pd3d12_texture_t *t;
	for (i = 1; i < d->recycle_count; i++)
		if (d->stats.frames - d->recycle_frame[i] > d->stats.frames - d->recycle_frame[oldest])
			oldest = i;
	t = recycle_remove(d, oldest);
	dead_add(d, &t->dead, DEAD_TEXTURE);
}

/* Once a frame: what nothing asked for in a long while goes. */
static void recycle_age(pd3d12_t *d)
{
	unsigned i = 0;
	while (i < d->recycle_count)
	{
		if (d->stats.frames - d->recycle_frame[i] > PD3D12_RECYCLE_FRAMES)
		{
			pd3d12_texture_t *t = recycle_remove(d, i);
			dead_add(d, &t->dead, DEAD_TEXTURE);
		}
		else
			i++;
	}
}

pd3d12_texture_t *pd3d12_texture_create(pd3d12_t *d, const pd3d12_texture_desc_t *desc)
{
	D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_DEST;
	if (desc->flags & PD3D12_TEX_RECYCLE)
	{
		/* A copy into it is recorded where it happens, after the draws recorded
		 * so far, so one released a moment ago can be taken at once. */
		unsigned i;
		for (i = 0; i < d->recycle_count; i++)
		{
			pd3d12_texture_t *t = d->recycle[i];
			if (t->desc.width == desc->width && t->desc.height == desc->height && t->desc.format == desc->format
					&& t->desc.flags == desc->flags && t->desc.mapping == desc->mapping
					&& t->desc.mips == (desc->mips ? desc->mips : 1) && t->desc.depth == (desc->depth ? desc->depth : 1))
			{
				d->stats.textures_reused++;
				return recycle_remove(d, i);
			}
		}
		d->stats.textures_made++;
	}
	if (desc->flags & PD3D12_TEX_DEPTH)
		state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
	else if (desc->flags & PD3D12_TEX_RENDER_TARGET)
		state = D3D12_RESOURCE_STATE_RENDER_TARGET;
	return texture_new(d, desc, state);
}

static void texture_unbind(pd3d12_t *d, pd3d12_texture_t *t)
{
	unsigned i;
	for (i = 0; i < PD3D12_PARAMS_MAX; i++)
		if (d->params[i].texture == t)
		{
			d->params[i].texture = NULL;
			d->param_dirty |= 1u << i;
		}
	if (d->target_color == t || d->target_depth == t)
	{
		d->target_color = NULL;
		d->target_depth = NULL;
		d->target_backbuffer = true;
		d->dirty |= DIRTY_TARGET;
	}
}

void pd3d12_texture_release(pd3d12_t *d, pd3d12_texture_t *t)
{
	if (t == NULL)
		return;
	texture_unbind(d, t);
	if ((t->desc.flags & PD3D12_TEX_RECYCLE) && recycle_size(t) <= PD3D12_RECYCLE_BYTES)
	{
		/* over the count or the bytes: the oldest make room */
		while (d->recycle_count == PD3D12_RECYCLE_MAX
				|| (d->recycle_count > 0 && d->recycle_bytes + recycle_size(t) > PD3D12_RECYCLE_BYTES))
			recycle_drop_oldest(d);
		d->recycle[d->recycle_count] = t;
		d->recycle_frame[d->recycle_count] = d->stats.frames;
		d->recycle_count++;
		d->recycle_bytes += recycle_size(t);
		return;
	}
	dead_add(d, &t->dead, DEAD_TEXTURE);
}

void *pd3d12_texture_write(pd3d12_t *d, pd3d12_texture_t *t, unsigned level, unsigned x, unsigned y, unsigned z,
		unsigned w, unsigned h, unsigned depth, unsigned *row_pitch, unsigned *slice_pitch)
{
	D3D12_TEXTURE_COPY_LOCATION dst, src;
	pd3d12_chunk_t *chunk;
	size_t offset;
	unsigned bytes = pd3d12_format_bytes(t->desc.format);
	unsigned block = format_block_bytes(t->desc.format);
	unsigned rows = h, row, pitch;
	void *memory;
	if (block != 0)
	{
		rows = (h + 3) / 4;
		row = ((w + 3) / 4) * block;
	}
	else
		row = w * bytes;
	if (row == 0 || rows == 0 || depth == 0)
		return NULL;
	pitch = (row + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(unsigned)(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
	memory = ring(d, (size_t)pitch * rows * depth, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, &chunk, &offset);
	if (memory == NULL)
		return NULL;
	barrier(d, t->resource, &t->state, D3D12_RESOURCE_STATE_COPY_DEST);
	barriers_flush(d);
	memset(&dst, 0, sizeof(dst));
	memset(&src, 0, sizeof(src));
	dst.pResource = t->resource;
	dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	dst.SubresourceIndex = level;
	src.pResource = chunk->resource;
	src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	src.PlacedFootprint.Offset = offset;
	src.PlacedFootprint.Footprint.Format = (DXGI_FORMAT)t->desc.format;
	src.PlacedFootprint.Footprint.Width = block ? (w + 3) & ~3u : w;
	src.PlacedFootprint.Footprint.Height = block ? (h + 3) & ~3u : h;
	src.PlacedFootprint.Footprint.Depth = depth;
	src.PlacedFootprint.Footprint.RowPitch = pitch;
	d->list_used = true;
	ID3D12GraphicsCommandList_CopyTextureRegion(d->list, &dst, x, y, z, &src, NULL);
	*row_pitch = pitch;
	if (slice_pitch != NULL)
		*slice_pitch = pitch * rows;
	return memory;
}

bool pd3d12_texture_upload(pd3d12_t *d, pd3d12_texture_t *t, unsigned level, unsigned x, unsigned y,
		unsigned w, unsigned h, const void *data, unsigned stride)
{
	unsigned pitch, row, rows = h, i;
	unsigned block = format_block_bytes(t->desc.format);
	const uint8_t *from = (const uint8_t *)data;
	uint8_t *to = (uint8_t *)pd3d12_texture_write(d, t, level, x, y, 0, w, h, 1, &pitch, NULL);
	if (to == NULL)
		return false;
	if (block != 0)
	{
		rows = (h + 3) / 4;
		row = ((w + 3) / 4) * block;
	}
	else
		row = w * pd3d12_format_bytes(t->desc.format);
	if (stride == pitch)
		memcpy(to, from, (size_t)pitch * (rows - 1) + row);
	else
		for (i = 0; i < rows; i++)
			memcpy(to + (size_t)i * pitch, from + (size_t)i * stride, row);
	return true;
}

/* The frontend reads a frame's textures until it takes that frame's sync index
 * again: twice round the indices, and they are no one's. */
void pd3d12_texture_retire(pd3d12_t *d, pd3d12_texture_t *t)
{
	if (t == NULL)
		return;
	texture_unbind(d, t);
	if (d->retired_count == PD3D12_RETIRED_MAX)
	{
		/* (no room: the oldest goes with the list being recorded) */
		dead_add(d, &d->retired[0]->dead, DEAD_TEXTURE);
		d->retired_count--;
		memmove(&d->retired[0], &d->retired[1], d->retired_count * sizeof(d->retired[0]));
		memmove(&d->retired_frames[0], &d->retired_frames[1], d->retired_count * sizeof(d->retired_frames[0]));
	}
	d->retired[d->retired_count] = t;
	d->retired_frames[d->retired_count] = d->retire_frames;
	d->retired_count++;
}

/* Once a frame handed over; all of them when the device goes. */
static void retired_age(pd3d12_t *d, bool all)
{
	unsigned i, kept = 0;
	for (i = 0; i < d->retired_count; i++)
	{
		if (all || --d->retired_frames[i] == 0)
			dead_add(d, &d->retired[i]->dead, DEAD_TEXTURE);
		else
		{
			d->retired[kept] = d->retired[i];
			d->retired_frames[kept] = d->retired_frames[i];
			kept++;
		}
	}
	d->retired_count = kept;
}

void *pd3d12_texture_resource(pd3d12_t *d, pd3d12_texture_t *t, unsigned state)
{
	barrier(d, t->resource, &t->state, (D3D12_RESOURCE_STATES)state);
	return t->resource;
}

bool pd3d12_texture_copy(pd3d12_t *d, pd3d12_texture_t *dst, unsigned dx, unsigned dy,
		pd3d12_texture_t *src, unsigned sx, unsigned sy, unsigned w, unsigned h)
{
	D3D12_TEXTURE_COPY_LOCATION to, from;
	D3D12_RESOURCE_STATES dst_state, src_state;
	D3D12_BOX box;
	bool whole = w == 0 || (sx == 0 && sy == 0 && dx == 0 && dy == 0 && w == src->desc.width && h == src->desc.height
			&& w == dst->desc.width && h == dst->desc.height);
	if (dst == src || (((src->desc.flags | dst->desc.flags) & PD3D12_TEX_DEPTH) && !whole)
			|| ((src->desc.flags ^ dst->desc.flags) & PD3D12_TEX_DEPTH))
		return false;
	dst_state = dst->state;
	src_state = src->state;
	barrier(d, src->resource, &src->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
	barrier(d, dst->resource, &dst->state, D3D12_RESOURCE_STATE_COPY_DEST);
	barriers_flush(d);
	d->list_used = true;
	if (whole && (src->desc.flags & PD3D12_TEX_DEPTH))
		ID3D12GraphicsCommandList_CopyResource(d->list, dst->resource, src->resource);
	else
	{
		memset(&to, 0, sizeof(to));
		memset(&from, 0, sizeof(from));
		to.pResource = dst->resource;
		to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		from.pResource = src->resource;
		from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		box.left = sx;
		box.top = sy;
		box.front = 0;
		box.right = sx + (w ? w : src->desc.width);
		box.bottom = sy + (w ? h : src->desc.height);
		box.back = 1;
		d->list_used = true;
		ID3D12GraphicsCommandList_CopyTextureRegion(d->list, &to, dx, dy, 0, &from, &box);
	}
	/* (as they were: a target stays a target) */
	barrier(d, src->resource, &src->state, src_state);
	barrier(d, dst->resource, &dst->state, dst_state);
	return true;
}

static void readback_unmap(pd3d12_t *d)
{
	D3D12_RANGE none;
	if (!d->readback_mapped)
		return;
	none.Begin = 0;
	none.End = 0;
	ID3D12Resource_Unmap(d->readback, 0, &none);
	d->readback_mapped = false;
}

const void *pd3d12_texture_read_lend(pd3d12_t *d, pd3d12_texture_t *t, unsigned plane, unsigned x, unsigned y,
		unsigned w, unsigned h, unsigned *pitch, unsigned *texel_bytes)
{
	D3D12_RESOURCE_DESC rd;
	D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
	D3D12_TEXTURE_COPY_LOCATION to, from;
	D3D12_RESOURCE_STATES state;
	D3D12_RANGE range;
	D3D12_BOX box;
	UINT rows = 0;
	UINT64 row_size = 0, total = 0;
	unsigned bytes, sub;
	bool whole;
	void *map = NULL;
	if (t == NULL)
		t = d->backbuffers[d->bb_index];
	if (t == NULL || w == 0 || h == 0 || x + w > t->desc.width || y + h > t->desc.height)
		return NULL;
	whole = (t->desc.flags & PD3D12_TEX_DEPTH) != 0;
	if (plane != 0 && !whole)
		return NULL;
	readback_unmap(d);
	sub = plane * t->desc.mips;
	texture_resource_desc(&t->desc, &rd);
	ID3D12Device_GetCopyableFootprints(d->device, &rd, sub, 1, 0, &fp, &rows, &row_size, &total);
	bytes = (unsigned)(row_size / t->desc.width);
	if (bytes == 0)
		return NULL;
	fp.Offset = 0;
	if (!whole)
	{
		fp.Footprint.Width = w;
		fp.Footprint.Height = h;
		fp.Footprint.RowPitch = (w * bytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(unsigned)(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
		total = (UINT64)fp.Footprint.RowPitch * h;
	}
	if (d->readback_size < total)
	{
		/* (no list still uses the old one: each read has waited for the queue) */
		if (d->readback != NULL)
			ID3D12Resource_Release(d->readback);
		d->readback = NULL;
		d->readback_size = 0;
		if (!buffer_resource(d, D3D12_HEAP_TYPE_READBACK, total, D3D12_RESOURCE_STATE_COPY_DEST, &d->readback))
			return NULL;
		d->readback_size = total;
	}
	state = t->state;
	barrier(d, t->resource, &t->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
	barriers_flush(d);
	memset(&to, 0, sizeof(to));
	memset(&from, 0, sizeof(from));
	to.pResource = d->readback;
	to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	to.PlacedFootprint = fp;
	from.pResource = t->resource;
	from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	from.SubresourceIndex = sub;
	box.left = x;
	box.top = y;
	box.front = 0;
	box.right = x + w;
	box.bottom = y + h;
	box.back = 1;
	d->list_used = true;
	ID3D12GraphicsCommandList_CopyTextureRegion(d->list, &to, 0, 0, 0, &from, whole ? NULL : &box);
	barrier(d, t->resource, &t->state, state);
	pd3d12_flush(d);
	/* the one wait a synchronous read cannot do without: for what is held too */
	hold_drain(d, true);
	wait_fence(d, d->submitted);
	range.Begin = 0;
	range.End = (SIZE_T)total;
	if (FAILED(ID3D12Resource_Map(d->readback, 0, &range, &map)) || map == NULL)
		return NULL;
	d->readback_mapped = true;
	*pitch = fp.Footprint.RowPitch;
	if (texel_bytes != NULL)
		*texel_bytes = bytes;
	return (const uint8_t *)map + (whole ? (size_t)y * fp.Footprint.RowPitch + (size_t)x * bytes : 0);
}

bool pd3d12_texture_read(pd3d12_t *d, pd3d12_texture_t *t, unsigned plane, unsigned x, unsigned y,
		unsigned w, unsigned h, void *pixels, unsigned pitch)
{
	unsigned from_pitch = 0, bytes = 0, i;
	const uint8_t *rows = (const uint8_t *)pd3d12_texture_read_lend(d, t, plane, x, y, w, h, &from_pitch, &bytes);
	if (rows == NULL)
		return false;
	for (i = 0; i < h; i++)
		memcpy((uint8_t *)pixels + (size_t)i * pitch, rows + (size_t)i * from_pitch, (size_t)w * bytes);
	return true;
}

static void read_unmap(pd3d12_read_t *r)
{
	D3D12_RANGE none;
	if (!r->mapped)
		return;
	none.Begin = 0;
	none.End = 0;
	ID3D12Resource_Unmap(r->buffer, 0, &none);
	r->mapped = false;
}

/* One that is big enough if there is, and the queue is done with */
static pd3d12_read_t *read_unused(pd3d12_t *d, UINT64 size)
{
	const UINT64 done = ID3D12Fence_GetCompletedValue(d->fence);
	pd3d12_read_t *best = NULL;
	unsigned i;
	for (i = 0; i < PD3D12_READS_MAX; i++)
	{
		pd3d12_read_t *r = &d->reads[i];
		if (r->used || r->fence > done)
			continue;
		if (r->size >= size)
			return r;
		if (best == NULL)
			best = r;
	}
	if (best == NULL)
		return NULL;
	if (best->buffer != NULL)
		ID3D12Resource_Release(best->buffer);
	best->buffer = NULL;
	best->size = 0;
	if (!buffer_resource(d, D3D12_HEAP_TYPE_READBACK, size, D3D12_RESOURCE_STATE_COPY_DEST, &best->buffer))
		return NULL;
	best->size = size;
	return best;
}

int pd3d12_read_start(pd3d12_t *d, pd3d12_texture_t *t, unsigned x, unsigned y, unsigned w, unsigned h)
{
	D3D12_RESOURCE_DESC rd;
	D3D12_TEXTURE_COPY_LOCATION to, from;
	D3D12_RESOURCE_STATES state;
	D3D12_BOX box;
	UINT64 size;
	pd3d12_read_t *r;
	const unsigned pitch = (w * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(unsigned)(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
	if (t == NULL || w == 0 || h == 0 || x + w > t->desc.width || y + h > t->desc.height)
		return 0;
	/* (all of a screen, so that few are made again for a bigger one) */
	size = (UINT64)pitch * h;
	r = read_unused(d, size < 512 * 272 * 4 ? 512 * 272 * 4 : size);
	if (r == NULL)
		return 0;
	memset(&to, 0, sizeof(to));
	memset(&from, 0, sizeof(from));
	texture_resource_desc(&t->desc, &rd);
	ID3D12Device_GetCopyableFootprints(d->device, &rd, 0, 1, 0, &to.PlacedFootprint, NULL, NULL, NULL);
	to.pResource = r->buffer;
	to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
	to.PlacedFootprint.Offset = 0;
	to.PlacedFootprint.Footprint.Width = w;
	to.PlacedFootprint.Footprint.Height = h;
	to.PlacedFootprint.Footprint.RowPitch = pitch;
	from.pResource = t->resource;
	from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
	box.left = x;
	box.top = y;
	box.front = 0;
	box.right = x + w;
	box.bottom = y + h;
	box.back = 1;
	state = t->state;
	barrier(d, t->resource, &t->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
	barriers_flush(d);
	d->list_used = true;
	ID3D12GraphicsCommandList_CopyTextureRegion(d->list, &to, 0, 0, 0, &from, &box);
	barrier(d, t->resource, &t->state, state);
	/* (as for what is dead: sent after what is held) */
	r->fence = d->submitted + d->held_count + 1;
	r->pitch = pitch;
	r->w = w;
	r->h = h;
	r->used = true;
	return (int)(r - d->reads) + 1;
}

bool pd3d12_read_done(pd3d12_t *d, int read)
{
	return ID3D12Fence_GetCompletedValue(d->fence) >= d->reads[read - 1].fence;
}

const void *pd3d12_read_lend(pd3d12_t *d, int read, unsigned *pitch, unsigned *w, unsigned *h, bool *sent)
{
	pd3d12_read_t *r = &d->reads[read - 1];
	D3D12_RANGE range;
	void *map = NULL;
	if (r->fence > d->submitted)
	{
		/* What was pushed for the next draw stays: the allocator goes on with another list. */
		submit(d);
		hold_drain(d, true);
		list_open(d);
		*sent = true;
		wait_fence(d, d->submitted);
		r->fence = d->submitted;
	}
	else
		wait_fence(d, r->fence);
	range.Begin = 0;
	range.End = (SIZE_T)r->pitch * r->h;
	if (FAILED(ID3D12Resource_Map(r->buffer, 0, &range, &map)) || map == NULL)
		return NULL;
	r->mapped = true;
	*pitch = r->pitch;
	*w = r->w;
	*h = r->h;
	return map;
}

void pd3d12_read_end(pd3d12_t *d, int read)
{
	read_unmap(&d->reads[read - 1]);
	d->reads[read - 1].used = false;
}

/* ---- Buffers ---- */

pd3d12_buffer_t *pd3d12_buffer_create(pd3d12_t *d, size_t size, unsigned flags)
{
	pd3d12_buffer_t *b = (pd3d12_buffer_t *)calloc(1, sizeof(*b));
	if (b == NULL || size == 0)
	{
		free(b);
		return NULL;
	}
	b->size = size;
	b->flags = flags;
	if (flags & PD3D12_BUF_DYNAMIC)
		b->shadow = (uint8_t *)calloc(1, size);
	else
		buffer_resource(d, D3D12_HEAP_TYPE_DEFAULT, size, D3D12_RESOURCE_STATE_COMMON, &b->resource);
	if (b->shadow == NULL && b->resource == NULL)
	{
		free(b);
		return NULL;
	}
	return b;
}

void pd3d12_buffer_release(pd3d12_t *d, pd3d12_buffer_t *b)
{
	if (b == NULL)
		return;
	if (d->vb == b)
		d->vb = NULL;
	if (d->ib == b)
		d->ib = NULL;
	dead_add(d, &b->dead, DEAD_BUFFER);
}

static void buffer_state(pd3d12_t *d, pd3d12_buffer_t *b, D3D12_RESOURCE_STATES to)
{
	if (b->state_serial != d->serial)
	{
		b->state = D3D12_RESOURCE_STATE_COMMON;
		b->state_serial = d->serial;
	}
	barrier(d, b->resource, &b->state, to);
}

void pd3d12_buffer_update(pd3d12_t *d, pd3d12_buffer_t *b, size_t offset, const void *data, size_t size)
{
	if (offset > b->size || size > b->size - offset || size == 0)
		return;
	if (b->flags & PD3D12_BUF_DYNAMIC)
	{
		memcpy(b->shadow + offset, data, size);
		b->address_serial = 0;
	}
	else
	{
		pd3d12_chunk_t *chunk;
		size_t at;
		void *memory = ring(d, size, 16, &chunk, &at);
		if (memory == NULL)
			return;
		memcpy(memory, data, size);
		buffer_state(d, b, D3D12_RESOURCE_STATE_COPY_DEST);
		barriers_flush(d);
		d->list_used = true;
		ID3D12GraphicsCommandList_CopyBufferRegion(d->list, b->resource, offset, chunk->resource, at, size);
	}
	if (d->vb == b)
		d->dirty |= DIRTY_VB;
	if (d->ib == b)
		d->dirty |= DIRTY_IB;
}

/* Where the device reads the buffer in the list being recorded. */
static UINT64 buffer_address(pd3d12_t *d, pd3d12_buffer_t *b)
{
	if (!(b->flags & PD3D12_BUF_DYNAMIC))
	{
		buffer_state(d, b, PD3D12_STATE_BUFFER);
		return ID3D12Resource_GetGPUVirtualAddress(b->resource);
	}
	if (b->address_serial != d->serial)
	{
		uint64_t address = 0;
		void *memory = pd3d12_push(d, b->size, 16, &address);
		if (memory == NULL)
			return 0;
		memcpy(memory, b->shadow, b->size);
		b->address = address;
		b->address_serial = d->serial;
	}
	return b->address;
}

/* ---- Samplers ---- */

unsigned pd3d12_sampler(pd3d12_t *d, const pd3d12_sampler_desc_t *desc)
{
	static const float borders[3][4] = { { 0, 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1, 1 } };
	pd3d12_sampler_desc_t key;
	D3D12_SAMPLER_DESC sd;
	unsigned i;
	/* (the padding too: descriptions are compared as bytes) */
	memset(&key, 0, sizeof(key));
	key.filter = desc->filter;
	key.address[0] = desc->address[0];
	key.address[1] = desc->address[1];
	key.address[2] = desc->address[2];
	key.compare = desc->compare;
	key.border = (uint8_t)(desc->border < 3 ? desc->border : 0);
	key.aniso = desc->aniso;
	key.max_lod = desc->max_lod;
	key.min_lod = desc->min_lod;
	key.lod_bias = desc->lod_bias;
	for (i = 0; i < d->sampler_count; i++)
		if (!memcmp(&d->samplers[i], &key, sizeof(key)))
			return i;
	if (d->sampler_count == PD3D12_SAMPLERS_MAX)
		return 0;
	memset(&sd, 0, sizeof(sd));
	sd.Filter = (D3D12_FILTER)key.filter;
	sd.AddressU = (D3D12_TEXTURE_ADDRESS_MODE)key.address[0];
	sd.AddressV = (D3D12_TEXTURE_ADDRESS_MODE)key.address[1];
	sd.AddressW = (D3D12_TEXTURE_ADDRESS_MODE)key.address[2];
	sd.MaxAnisotropy = key.aniso ? key.aniso : 1;
	sd.ComparisonFunc = key.compare ? (D3D12_COMPARISON_FUNC)key.compare : D3D12_COMPARISON_FUNC_NEVER;
	memcpy(sd.BorderColor, borders[key.border], sizeof(sd.BorderColor));
	sd.MaxLOD = key.max_lod;
	sd.MinLOD = key.min_lod;
	sd.MipLODBias = key.lod_bias;
	ID3D12Device_CreateSampler(d->device, &sd, heap_cpu(&d->samp, (int)i));
	d->samplers[i] = key;
	d->sampler_count++;
	return i;
}

/* ---- Layouts and pipelines ---- */

pd3d12_layout_t *pd3d12_layout_create(pd3d12_t *d, const pd3d12_binding_t *bindings, unsigned count)
{
	D3D12_DESCRIPTOR_RANGE ranges[PD3D12_PARAMS_MAX];
	D3D12_ROOT_PARAMETER params[PD3D12_PARAMS_MAX];
	D3D12_ROOT_SIGNATURE_DESC desc;
	ID3DBlob *blob = NULL, *error = NULL;
	pd3d12_layout_t *l;
	unsigned i;
	HRESULT hr;
	if (count > PD3D12_PARAMS_MAX || d->serialize == NULL)
		return NULL;
	l = (pd3d12_layout_t *)calloc(1, sizeof(*l));
	if (l == NULL)
		return NULL;
	memset(ranges, 0, sizeof(ranges));
	memset(params, 0, sizeof(params));
	for (i = 0; i < count; i++)
	{
		const pd3d12_binding_t *b = &bindings[i];
		l->kind[i] = b->kind;
		params[i].ShaderVisibility = b->stages == PD3D12_STAGE_VERTEX ? D3D12_SHADER_VISIBILITY_VERTEX
				: b->stages == PD3D12_STAGE_PIXEL ? D3D12_SHADER_VISIBILITY_PIXEL : D3D12_SHADER_VISIBILITY_ALL;
		if (b->kind == PD3D12_BIND_CONSTANTS)
		{
			params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
			params[i].Descriptor.ShaderRegister = b->reg;
			params[i].Descriptor.RegisterSpace = b->space;
		}
		else
		{
			ranges[i].RangeType = b->kind == PD3D12_BIND_SAMPLER ? D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER : D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
			ranges[i].NumDescriptors = 1;
			ranges[i].BaseShaderRegister = b->reg;
			ranges[i].RegisterSpace = b->space;
			params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
			params[i].DescriptorTable.NumDescriptorRanges = 1;
			params[i].DescriptorTable.pDescriptorRanges = &ranges[i];
		}
	}
	l->count = count;
	memset(&desc, 0, sizeof(desc));
	desc.NumParameters = count;
	desc.pParameters = params;
	desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	hr = d->serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error);
	if (error != NULL)
		ID3D10Blob_Release(error);
	if (SUCCEEDED(hr) && blob != NULL)
	{
		hr = ID3D12Device_CreateRootSignature(d->device, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
				&IID_ID3D12RootSignature, (void **)&l->root);
		ID3D10Blob_Release(blob);
	}
	if (FAILED(hr) || l->root == NULL)
	{
		pd3d12_logf(d, PD3D12_LOG_ERROR, "D3D12: no root signature (%08lx)", (unsigned long)hr);
		free(l);
		return NULL;
	}
	return l;
}

void pd3d12_layout_release(pd3d12_t *d, pd3d12_layout_t *layout)
{
	if (layout != NULL)
		dead_add(d, &layout->dead, DEAD_LAYOUT);
}

/* The block of specialization words, shared by the pipelines with the same ones. */
static UINT64 spec_block(pd3d12_t *d, const uint32_t *words)
{
	unsigned i;
	if (words == NULL)
		return d->spec_address;
	for (i = 0; i < d->spec_count; i++)
		if (!memcmp(d->spec_map + (size_t)i * PD3D12_SPEC_BYTES, words, PD3D12_SPEC_WORDS * sizeof(uint32_t)))
			return d->spec_address + (UINT64)i * PD3D12_SPEC_BYTES;
	if (d->spec_count == PD3D12_SPEC_BLOCKS)
	{
		pd3d12_logf(d, PD3D12_LOG_ERROR, "D3D12: more than %u sets of specialization words", (unsigned)PD3D12_SPEC_BLOCKS);
		return d->spec_address;
	}
	memcpy(d->spec_map + (size_t)i * PD3D12_SPEC_BYTES, words, PD3D12_SPEC_WORDS * sizeof(uint32_t));
	d->spec_count++;
	return d->spec_address + (UINT64)i * PD3D12_SPEC_BYTES;
}

uint64_t pd3d12_spec_block(pd3d12_t *d, const uint32_t *words)
{
	return spec_block(d, words);
}

/* ---- Pipeline states, by what they are made of ---- */

#define KS_BLEND        0
#define KS_SRC          1
#define KS_DST          2
#define KS_OP           3
#define KS_SRC_ALPHA    4
#define KS_DST_ALPHA    5
#define KS_OP_ALPHA     6
#define KS_WRITE_MASK   7
#define KS_LOGIC        8
#define KS_LOGIC_OP     9
#define KS_DEPTH        10
#define KS_DEPTH_WRITE  11
#define KS_DEPTH_FUNC   12
#define KS_STENCIL      13
#define KS_FAIL         14
#define KS_DEPTH_FAIL   15
#define KS_PASS         16
#define KS_FUNC         17
#define KS_READ_MASK    18
#define KS_STENCIL_MASK 19
#define KS_CULL         20
#define KS_FRONT_CCW    21
#define KS_DEPTH_CLIP   22

/* States that draw the same get one key: a test that always passes and
 * writes nothing is off, an operation that cannot happen is KEEP, a mask
 * nothing reads is zero. */
static void key_fold(uint8_t *s)
{
	if (s[KS_WRITE_MASK] == 0)
	{
		/* no colour is written */
		s[KS_LOGIC] = s[KS_LOGIC_OP] = 0;
		s[KS_BLEND] = 0;
	}
	if (s[KS_BLEND] && s[KS_SRC] == D3D12_BLEND_ONE && s[KS_DST] == D3D12_BLEND_ZERO && s[KS_OP] == D3D12_BLEND_OP_ADD
			&& s[KS_SRC_ALPHA] == D3D12_BLEND_ONE && s[KS_DST_ALPHA] == D3D12_BLEND_ZERO && s[KS_OP_ALPHA] == D3D12_BLEND_OP_ADD)
		s[KS_BLEND] = 0;
	if (!s[KS_BLEND])
		s[KS_SRC] = s[KS_DST] = s[KS_OP] = s[KS_SRC_ALPHA] = s[KS_DST_ALPHA] = s[KS_OP_ALPHA] = 0;
	if (s[KS_DEPTH] && !s[KS_DEPTH_WRITE] && s[KS_DEPTH_FUNC] == D3D12_COMPARISON_FUNC_ALWAYS)
		s[KS_DEPTH] = s[KS_DEPTH_FUNC] = 0;
	if (s[KS_STENCIL])
	{
		bool depth_fails = s[KS_DEPTH] && s[KS_DEPTH_FUNC] != D3D12_COMPARISON_FUNC_ALWAYS;
		if (s[KS_FUNC] == D3D12_COMPARISON_FUNC_ALWAYS)
			s[KS_FAIL] = D3D12_STENCIL_OP_KEEP;
		if (s[KS_FUNC] == D3D12_COMPARISON_FUNC_NEVER)
			s[KS_PASS] = s[KS_DEPTH_FAIL] = D3D12_STENCIL_OP_KEEP;
		if (!depth_fails)
			s[KS_DEPTH_FAIL] = D3D12_STENCIL_OP_KEEP;
		if (s[KS_STENCIL_MASK] == 0)
			s[KS_FAIL] = s[KS_DEPTH_FAIL] = s[KS_PASS] = D3D12_STENCIL_OP_KEEP;
		if (s[KS_FAIL] == D3D12_STENCIL_OP_KEEP && s[KS_DEPTH_FAIL] == D3D12_STENCIL_OP_KEEP && s[KS_PASS] == D3D12_STENCIL_OP_KEEP)
		{
			s[KS_STENCIL_MASK] = 0;
			if (s[KS_FUNC] == D3D12_COMPARISON_FUNC_ALWAYS)
				s[KS_STENCIL] = s[KS_FAIL] = s[KS_DEPTH_FAIL] = s[KS_PASS] = s[KS_FUNC] = 0;
		}
		if (s[KS_FUNC] == D3D12_COMPARISON_FUNC_ALWAYS || s[KS_FUNC] == D3D12_COMPARISON_FUNC_NEVER)
			s[KS_READ_MASK] = 0;
	}
}

/* The key of one of a description's two states: what does not matter is
 * zero, so that equal states have equal keys. */
static void key_from_desc(const pd3d12_pipeline_desc_t *desc, unsigned variant, pd3d12_pipeline_key_t *key)
{
	uint8_t *s = key->state;
	unsigned i;
	memset(key, 0, sizeof(*key));
	key->vs_id = desc->vs_id;
	key->ps_id = desc->ps_id;
	key->color_format = desc->color_format;
	key->layout_id = desc->layout_id;
	key->depth = (uint8_t)variant;
	key->topology_type = (uint8_t)(desc->topology == D3D_PRIMITIVE_TOPOLOGY_POINTLIST ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT
			: (desc->topology == D3D_PRIMITIVE_TOPOLOGY_LINELIST || desc->topology == D3D_PRIMITIVE_TOPOLOGY_LINESTRIP)
			? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE : D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
	key->attribute_count = (uint8_t)desc->attribute_count;
	for (i = 0; i < desc->attribute_count; i++)
	{
		key->attributes[i].offset = desc->attributes[i].offset;
		key->attributes[i].location = desc->attributes[i].location;
		key->attributes[i].format = (uint8_t)desc->attributes[i].format;
	}
	s[KS_LOGIC] = desc->logic_enable != 0;
	if (s[KS_LOGIC])
		s[KS_LOGIC_OP] = desc->logic_op;
	s[KS_BLEND] = desc->blend_enable && !desc->logic_enable;
	if (s[KS_BLEND])
	{
		s[KS_SRC] = (uint8_t)(desc->blend_src ? desc->blend_src : D3D12_BLEND_ONE);
		s[KS_DST] = (uint8_t)(desc->blend_dst ? desc->blend_dst : D3D12_BLEND_ZERO);
		s[KS_OP] = (uint8_t)(desc->blend_op ? desc->blend_op : D3D12_BLEND_OP_ADD);
		s[KS_SRC_ALPHA] = (uint8_t)(desc->blend_src_alpha ? desc->blend_src_alpha : D3D12_BLEND_ONE);
		s[KS_DST_ALPHA] = (uint8_t)(desc->blend_dst_alpha ? desc->blend_dst_alpha : D3D12_BLEND_ZERO);
		s[KS_OP_ALPHA] = (uint8_t)(desc->blend_op_alpha ? desc->blend_op_alpha : D3D12_BLEND_OP_ADD);
	}
	s[KS_WRITE_MASK] = desc->write_mask;
	if (variant)
	{
		s[KS_DEPTH] = desc->depth_test || desc->depth_write;
		s[KS_DEPTH_WRITE] = desc->depth_write != 0;
		if (s[KS_DEPTH])
			s[KS_DEPTH_FUNC] = (uint8_t)((desc->depth_test && desc->depth_func) ? desc->depth_func : D3D12_COMPARISON_FUNC_ALWAYS);
		s[KS_STENCIL] = desc->stencil_enable != 0;
		if (s[KS_STENCIL])
		{
			s[KS_FAIL] = (uint8_t)(desc->stencil_fail ? desc->stencil_fail : D3D12_STENCIL_OP_KEEP);
			s[KS_DEPTH_FAIL] = (uint8_t)(desc->stencil_depth_fail ? desc->stencil_depth_fail : D3D12_STENCIL_OP_KEEP);
			s[KS_PASS] = (uint8_t)(desc->stencil_pass ? desc->stencil_pass : D3D12_STENCIL_OP_KEEP);
			s[KS_FUNC] = (uint8_t)(desc->stencil_func ? desc->stencil_func : D3D12_COMPARISON_FUNC_ALWAYS);
			s[KS_READ_MASK] = desc->stencil_read_mask;
			s[KS_STENCIL_MASK] = desc->stencil_write_mask;
		}
	}
	s[KS_CULL] = (uint8_t)(desc->cull ? desc->cull : D3D12_CULL_MODE_NONE);
	s[KS_FRONT_CCW] = desc->front_ccw != 0;
	s[KS_DEPTH_CLIP] = desc->depth_clip != 0;
	key_fold(s);
}

/* Whether a kept state has the key's shaders and vertex layout already. */
static bool pso_pair_seen(const pd3d12_t *d, const pd3d12_pipeline_key_t *key)
{
	unsigned i;
	if (key->vs_id == 0 || key->ps_id == 0)
		return false;
	for (i = 0; i < PD3D12_PSO_SLOTS; i++)
	{
		const pd3d12_pipeline_key_t *k = &d->psos[i].key;
		if (d->psos[i].pso != NULL && k->vs_id == key->vs_id && k->ps_id == key->ps_id
				&& k->attribute_count == key->attribute_count
				&& !memcmp(k->attributes, key->attributes, sizeof(key->attributes)))
			return true;
	}
	return false;
}

/* The driver's part, which any thread may run: the device is free-threaded. */
static HRESULT pso_make(ID3D12Device *device, const pd3d12_pipeline_key_t *key, ID3D12RootSignature *root,
		const void *vs, size_t vs_size, const void *ps, size_t ps_size, ID3D12PipelineState **out)
{
	D3D12_GRAPHICS_PIPELINE_STATE_DESC pd;
	D3D12_INPUT_ELEMENT_DESC elements[PD3D12_KEY_ATTRIBUTES];
	D3D12_DEPTH_STENCILOP_DESC face;
	const uint8_t *s = key->state;
	unsigned i;
	HRESULT hr;
	*out = NULL;
	memset(&pd, 0, sizeof(pd));
	memset(elements, 0, sizeof(elements));
	for (i = 0; i < key->attribute_count; i++)
	{
		elements[i].SemanticName = "TEXCOORD";
		elements[i].SemanticIndex = key->attributes[i].location;
		elements[i].Format = (DXGI_FORMAT)key->attributes[i].format;
		elements[i].AlignedByteOffset = key->attributes[i].offset;
		elements[i].InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
	}
	pd.pRootSignature = root;
	pd.VS.pShaderBytecode = vs;
	pd.VS.BytecodeLength = vs_size;
	pd.PS.pShaderBytecode = ps;
	pd.PS.BytecodeLength = ps_size;
	pd.BlendState.RenderTarget[0].BlendEnable = s[KS_BLEND];
	pd.BlendState.RenderTarget[0].LogicOpEnable = s[KS_LOGIC];
	pd.BlendState.RenderTarget[0].SrcBlend = (D3D12_BLEND)(s[KS_SRC] ? s[KS_SRC] : D3D12_BLEND_ONE);
	pd.BlendState.RenderTarget[0].DestBlend = (D3D12_BLEND)(s[KS_DST] ? s[KS_DST] : D3D12_BLEND_ZERO);
	pd.BlendState.RenderTarget[0].BlendOp = (D3D12_BLEND_OP)(s[KS_OP] ? s[KS_OP] : D3D12_BLEND_OP_ADD);
	pd.BlendState.RenderTarget[0].SrcBlendAlpha = (D3D12_BLEND)(s[KS_SRC_ALPHA] ? s[KS_SRC_ALPHA] : D3D12_BLEND_ONE);
	pd.BlendState.RenderTarget[0].DestBlendAlpha = (D3D12_BLEND)(s[KS_DST_ALPHA] ? s[KS_DST_ALPHA] : D3D12_BLEND_ZERO);
	pd.BlendState.RenderTarget[0].BlendOpAlpha = (D3D12_BLEND_OP)(s[KS_OP_ALPHA] ? s[KS_OP_ALPHA] : D3D12_BLEND_OP_ADD);
	pd.BlendState.RenderTarget[0].LogicOp = (D3D12_LOGIC_OP)s[KS_LOGIC_OP];
	pd.BlendState.RenderTarget[0].RenderTargetWriteMask = s[KS_WRITE_MASK];
	pd.SampleMask = 0xffffffffu;
	pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	pd.RasterizerState.CullMode = (D3D12_CULL_MODE)s[KS_CULL];
	pd.RasterizerState.FrontCounterClockwise = s[KS_FRONT_CCW];
	pd.RasterizerState.DepthClipEnable = s[KS_DEPTH_CLIP];
	face.StencilFailOp = (D3D12_STENCIL_OP)(s[KS_FAIL] ? s[KS_FAIL] : D3D12_STENCIL_OP_KEEP);
	face.StencilDepthFailOp = (D3D12_STENCIL_OP)(s[KS_DEPTH_FAIL] ? s[KS_DEPTH_FAIL] : D3D12_STENCIL_OP_KEEP);
	face.StencilPassOp = (D3D12_STENCIL_OP)(s[KS_PASS] ? s[KS_PASS] : D3D12_STENCIL_OP_KEEP);
	face.StencilFunc = (D3D12_COMPARISON_FUNC)(s[KS_FUNC] ? s[KS_FUNC] : D3D12_COMPARISON_FUNC_ALWAYS);
	pd.DepthStencilState.DepthEnable = s[KS_DEPTH];
	pd.DepthStencilState.DepthWriteMask = s[KS_DEPTH_WRITE] ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
	pd.DepthStencilState.DepthFunc = (D3D12_COMPARISON_FUNC)(s[KS_DEPTH_FUNC] ? s[KS_DEPTH_FUNC] : D3D12_COMPARISON_FUNC_ALWAYS);
	pd.DepthStencilState.StencilEnable = s[KS_STENCIL];
	pd.DepthStencilState.StencilReadMask = s[KS_READ_MASK];
	pd.DepthStencilState.StencilWriteMask = s[KS_STENCIL_MASK];
	pd.DepthStencilState.FrontFace = face;
	pd.DepthStencilState.BackFace = face;
	pd.InputLayout.pInputElementDescs = elements;
	pd.InputLayout.NumElements = key->attribute_count;
	pd.PrimitiveTopologyType = (D3D12_PRIMITIVE_TOPOLOGY_TYPE)key->topology_type;
	pd.NumRenderTargets = 1;
	pd.RTVFormats[0] = (DXGI_FORMAT)key->color_format;
	pd.DSVFormat = key->depth ? (DXGI_FORMAT)PD3D12_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_UNKNOWN;
	pd.SampleDesc.Count = 1;
	hr = ID3D12Device_CreateGraphicsPipelineState(device, &pd, &IID_ID3D12PipelineState, (void **)out);
	if (SUCCEEDED(hr) && *out == NULL)
		hr = E_FAIL;
	return hr;
}

/* Made here and now: at load, at device creation, or when no worker can take it. */
static ID3D12PipelineState *pso_build(pd3d12_t *d, const pd3d12_pipeline_key_t *key, pd3d12_layout_t *layout,
		const void *vs, size_t vs_size, const void *ps, size_t ps_size, bool counted)
{
	ID3D12PipelineState *pso = NULL;
	bool seen;
	HRESULT hr;
	if (layout == NULL || vs == NULL || ps == NULL || key->attribute_count > PD3D12_KEY_ATTRIBUTES)
		return NULL;
	seen = counted && d->in_frame && pso_pair_seen(d, key);
	hr = pso_make(d->device, key, layout->root, vs, vs_size, ps, ps_size, &pso);
	d->stats.pipelines++;
	if (counted && d->in_frame)
	{
		/* what a first sight cost the frame, and whether its shaders were new too */
		d->stats.pipelines_in_frame++;
		if (seen)
			d->stats.pipelines_in_frame_seen_pair++;
	}
	if (FAILED(hr))
	{
		pd3d12_logf(d, PD3D12_LOG_ERROR, "D3D12: no pipeline state (%08lx)", (unsigned long)hr);
		return NULL;
	}
	return pso;
}

/* ---- Pipeline states made by the workers ---- */

static DWORD WINAPI job_worker(LPVOID param)
{
	pd3d12_t *d = (pd3d12_t *)param;
	for (;;)
	{
		pd3d12_job_t *job;
		WaitForSingleObject(d->job_sem, INFINITE);
		if (InterlockedCompareExchange(&d->job_quit, 1, 1))
			return 0;
		/* (the semaphore counted one job in for this claim) */
		job = &d->jobs[(unsigned)(InterlockedIncrement(&d->job_claim) - 1) % PD3D12_JOBS_MAX];
		job->hr = pso_make(d->device, &job->key, job->root, job->vs, job->vs_size, job->ps, job->ps_size, &job->pso);
		InterlockedExchange(&job->state, JOB_DONE);
		SetEvent(d->job_event);
	}
}

/* What the workers finished goes to the cache. Never waits. */
static void jobs_collect(pd3d12_t *d)
{
	unsigned i;
	for (i = d->job_head; i != d->job_tail; i++)
	{
		pd3d12_job_t *job = &d->jobs[i % PD3D12_JOBS_MAX];
		if (InterlockedCompareExchange(&job->state, JOB_FREE, JOB_DONE) != JOB_DONE)
			continue;
		ID3D12RootSignature_Release(job->root);
		job->slot->job = 0;
		job->slot->pso = SUCCEEDED(job->hr) ? job->pso : NULL;
		job->slot->failed = job->slot->pso == NULL;
		if (job->slot->failed)
			pd3d12_logf(d, PD3D12_LOG_ERROR, "D3D12: no pipeline state (%08lx)", (unsigned long)job->hr);
		d->stats.pipelines++;
		d->stats.pipelines_worker++;
		if (job->seen)
			d->stats.pipelines_worker_seen_pair++;
	}
	while (d->job_head != d->job_tail && d->jobs[d->job_head % PD3D12_JOBS_MAX].state == JOB_FREE)
		d->job_head++;
}

/* The wait for one state: when what it holds up can be held no longer. */
static void job_wait(pd3d12_t *d, pd3d12_pso_t *slot)
{
	for (;;)
	{
		jobs_collect(d);
		if (slot->job == 0)
			return;
		d->stats.hold_waits++;
		WaitForSingleObject(d->job_event, INFINITE);
	}
}

/* Hands the key to the workers. False when it has to be made here. */
static bool job_queue(pd3d12_t *d, pd3d12_pso_t *slot, const pd3d12_pipeline_key_t *key, pd3d12_layout_t *layout,
		const void *vs, size_t vs_size, const void *ps, size_t ps_size)
{
	pd3d12_job_t *job;
	if (d->worker_count == 0 || !d->in_frame || layout == NULL || vs == NULL || ps == NULL)
		return false;
	if (d->job_tail - d->job_head == PD3D12_JOBS_MAX)
	{
		jobs_collect(d);
		if (d->job_tail - d->job_head == PD3D12_JOBS_MAX)
			return false;
	}
	job = &d->jobs[d->job_tail % PD3D12_JOBS_MAX];
	job->key = *key;
	job->root = layout->root;
	ID3D12RootSignature_AddRef(job->root);
	job->vs = vs;
	job->vs_size = vs_size;
	job->ps = ps;
	job->ps_size = ps_size;
	job->slot = slot;
	job->seen = pso_pair_seen(d, key);
	job->pso = NULL;
	slot->key = *key;
	slot->job = (d->job_tail % PD3D12_JOBS_MAX) + 1;
	slot->failed = false;
	d->pso_count++;
	d->job_tail++;
	InterlockedExchange(&job->state, JOB_QUEUED);
	ReleaseSemaphore(d->job_sem, 1, NULL);
	return true;
}

static void jobs_open(pd3d12_t *d)
{
	SYSTEM_INFO info;
	unsigned i, count;
	d->jobs = (pd3d12_job_t *)calloc(PD3D12_JOBS_MAX, sizeof(*d->jobs));
	d->job_sem = CreateSemaphoreW(NULL, 0, 0x7fffffff, NULL);
	d->job_event = CreateEventW(NULL, FALSE, FALSE, NULL);
	if (d->jobs == NULL || d->job_sem == NULL || d->job_event == NULL)
		return;
	GetSystemInfo(&info);
	count = info.dwNumberOfProcessors > 1 ? (unsigned)info.dwNumberOfProcessors - 1 : 1;
	if (count > PD3D12_WORKERS_MAX)
		count = PD3D12_WORKERS_MAX;
	for (i = 0; i < count; i++)
	{
		d->workers[d->worker_count] = CreateThread(NULL, 0, job_worker, d, 0, NULL);
		if (d->workers[d->worker_count] != NULL)
			d->worker_count++;
	}
}

/* The device goes: what is queued is made first, then the workers leave. */
static void jobs_close(pd3d12_t *d)
{
	unsigned i;
	if (d->worker_count != 0)
	{
		while (d->job_head != d->job_tail)
		{
			jobs_collect(d);
			if (d->job_head != d->job_tail)
				WaitForSingleObject(d->job_event, INFINITE);
		}
		InterlockedExchange(&d->job_quit, 1);
		ReleaseSemaphore(d->job_sem, (LONG)d->worker_count, NULL);
		WaitForMultipleObjects(d->worker_count, d->workers, TRUE, INFINITE);
		for (i = 0; i < d->worker_count; i++)
			CloseHandle(d->workers[i]);
		d->worker_count = 0;
	}
	if (d->job_sem != NULL)
		CloseHandle(d->job_sem);
	if (d->job_event != NULL)
		CloseHandle(d->job_event);
	free(d->jobs);
	d->jobs = NULL;
}

/* The key's place in the cache, or the free place it would go to. */
static pd3d12_pso_t *pso_slot(pd3d12_t *d, const pd3d12_pipeline_key_t *key)
{
	const uint8_t *bytes = (const uint8_t *)key;
	uint32_t hash = 2166136261u;
	unsigned i;
	for (i = 0; i < sizeof(*key); i++)
		hash = (hash ^ bytes[i]) * 16777619u;
	for (i = hash & (PD3D12_PSO_SLOTS - 1); d->psos[i].pso != NULL || d->psos[i].job != 0 || d->psos[i].failed;
			i = (i + 1) & (PD3D12_PSO_SLOTS - 1))
		if (!memcmp(&d->psos[i].key, key, sizeof(*key)))
			break;
	return &d->psos[i];
}

bool pd3d12_pipeline_preload(pd3d12_t *d, const pd3d12_pipeline_key_t *key, pd3d12_layout_t *layout,
		const void *vs, size_t vs_size, const void *ps, size_t ps_size)
{
	pd3d12_pso_t *slot;
	if (key->vs_id == 0 || key->ps_id == 0 || key->layout_id == 0)
		return false;
	slot = pso_slot(d, key);
	if (slot->pso != NULL || slot->job != 0)
		return true;
	if (slot->failed || d->pso_count >= PD3D12_PSO_MAX)
		return false;
	slot->pso = pso_build(d, key, layout, vs, vs_size, ps, ps_size, false);
	if (slot->pso == NULL)
		return false;
	slot->key = *key;
	d->pso_count++;
	return true;
}

unsigned pd3d12_pipeline_keys(pd3d12_t *d, pd3d12_pipeline_key_t *keys, unsigned max)
{
	unsigned i, count = 0;
	jobs_collect(d);
	for (i = 0; i < PD3D12_PSO_SLOTS; i++)
		if (d->psos[i].pso != NULL)
		{
			if (count < max)
				keys[count] = d->psos[i].key;
			count++;
		}
	return count;
}

pd3d12_pipeline_t *pd3d12_pipeline_create(pd3d12_t *d, const pd3d12_pipeline_desc_t *desc)
{
	pd3d12_pipeline_t *p;
	unsigned variant;
	bool named = desc->vs_id != 0 && desc->ps_id != 0 && desc->layout_id != 0;
	if (desc->layout == NULL || desc->vs == NULL || desc->ps == NULL || desc->attribute_count > PD3D12_KEY_ATTRIBUTES)
		return NULL;
	p = (pd3d12_pipeline_t *)calloc(1, sizeof(*p));
	if (p == NULL)
		return NULL;
	p->dead.kind = DEAD_PIPELINE;
	p->layout = desc->layout;
	p->topology = desc->topology;
	p->stride = desc->stride;
	p->spec_param = desc->spec_param;
	p->spec_address = spec_block(d, desc->spec);
	for (variant = 0; variant < 2; variant++)
	{
		pd3d12_pipeline_key_t key;
		pd3d12_pso_t *slot = NULL;
		if (!(desc->targets & (1u << variant)))
			continue;
		key_from_desc(desc, variant, &key);
		if (named)
		{
			slot = pso_slot(d, &key);
			if (slot->pso != NULL)
			{
				p->pso[variant] = slot->pso;
				p->cached[variant] = true;
				continue;
			}
			if (slot->failed)
			{
				dead_free(d, &p->dead);
				return NULL;
			}
			/* a key met inside a frame: a worker makes its state, and the draws
			 * that need it are held until it is there */
			if (slot->job != 0 || (d->pso_count < PD3D12_PSO_MAX
					&& job_queue(d, slot, &key, desc->layout, desc->vs, desc->vs_size, desc->ps, desc->ps_size)))
			{
				p->wait[variant] = slot;
				p->cached[variant] = true;
				continue;
			}
			if (d->pso_count >= PD3D12_PSO_MAX)
			{
				if (!d->warned_psos)
					pd3d12_logf(d, PD3D12_LOG_WARN, "D3D12: more than %u pipeline states: the rest are not kept", (unsigned)PD3D12_PSO_MAX);
				d->warned_psos = true;
				slot = NULL;
			}
		}
		p->pso[variant] = pso_build(d, &key, desc->layout, desc->vs, desc->vs_size, desc->ps, desc->ps_size, true);
		if (p->pso[variant] == NULL)
		{
			dead_free(d, &p->dead);
			return NULL;
		}
		if (slot != NULL)
		{
			slot->key = key;
			slot->pso = p->pso[variant];
			d->pso_count++;
			p->cached[variant] = true;
		}
	}
	return p;
}

void pd3d12_pipeline_release(pd3d12_t *d, pd3d12_pipeline_t *p)
{
	if (p == NULL)
		return;
	if (d->pipeline == p)
		d->pipeline = NULL;
	dead_add(d, &p->dead, DEAD_PIPELINE);
}

/* ---- Drawing ---- */

static pd3d12_texture_t *target_color(const pd3d12_t *d)
{
	return d->target_backbuffer ? d->backbuffers[d->bb_index] : d->target_color;
}

static pd3d12_texture_t *target_depth(const pd3d12_t *d)
{
	return d->target_backbuffer ? d->bb_depth : d->target_depth;
}

static bool target_apply(pd3d12_t *d)
{
	pd3d12_texture_t *c = target_color(d);
	pd3d12_texture_t *z = target_depth(d);
	D3D12_CPU_DESCRIPTOR_HANDLE rtv, dsv;
	if (c == NULL)
		return false;
	barrier(d, c->resource, &c->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
	rtv = heap_cpu(&d->rtv, c->rtv);
	dsv.ptr = 0;
	if (z != NULL)
	{
		barrier(d, z->resource, &z->state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
		dsv = heap_cpu(&d->dsv, z->dsv);
	}
	barriers_flush(d);
	ID3D12GraphicsCommandList_OMSetRenderTargets(d->list, 1, &rtv, FALSE, z != NULL ? &dsv : NULL);
	d->dirty &= ~DIRTY_TARGET;
	return true;
}

void pd3d12_target_size(const pd3d12_t *d, unsigned *w, unsigned *h)
{
	const pd3d12_texture_t *c = target_color(d);
	*w = c != NULL ? c->desc.width : d->bb_width;
	*h = c != NULL ? c->desc.height : d->bb_height;
}

void pd3d12_clear(pd3d12_t *d, unsigned clear, const float *rgba, float z, unsigned stencil)
{
	pd3d12_texture_t *c, *zt;
	if (clear == 0 || !target_apply(d))
		return;
	c = target_color(d);
	zt = target_depth(d);
	d->list_used = true;
	if (clear & PD3D12_CLEAR_COLOR)
		ID3D12GraphicsCommandList_ClearRenderTargetView(d->list, heap_cpu(&d->rtv, c->rtv), rgba, 0, NULL);
	d->list_used = true;
	if (zt != NULL && (clear & (PD3D12_CLEAR_DEPTH | PD3D12_CLEAR_STENCIL)))
		ID3D12GraphicsCommandList_ClearDepthStencilView(d->list, heap_cpu(&d->dsv, zt->dsv),
				(D3D12_CLEAR_FLAGS)(((clear & PD3D12_CLEAR_DEPTH) ? D3D12_CLEAR_FLAG_DEPTH : 0)
				| ((clear & PD3D12_CLEAR_STENCIL) ? D3D12_CLEAR_FLAG_STENCIL : 0)), z, (UINT8)stencil, 0, NULL);
}

void pd3d12_bind_target(pd3d12_t *d, pd3d12_texture_t *color, pd3d12_texture_t *depth,
		unsigned clear, const float *rgba, float z, unsigned stencil)
{
	unsigned w, h;
	d->target_backbuffer = color == NULL;
	d->target_color = color;
	d->target_depth = color != NULL ? depth : NULL;
	d->dirty |= DIRTY_TARGET;
	pd3d12_target_size(d, &w, &h);
	pd3d12_set_viewport(d, 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f);
	pd3d12_set_scissor(d, 0, 0, (int)w, (int)h);
	if (clear != 0)
		pd3d12_clear(d, clear, rgba, z, stencil);
}

void pd3d12_bind_pipeline(pd3d12_t *d, pd3d12_pipeline_t *p)
{
	d->pipeline = p;
	if (p != NULL && p->spec_param < PD3D12_PARAMS_MAX && d->params[p->spec_param].address != p->spec_address)
	{
		d->params[p->spec_param].address = p->spec_address;
		d->param_dirty |= 1u << p->spec_param;
	}
}

void pd3d12_bind_texture(pd3d12_t *d, unsigned param, pd3d12_texture_t *t)
{
	if (param < PD3D12_PARAMS_MAX && d->params[param].texture != t)
	{
		d->params[param].texture = t;
		d->param_dirty |= 1u << param;
	}
}

pd3d12_texture_t *pd3d12_bound_texture(const pd3d12_t *d, unsigned param)
{
	return param < PD3D12_PARAMS_MAX ? d->params[param].texture : NULL;
}

void pd3d12_bind_sampler(pd3d12_t *d, unsigned param, unsigned sampler)
{
	if (param < PD3D12_PARAMS_MAX && d->params[param].sampler != sampler)
	{
		d->params[param].sampler = sampler;
		d->param_dirty |= 1u << param;
	}
}

void pd3d12_bind_constants(pd3d12_t *d, unsigned param, uint64_t address)
{
	if (param < PD3D12_PARAMS_MAX && d->params[param].address != address)
	{
		d->params[param].address = address;
		d->param_dirty |= 1u << param;
	}
}

void pd3d12_bind_vertex_buffer(pd3d12_t *d, pd3d12_buffer_t *b, size_t offset)
{
	d->vb = b;
	d->vb_offset = offset;
	d->dirty |= DIRTY_VB;
}

void pd3d12_bind_index_buffer(pd3d12_t *d, pd3d12_buffer_t *b, size_t offset)
{
	d->ib = b;
	d->ib_offset = offset;
	d->dirty |= DIRTY_IB;
}

void pd3d12_bind_vertices(pd3d12_t *d, uint64_t address, size_t size)
{
	d->vb = NULL;
	d->vb_address = address;
	d->vb_size = size;
	d->dirty |= DIRTY_VB;
}

void pd3d12_bind_indices(pd3d12_t *d, uint64_t address, size_t size)
{
	d->ib = NULL;
	d->ib_address = address;
	d->ib_size = size;
	d->dirty |= DIRTY_IB;
}

void pd3d12_set_viewport(pd3d12_t *d, float x, float y, float w, float h, float min_z, float max_z)
{
	d->viewport.TopLeftX = x;
	d->viewport.TopLeftY = y;
	d->viewport.Width = w;
	d->viewport.Height = h;
	d->viewport.MinDepth = min_z;
	d->viewport.MaxDepth = max_z;
	d->dirty |= DIRTY_VIEWPORT;
}

void pd3d12_set_scissor(pd3d12_t *d, int x, int y, int w, int h)
{
	d->scissor.left = x < 0 ? 0 : x;
	d->scissor.top = y < 0 ? 0 : y;
	d->scissor.right = x + w;
	d->scissor.bottom = y + h;
	d->dirty |= DIRTY_SCISSOR;
}

void pd3d12_set_blend_factor(pd3d12_t *d, const float *rgba)
{
	memcpy(d->blend_factor, rgba, sizeof(d->blend_factor));
	d->dirty |= DIRTY_BLEND;
}

void pd3d12_set_stencil_ref(pd3d12_t *d, unsigned ref)
{
	if (d->stencil_ref != ref)
	{
		d->stencil_ref = ref;
		d->dirty |= DIRTY_STENCIL;
	}
}

/* What changed since the last draw, to the list. */
#define APPLY_NONE  0
#define APPLY_READY 1
#define APPLY_HELD  2 /* d->pending has the draw, but for its counts */

static int apply(pd3d12_t *d, bool indexed)
{
	pd3d12_pipeline_t *p = d->pipeline;
	const pd3d12_layout_t *l;
	const pd3d12_texture_t *color, *depth;
	ID3D12PipelineState *pso;
	pd3d12_pso_t *held = NULL;
	unsigned i, mask;
	if (p == NULL)
		return APPLY_NONE;
	if ((d->dirty & DIRTY_TARGET) && !target_apply(d))
		return APPLY_NONE;
	l = p->layout;
	color = target_color(d);
	depth = target_depth(d);
	pso = p->pso[depth != NULL ? 1 : 0];
	if (pso == NULL)
	{
		pd3d12_pso_t *wait = p->wait[depth != NULL ? 1 : 0];
		if (wait == NULL)
			return false;
		if (wait->job != 0)
			jobs_collect(d);
		if (wait->job != 0 && (d->held_count + 4 > PD3D12_HELD_MAX || d->list_free_count < 4))
		{
			/* no room to hold more: the wait, for what is held and for this */
			hold_drain(d, true);
			job_wait(d, wait);
		}
		if (wait->job == 0)
		{
			pso = p->pso[depth != NULL ? 1 : 0] = wait->pso;
			if (pso == NULL)
				return false;
		}
		else
			held = wait;
	}
	/* a texture that was drawn into or written since it was bound */
	for (i = 0; i < l->count; i++)
	{
		pd3d12_texture_t *t = d->params[i].texture;
		if ((l->kind[i] == PD3D12_BIND_TEXTURE || l->kind[i] == PD3D12_BIND_TEXTURE_ARRAY) && t != NULL && t != color && t != depth
				&& (t->state & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) == 0)
			barrier(d, t->resource, &t->state, PD3D12_STATE_SHADER);
	}
	if (d->dirty & DIRTY_VB)
	{
		D3D12_VERTEX_BUFFER_VIEW view;
		if (d->vb != NULL)
		{
			view.BufferLocation = buffer_address(d, d->vb) + d->vb_offset;
			view.SizeInBytes = (UINT)(d->vb->size - d->vb_offset);
		}
		else
		{
			view.BufferLocation = d->vb_address;
			view.SizeInBytes = (UINT)d->vb_size;
		}
		view.StrideInBytes = p->stride;
		d->bound_stride = p->stride;
		ID3D12GraphicsCommandList_IASetVertexBuffers(d->list, 0, 1, &view);
		d->vb_address = view.BufferLocation;
		d->vb_size = view.SizeInBytes;
	}
	else if (d->bound_stride != p->stride)
	{
		D3D12_VERTEX_BUFFER_VIEW view;
		view.BufferLocation = d->vb_address;
		view.SizeInBytes = (UINT)d->vb_size;
		view.StrideInBytes = p->stride;
		d->bound_stride = p->stride;
		ID3D12GraphicsCommandList_IASetVertexBuffers(d->list, 0, 1, &view);
	}
	if (indexed && (d->dirty & DIRTY_IB))
	{
		D3D12_INDEX_BUFFER_VIEW view;
		if (d->ib != NULL)
		{
			view.BufferLocation = buffer_address(d, d->ib) + d->ib_offset;
			view.SizeInBytes = (UINT)(d->ib->size - d->ib_offset);
		}
		else
		{
			view.BufferLocation = d->ib_address;
			view.SizeInBytes = (UINT)d->ib_size;
		}
		view.Format = DXGI_FORMAT_R16_UINT;
		ID3D12GraphicsCommandList_IASetIndexBuffer(d->list, &view);
		d->ib_address = view.BufferLocation;
		d->ib_size = view.SizeInBytes;
		d->dirty &= ~DIRTY_IB;
	}
	barriers_flush(d);
	if (held != NULL)
	{
		/* The list has the resource states the draw needs; the draw itself is
		 * kept as it stands, for a list of its own once its state is made. */
		pd3d12_held_draw_t *h = &d->pending;
		h->state = held;
		h->root = l->root;
		h->topology = p->topology;
		h->rtv = heap_cpu(&d->rtv, color->rtv);
		h->has_dsv = depth != NULL;
		if (depth != NULL)
			h->dsv = heap_cpu(&d->dsv, depth->dsv);
		h->vb.BufferLocation = d->vb_address;
		h->vb.SizeInBytes = (UINT)d->vb_size;
		h->vb.StrideInBytes = p->stride;
		h->ib.BufferLocation = d->ib_address;
		h->ib.SizeInBytes = (UINT)d->ib_size;
		h->ib.Format = DXGI_FORMAT_R16_UINT;
		h->indexed = indexed;
		h->param_count = l->count;
		for (i = 0; i < l->count; i++)
		{
			h->kinds[i] = (uint8_t)l->kind[i];
			if (l->kind[i] == PD3D12_BIND_CONSTANTS)
				h->params[i] = d->params[i].address;
			else if (l->kind[i] == PD3D12_BIND_TEXTURE_ARRAY)
				h->params[i] = heap_gpu(&d->srv, (d->params[i].texture != NULL && d->params[i].texture->srv_array >= 0)
						? d->params[i].texture->srv_array : 1).ptr;
			else if (l->kind[i] == PD3D12_BIND_TEXTURE)
				h->params[i] = heap_gpu(&d->srv, d->params[i].texture != NULL ? d->params[i].texture->srv : 0).ptr;
			else
				h->params[i] = heap_gpu(&d->samp, d->params[i].sampler < d->sampler_count ? (int)d->params[i].sampler : 0).ptr;
		}
		h->viewport = d->viewport;
		h->scissor = d->scissor;
		memcpy(h->blend_factor, d->blend_factor, sizeof(h->blend_factor));
		h->stencil_ref = d->stencil_ref;
		return APPLY_HELD;
	}
	if (d->bound_pso != pso)
	{
		ID3D12GraphicsCommandList_SetPipelineState(d->list, pso);
		d->bound_pso = pso;
	}
	if (d->bound_root != l->root)
	{
		ID3D12GraphicsCommandList_SetGraphicsRootSignature(d->list, l->root);
		d->bound_root = l->root;
		d->param_dirty = ~0u;
	}
	if (d->bound_topology != p->topology)
	{
		ID3D12GraphicsCommandList_IASetPrimitiveTopology(d->list, (D3D12_PRIMITIVE_TOPOLOGY)p->topology);
		d->bound_topology = p->topology;
	}
	mask = d->param_dirty;
	for (i = 0; i < l->count && mask != 0; i++, mask >>= 1)
	{
		if (!(mask & 1))
			continue;
		if (l->kind[i] == PD3D12_BIND_CONSTANTS)
		{
			if (d->params[i].address != 0)
				ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d->list, i, d->params[i].address);
		}
		else if (l->kind[i] == PD3D12_BIND_TEXTURE_ARRAY)
			ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(d->list, i,
					heap_gpu(&d->srv, (d->params[i].texture != NULL && d->params[i].texture->srv_array >= 0)
							? d->params[i].texture->srv_array : 1));
		else if (l->kind[i] == PD3D12_BIND_TEXTURE)
			ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(d->list, i,
					heap_gpu(&d->srv, d->params[i].texture != NULL ? d->params[i].texture->srv : 0));
		else
			ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(d->list, i,
					heap_gpu(&d->samp, d->params[i].sampler < d->sampler_count ? (int)d->params[i].sampler : 0));
	}
	d->param_dirty = 0;
	if (d->dirty & DIRTY_VIEWPORT)
		ID3D12GraphicsCommandList_RSSetViewports(d->list, 1, &d->viewport);
	if (d->dirty & DIRTY_SCISSOR)
		ID3D12GraphicsCommandList_RSSetScissorRects(d->list, 1, &d->scissor);
	if (d->dirty & DIRTY_BLEND)
		ID3D12GraphicsCommandList_OMSetBlendFactor(d->list, d->blend_factor);
	if (d->dirty & DIRTY_STENCIL)
		ID3D12GraphicsCommandList_OMSetStencilRef(d->list, d->stencil_ref);
	d->dirty &= DIRTY_IB;
	return APPLY_READY;
}

/* A held draw in a list of its own, sent at once: its turn has come. */
static void hold_replay(pd3d12_t *d, const pd3d12_held_draw_t *h)
{
	ID3D12DescriptorHeap *heaps[2];
	ID3D12GraphicsCommandList *list;
	int index = list_take(d);
	unsigned i;
	list = d->lists[index];
	/* (its allocator starts over when the queue has run all it recorded) */
	if (ID3D12Fence_GetCompletedValue(d->fence) >= d->replay_fence)
		ID3D12CommandAllocator_Reset(d->replay_allocator);
	ID3D12GraphicsCommandList_Reset(list, d->replay_allocator, h->state->pso);
	heaps[0] = d->srv.heap;
	heaps[1] = d->samp.heap;
	ID3D12GraphicsCommandList_SetDescriptorHeaps(list, 2, heaps);
	ID3D12GraphicsCommandList_OMSetRenderTargets(list, 1, &h->rtv, FALSE, h->has_dsv ? &h->dsv : NULL);
	ID3D12GraphicsCommandList_IASetVertexBuffers(list, 0, 1, &h->vb);
	if (h->indexed)
		ID3D12GraphicsCommandList_IASetIndexBuffer(list, &h->ib);
	ID3D12GraphicsCommandList_SetGraphicsRootSignature(list, h->root);
	ID3D12GraphicsCommandList_IASetPrimitiveTopology(list, (D3D12_PRIMITIVE_TOPOLOGY)h->topology);
	for (i = 0; i < h->param_count; i++)
	{
		if (h->kinds[i] == PD3D12_BIND_CONSTANTS)
		{
			if (h->params[i] != 0)
				ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(list, i, h->params[i]);
		}
		else
		{
			D3D12_GPU_DESCRIPTOR_HANDLE handle;
			handle.ptr = h->params[i];
			ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(list, i, handle);
		}
	}
	ID3D12GraphicsCommandList_RSSetViewports(list, 1, &h->viewport);
	ID3D12GraphicsCommandList_RSSetScissorRects(list, 1, &h->scissor);
	ID3D12GraphicsCommandList_OMSetBlendFactor(list, h->blend_factor);
	ID3D12GraphicsCommandList_OMSetStencilRef(list, h->stencil_ref);
	if (h->indexed)
		ID3D12GraphicsCommandList_DrawIndexedInstanced(list, h->count, 1, h->first, h->base_vertex, 0);
	else
		ID3D12GraphicsCommandList_DrawInstanced(list, h->count, 1, h->first, 0);
	ID3D12GraphicsCommandList_Close(list);
	list_send(d, index, NULL);
	d->replay_fence = d->submitted;
}

/* Sends what is held, in order, as far as the pipeline states are made.
 * block: waits for them. True when nothing is held any more. */
static bool hold_drain(pd3d12_t *d, bool block)
{
	if (d->held_count != 0)
		jobs_collect(d);
	while (d->held_count != 0)
	{
		pd3d12_held_t *h = &d->held[d->held_head];
		if (h->list >= 0)
		{
			d->slots[h->slot].held--;
			list_send(d, h->list, &d->slots[h->slot]);
		}
		else
		{
			if (h->draw.state->job != 0)
			{
				if (!block)
					return false;
				job_wait(d, h->draw.state);
			}
			/* (a state that could not be made: its draws are not drawn) */
			if (h->draw.state->pso != NULL)
				hold_replay(d, &h->draw);
		}
		d->held_head = (d->held_head + 1) % PD3D12_HELD_MAX;
		d->held_count--;
	}
	return true;
}

/* d->pending waits for its pipeline state: the list ends before it and
 * another begins after it, so that nothing is drawn out of turn and the
 * thread goes on. */
static void hold_draw(pd3d12_t *d)
{
	pd3d12_held_t *h;
	/* (a list with nothing in it yet stays the one recorded: it is sent
	 * after what is held anyway) */
	bool split = d->list_used;
	if (split)
		submit(d);
	h = &d->held[(d->held_head + d->held_count) % PD3D12_HELD_MAX];
	h->list = -1;
	h->draw = d->pending;
	d->held_count++;
	d->stats.draws_held++;
	if (split)
		list_open(d);
}

void pd3d12_draw(pd3d12_t *d, unsigned count, unsigned first)
{
	int how = apply(d, false);
	if (how == APPLY_READY)
	{
		d->list_used = true;
		ID3D12GraphicsCommandList_DrawInstanced(d->list, count, 1, first, 0);
	}
	else if (how == APPLY_HELD)
	{
		d->pending.count = count;
		d->pending.first = first;
		d->pending.base_vertex = 0;
		hold_draw(d);
	}
}

void pd3d12_draw_indexed(pd3d12_t *d, unsigned count, unsigned first, int base_vertex)
{
	int how = apply(d, true);
	if (how == APPLY_READY)
	{
		d->list_used = true;
		ID3D12GraphicsCommandList_DrawIndexedInstanced(d->list, count, 1, first, base_vertex, 0);
	}
	else if (how == APPLY_HELD)
	{
		d->pending.count = count;
		d->pending.first = first;
		d->pending.base_vertex = base_vertex;
		hold_draw(d);
	}
}

bool pd3d12_held(const pd3d12_t *d)
{
	return d->held_count != 0;
}

/* As slot_acquire picks: an allocator the queue is done with, or room for one more. */
bool pd3d12_queue_behind(const pd3d12_t *d)
{
	UINT64 done;
	unsigned i;
	if (d->slot_count < PD3D12_SLOTS_MAX)
		return false;
	done = ID3D12Fence_GetCompletedValue(d->fence);
	for (i = 0; i < d->slot_count; i++)
		if (i != d->slot && d->slots[i].held == 0 && d->slots[i].fence <= done)
			return false;
	return true;
}

/* ---- The frame ---- */

static void backbuffers_release(pd3d12_t *d)
{
	unsigned i;
	for (i = 0; i < PD3D12_BACKBUFFERS_MAX; i++)
		if (d->backbuffers[i] != NULL)
		{
			/* (the frontend may still read the frames it was handed) */
			pd3d12_texture_retire(d, d->backbuffers[i]);
			d->backbuffers[i] = NULL;
		}
	if (d->bb_depth != NULL)
		pd3d12_texture_release(d, d->bb_depth);
	d->bb_depth = NULL;
}

static pd3d12_texture_t *backbuffer_new(pd3d12_t *d)
{
	pd3d12_texture_desc_t desc;
	memset(&desc, 0, sizeof(desc));
	desc.width = d->bb_width;
	desc.height = d->bb_height;
	desc.format = d->bb_format;
	desc.flags = PD3D12_TEX_RENDER_TARGET;
	return texture_new(d, &desc, d->iface.required_state);
}

bool pd3d12_backbuffer_size(pd3d12_t *d, unsigned width, unsigned height, unsigned format, unsigned flags)
{
	unsigned mask = d->v2 ? d->iface.get_sync_index_mask(d->iface.handle) : 1, i;
	bool ok = true;
	for (d->retire_frames = 0, i = mask; i != 0; i >>= 1)
		d->retire_frames += 2 * (i & 1);
	if (d->retire_frames < 4)
		d->retire_frames = 4;
	if (width == 0 || height == 0)
	{
		backbuffers_release(d);
		d->bb_width = d->bb_height = 0;
		return true;
	}
	if (width != d->bb_width || height != d->bb_height || format != d->bb_format || flags != d->bb_flags)
	{
		backbuffers_release(d);
		d->bb_width = width;
		d->bb_height = height;
		d->bb_format = format;
		d->bb_flags = flags;
		if (d->target_backbuffer)
			d->dirty |= DIRTY_TARGET;
	}
	for (i = 0; i < PD3D12_BACKBUFFERS_MAX; i++)
		if ((mask & (1u << i)) && d->backbuffers[i] == NULL)
		{
			d->backbuffers[i] = backbuffer_new(d);
			ok = ok && d->backbuffers[i] != NULL;
		}
	if ((flags & PD3D12_BACKBUFFER_DEPTH) && d->bb_depth == NULL)
	{
		pd3d12_texture_desc_t desc;
		memset(&desc, 0, sizeof(desc));
		desc.width = width;
		desc.height = height;
		desc.format = PD3D12_FORMAT_D24_UNORM_S8_UINT;
		desc.flags = PD3D12_TEX_DEPTH;
		d->bb_depth = texture_new(d, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE);
		ok = ok && d->bb_depth != NULL;
	}
	return ok;
}

void pd3d12_frame_begin(pd3d12_t *d)
{
	unsigned index = 0;
	if (d->v2)
	{
		index = d->iface.get_sync_index(d->iface.handle);
		if (index >= PD3D12_BACKBUFFERS_MAX)
			index = 0;
		/* the frontend's wait: until it is done with this index's texture */
		d->iface.wait_sync_index(d->iface.handle);
	}
	if (index != d->bb_index)
	{
		d->bb_index = index;
		if (d->target_backbuffer)
			d->dirty |= DIRTY_TARGET;
	}
	/* (an index the mask did not announce) */
	if (d->backbuffers[index] == NULL && d->bb_width != 0)
		d->backbuffers[index] = backbuffer_new(d);
	hold_drain(d, false);
	d->in_frame = true;
}

bool pd3d12_frame_end(pd3d12_t *d)
{
	pd3d12_texture_t *bb = d->backbuffers[d->bb_index];
	d->in_frame = false;
	if (d->retired_count != 0)
		retired_age(d, false);
	if (bb == NULL)
	{
		pd3d12_flush(d);
		return false;
	}
	if (!hold_drain(d, false))
	{
		/* A draw of this frame waits for its pipeline state. The frame is not
		 * handed over: the frontend shows the last one again, and the lists
		 * are sent when the state is there. */
		d->stats.frames_held++;
		pd3d12_flush(d);
		return false;
	}
	barrier(d, bb->resource, &bb->state, d->iface.required_state);
	submit(d);
	if (d->v2)
		d->iface.set_texture_fenced(d->iface.handle, bb->resource, (DXGI_FORMAT)d->bb_format, d->fence, d->submitted);
	else
		/* the frontend copies it in video_refresh, on this queue, after the list */
		d->iface.set_texture(d->iface.handle, bb->resource, (DXGI_FORMAT)d->bb_format);
	d->stats.frames++;
	recycle_age(d);
	slot_acquire(d);
	return true;
}

unsigned pd3d12_frame_index(const pd3d12_t *d, unsigned *mask)
{
	if (mask != NULL)
		*mask = (d->v2 ? d->iface.get_sync_index_mask(d->iface.handle) : 1) | (1u << d->bb_index);
	return d->bb_index;
}

void pd3d12_bound_save(const pd3d12_t *d, pd3d12_bound_t *b)
{
	unsigned i;
	b->backbuffer = d->target_backbuffer;
	b->color = d->target_color;
	b->depth = d->target_depth;
	b->pipeline = d->pipeline;
	for (i = 0; i < PD3D12_PARAMS_MAX; i++)
	{
		b->textures[i] = d->params[i].texture;
		b->addresses[i] = d->params[i].address;
		b->samplers[i] = d->params[i].sampler;
	}
	b->vb = d->vb;
	b->ib = d->ib;
	b->vb_address = d->vb_address;
	b->ib_address = d->ib_address;
	b->vb_size = d->vb_size;
	b->ib_size = d->ib_size;
	b->vb_offset = d->vb_offset;
	b->ib_offset = d->ib_offset;
	b->viewport[0] = d->viewport.TopLeftX;
	b->viewport[1] = d->viewport.TopLeftY;
	b->viewport[2] = d->viewport.Width;
	b->viewport[3] = d->viewport.Height;
	b->viewport[4] = d->viewport.MinDepth;
	b->viewport[5] = d->viewport.MaxDepth;
	b->scissor[0] = (int)d->scissor.left;
	b->scissor[1] = (int)d->scissor.top;
	b->scissor[2] = (int)d->scissor.right;
	b->scissor[3] = (int)d->scissor.bottom;
}

void pd3d12_bound_restore(pd3d12_t *d, const pd3d12_bound_t *b)
{
	unsigned i;
	d->target_backbuffer = b->backbuffer;
	d->target_color = b->color;
	d->target_depth = b->depth;
	d->pipeline = b->pipeline;
	for (i = 0; i < PD3D12_PARAMS_MAX; i++)
	{
		d->params[i].texture = b->textures[i];
		d->params[i].address = b->addresses[i];
		d->params[i].sampler = b->samplers[i];
	}
	d->vb = b->vb;
	d->ib = b->ib;
	d->vb_address = b->vb_address;
	d->ib_address = b->ib_address;
	d->vb_size = b->vb_size;
	d->ib_size = b->ib_size;
	d->vb_offset = b->vb_offset;
	d->ib_offset = b->ib_offset;
	d->viewport.TopLeftX = b->viewport[0];
	d->viewport.TopLeftY = b->viewport[1];
	d->viewport.Width = b->viewport[2];
	d->viewport.Height = b->viewport[3];
	d->viewport.MinDepth = b->viewport[4];
	d->viewport.MaxDepth = b->viewport[5];
	d->scissor.left = b->scissor[0];
	d->scissor.top = b->scissor[1];
	d->scissor.right = b->scissor[2];
	d->scissor.bottom = b->scissor[3];
	d->dirty |= DIRTY_TARGET | DIRTY_VIEWPORT | DIRTY_SCISSOR | DIRTY_VB | DIRTY_IB;
	d->param_dirty = ~0u;
}

unsigned pd3d12_serial(const pd3d12_t *d)
{
	return d->serial;
}

void pd3d12_texture_size(const pd3d12_texture_t *t, unsigned *w, unsigned *h)
{
	*w = t->desc.width;
	*h = t->desc.height;
}

/* ---- The device ---- */

const pd3d12_stats_t *pd3d12_stats(const pd3d12_t *d)
{
	return &d->stats;
}

unsigned pd3d12_interface_version(const pd3d12_t *d)
{
	return d->v2 ? 2 : 1;
}

pd3d12_t *pd3d12_create(const struct retro_hw_render_interface_d3d12 *iface, pd3d12_log_t log, void *user)
{
	pd3d12_t *d;
	D3D12_SHADER_RESOURCE_VIEW_DESC view;
	pd3d12_sampler_desc_t sampler;
	D3D12_RANGE none;
	HMODULE module;
	void *map = NULL;
	unsigned i;
	if (iface == NULL || iface->device == NULL || iface->queue == NULL)
		return NULL;
	d = (pd3d12_t *)calloc(1, sizeof(*d));
	if (d == NULL)
		return NULL;
	d->psos = (pd3d12_pso_t *)calloc(PD3D12_PSO_SLOTS, sizeof(*d->psos));
	if (d->psos == NULL)
	{
		free(d);
		return NULL;
	}
	d->log = log;
	d->user = user;
	/* a version 1 frontend's structure ends where version 2 begins */
	memcpy(&d->iface, iface, iface->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2
			? sizeof(d->iface) : offsetof(struct retro_hw_render_interface_d3d12, get_sync_index));
	d->v2 = iface->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2
			&& iface->get_sync_index != NULL && iface->get_sync_index_mask != NULL
			&& iface->wait_sync_index != NULL && iface->set_texture_fenced != NULL;
	d->device = iface->device;
	d->queue = iface->queue;
	d->target_backbuffer = true;
	d->retire_frames = 2 * PD3D12_SLOTS_MIN;
	ID3D12Device_AddRef(d->device);
	ID3D12CommandQueue_AddRef(d->queue);
	/* (the frontend made its device with it: it is loaded) */
	module = GetModuleHandleA("d3d12.dll");
	if (module != NULL)
		d->serialize = (pd3d12_serialize_t)GetProcAddress(module, "D3D12SerializeRootSignature");
	d->event = CreateEventA(NULL, FALSE, FALSE, NULL);
	none.Begin = 0;
	none.End = 0;
	if ((!d->v2 && iface->set_texture == NULL) || d->serialize == NULL || d->event == NULL
			|| FAILED(ID3D12Device_CreateFence(d->device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&d->fence))
			|| !heap_open(d, &d->srv, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, PD3D12_SRV_MAX, true)
			|| !heap_open(d, &d->samp, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, PD3D12_SAMPLERS_MAX, true)
			|| !heap_open(d, &d->rtv, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, PD3D12_RTV_MAX, false)
			|| !heap_open(d, &d->dsv, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, PD3D12_DSV_MAX, false)
			|| !buffer_resource(d, D3D12_HEAP_TYPE_UPLOAD, PD3D12_SPEC_BLOCKS * PD3D12_SPEC_BYTES,
					D3D12_RESOURCE_STATE_GENERIC_READ, &d->spec)
			|| FAILED(ID3D12Resource_Map(d->spec, 0, &none, &map)) || map == NULL)
	{
		pd3d12_logf(d, PD3D12_LOG_ERROR, "D3D12: the device core could not be set up");
		pd3d12_destroy(d);
		return NULL;
	}
	d->spec_map = (uint8_t *)map;
	d->spec_address = ID3D12Resource_GetGPUVirtualAddress(d->spec);
	/* block 0: every word zero */
	memset(d->spec_map, 0, PD3D12_SPEC_BYTES);
	d->spec_count = 1;
	for (i = 0; i < PD3D12_SLOTS_MIN; i++)
	{
		if (!slot_open(d, &d->slots[i]))
		{
			pd3d12_destroy(d);
			return NULL;
		}
		d->slot_count++;
	}
	/* Every list there will be: a new one starts recording, so all but the
	 * first are closed at once. */
	d->held = (pd3d12_held_t *)calloc(PD3D12_HELD_MAX, sizeof(*d->held));
	if (d->held == NULL || FAILED(ID3D12Device_CreateCommandAllocator(d->device, D3D12_COMMAND_LIST_TYPE_DIRECT,
			&IID_ID3D12CommandAllocator, (void **)&d->replay_allocator)))
	{
		pd3d12_destroy(d);
		return NULL;
	}
	for (i = 0; i < PD3D12_LISTS_MAX; i++)
	{
		if (FAILED(ID3D12Device_CreateCommandList(d->device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
				i == 0 ? d->slots[0].allocator : d->replay_allocator, NULL,
				&IID_ID3D12GraphicsCommandList, (void **)&d->lists[i])))
		{
			pd3d12_destroy(d);
			return NULL;
		}
		d->list_count++;
		if (i != 0)
		{
			ID3D12GraphicsCommandList_Close(d->lists[i]);
			d->list_free[d->list_free_count++] = (int)i;
		}
	}
	d->list = d->lists[0];
	d->list_index = 0;
	jobs_open(d);
	/* descriptor 0: the texture of a parameter nothing is bound to */
	heap_take(&d->srv);
	memset(&view, 0, sizeof(view));
	view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	view.Texture2D.MipLevels = 1;
	ID3D12Device_CreateShaderResourceView(d->device, NULL, &view, heap_cpu(&d->srv, 0));
	/* descriptor 1: the same for an array */
	heap_take(&d->srv);
	memset(&view.Texture2DArray, 0, sizeof(view.Texture2DArray));
	view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
	view.Texture2DArray.MipLevels = 1;
	view.Texture2DArray.ArraySize = 1;
	ID3D12Device_CreateShaderResourceView(d->device, NULL, &view, heap_cpu(&d->srv, 1));
	/* sampler 0: nearest, clamped */
	memset(&sampler, 0, sizeof(sampler));
	sampler.filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
	sampler.address[0] = sampler.address[1] = sampler.address[2] = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	pd3d12_sampler(d, &sampler);
	list_start(d);
	pd3d12_logf(d, PD3D12_LOG_INFO, "D3D12: interface version %u, frontend state %u", d->v2 ? 2u : 1u, (unsigned)iface->required_state);
	return d;
}

void pd3d12_destroy(pd3d12_t *d)
{
	unsigned i;
	if (d == NULL)
		return;
	if (d->list != NULL && d->fence != NULL)
	{
		/* what was recorded and never sent still holds its resources */
		if (d->list != NULL)
			submit(d);
		hold_drain(d, true);
		wait_fence(d, d->submitted);
	}
	jobs_close(d);
	pd3d12_logf(d, PD3D12_LOG_INFO, "D3D12: %u frames, %u pipeline states made, %u of them inside a frame, %u waits",
			d->stats.frames, d->stats.pipelines, d->stats.pipelines_in_frame, d->stats.fence_waits);
	if (d->stats.fence_waits)
		pd3d12_logf(d, PD3D12_LOG_INFO, "D3D12: of the waits, %u were for an allocator the queue still had",
				d->stats.slot_waits);
	if (d->stats.textures_made || d->stats.textures_reused)
		pd3d12_logf(d, PD3D12_LOG_INFO, "D3D12: %u textures made, %u more uploaded into one that was released",
				d->stats.textures_made, d->stats.textures_reused);
	if (d->stats.pipelines_worker)
		pd3d12_logf(d, PD3D12_LOG_INFO, "D3D12: %u states made by the workers, %u of them for shaders seen before; %u draws and %u frames held, %u waits for a state",
				d->stats.pipelines_worker,
				d->stats.pipelines_worker_seen_pair, d->stats.draws_held, d->stats.frames_held, d->stats.hold_waits);
	if (d->stats.pipelines_in_frame)
		pd3d12_logf(d, PD3D12_LOG_INFO, "D3D12: %u of the states made inside a frame had shaders seen before",
				d->stats.pipelines_in_frame_seen_pair);
	for (i = 0; i < PD3D12_PSO_SLOTS; i++)
		if (d->psos[i].pso != NULL)
			ID3D12PipelineState_Release(d->psos[i].pso);
	free(d->psos);
	backbuffers_release(d);
	retired_age(d, true);
	for (i = 0; i < d->recycle_count; i++)
		dead_add(d, &d->recycle[i]->dead, DEAD_TEXTURE);
	d->recycle_count = 0;
	dead_reap(d, ~(UINT64)0);
	for (i = 0; i < d->list_count; i++)
		ID3D12GraphicsCommandList_Release(d->lists[i]);
	if (d->replay_allocator != NULL)
		ID3D12CommandAllocator_Release(d->replay_allocator);
	free(d->held);
	for (i = 0; i < PD3D12_SLOTS_MAX; i++)
		slot_close(&d->slots[i]);
	readback_unmap(d);
	if (d->readback != NULL)
		ID3D12Resource_Release(d->readback);
	for (i = 0; i < PD3D12_READS_MAX; i++)
	{
		read_unmap(&d->reads[i]);
		if (d->reads[i].buffer != NULL)
			ID3D12Resource_Release(d->reads[i].buffer);
	}
	if (d->spec != NULL)
		ID3D12Resource_Release(d->spec);
	heap_close(&d->srv);
	heap_close(&d->samp);
	heap_close(&d->rtv);
	heap_close(&d->dsv);
	if (d->fence != NULL)
		ID3D12Fence_Release(d->fence);
	if (d->event != NULL)
		CloseHandle(d->event);
	ID3D12CommandQueue_Release(d->queue);
	ID3D12Device_Release(d->device);
	free(d);
}
