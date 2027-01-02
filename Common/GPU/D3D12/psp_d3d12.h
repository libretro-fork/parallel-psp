/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef COMMON_GPU_D3D12_PSP_D3D12_H
#define COMMON_GPU_D3D12_PSP_D3D12_H

/* The Direct3D 12 device core: one command list recording on the frontend's
 * device and queue, an upload ring per command allocator, descriptor heaps,
 * resource states, pipeline states made ahead, readback and the hand-over of
 * the frame through the libretro Direct3D 12 interface (both versions).
 *
 * One thread. Nothing here takes a lock or sleeps; the only waits are the ones a
 * synchronous readback and the teardown need, and the frontend's own
 * wait_sync_index. A list is always recording: textures and buffers can be made
 * and filled outside a frame.
 *
 * Formats, comparison functions, blend factors and the like are Direct3D 12's
 * own values (DXGI_FORMAT, D3D12_BLEND, ...) as plain integers, so this header
 * needs no Windows header.
 *
 * The Nintendo Switch's deko3d has a device core of its own behind this header
 * (Common/GPU/Deko3D/psp_deko3d.c, docs/deko3d.md), which takes Direct3D's
 * values as they are here: a build has the one or the other. C89. */

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

#ifdef HAVE_DEKO3D
#define PD3D12_INTERFACE struct retro_hw_render_interface_deko3d
#define PD3D12_NAME "deko3d"
/* a flat triangle has its last vertex's colour, as on the PSP */
#define PD3D12_PROVOKING_LAST 1
#else
#define PD3D12_INTERFACE struct retro_hw_render_interface_d3d12
#define PD3D12_NAME "D3D12"
#define PD3D12_PROVOKING_LAST 0
#endif
PD3D12_INTERFACE;

typedef struct pd3d12 pd3d12_t;
typedef struct pd3d12_texture pd3d12_texture_t;
typedef struct pd3d12_buffer pd3d12_buffer_t;
typedef struct pd3d12_layout pd3d12_layout_t;
typedef struct pd3d12_pipeline pd3d12_pipeline_t;

#define PD3D12_LOG_INFO  0
#define PD3D12_LOG_WARN  1
#define PD3D12_LOG_ERROR 2
typedef void (*pd3d12_log_t)(void *user, int level, const char *text);

typedef struct pd3d12_stats
{
	unsigned frames;             /* handed over */
	unsigned pipelines;          /* pipeline states made */
	unsigned pipelines_in_frame; /* ...of them inside a frame: not known ahead */
	unsigned pipelines_in_frame_seen_pair; /* ...of those, with shaders and layout a kept state has */
	unsigned pipelines_worker;   /* made by the workers, for keys met inside a frame */
	unsigned pipelines_worker_seen_pair;
	unsigned draws_held;         /* draws that waited for such a state */
	unsigned frames_held;        /* frames not handed over because one did */
	unsigned hold_waits;         /* blocking waits for a state: a readback, or no room to hold more */
	unsigned fence_waits;        /* blocking waits: readbacks, and a queue that fell behind */
	unsigned slot_waits;         /* ...of them for the queue: every allocator still in use */
	unsigned textures_made;      /* textures that may be kept on release: resources made for them */
	unsigned textures_reused;    /* ...and those uploaded into a released one instead */
	unsigned slots;              /* command allocators */
	unsigned chunks;             /* upload buffers */
} pd3d12_stats_t;

/* On the frontend's device and queue. NULL when something cannot be made. */
pd3d12_t *pd3d12_create(const PD3D12_INTERFACE *iface, pd3d12_log_t log, void *user);
/* Waits for the queue, then releases everything, whatever is still held. */
void pd3d12_destroy(pd3d12_t *d);
const pd3d12_stats_t *pd3d12_stats(const pd3d12_t *d);
/* 2 when the frame is handed over with its fence (interface version 2), else 1. */
unsigned pd3d12_interface_version(const pd3d12_t *d);

#define PD3D12_FMT_TEXTURE       1
#define PD3D12_FMT_RENDER_TARGET 2
#define PD3D12_FMT_DEPTH         4
#define PD3D12_FMT_VERTEX        8
unsigned pd3d12_format_support(pd3d12_t *d, unsigned format);

/* ---- Layouts: a root signature, a root parameter per binding ---- */

#define PD3D12_BIND_CONSTANTS 0 /* a constant buffer view at the root */
#define PD3D12_BIND_TEXTURE   1 /* a table of one texture */
#define PD3D12_BIND_SAMPLER   2 /* a table of one sampler */
#define PD3D12_BIND_TEXTURE_ARRAY 3 /* a table of one texture, read as an array of one layer */
#define PD3D12_STAGE_VERTEX   1
#define PD3D12_STAGE_PIXEL    2
#define PD3D12_PARAMS_MAX     24

typedef struct pd3d12_binding
{
	uint8_t kind;
	uint8_t reg;    /* register: Vulkan's binding */
	uint8_t space;  /* register space: Vulkan's set */
	uint8_t stages;
} pd3d12_binding_t;

pd3d12_layout_t *pd3d12_layout_create(pd3d12_t *d, const pd3d12_binding_t *bindings, unsigned count);
void pd3d12_layout_release(pd3d12_t *d, pd3d12_layout_t *layout);

/* ---- Textures ---- */

#define PD3D12_TEX_RENDER_TARGET 1
#define PD3D12_TEX_DEPTH         2 /* D24S8, sampled as its depth */
#define PD3D12_TEX_3D            4
#define PD3D12_TEX_RECYCLE       8 /* kept on release for the next texture of the same shape */

typedef struct pd3d12_texture_desc
{
	unsigned width;
	unsigned height;
	unsigned depth;   /* of a 3D texture, else 1 */
	unsigned mips;
	unsigned format;
	unsigned flags;
	unsigned mapping; /* a D3D12 shader component mapping; 0 for the default */
} pd3d12_texture_desc_t;

pd3d12_texture_t *pd3d12_texture_create(pd3d12_t *d, const pd3d12_texture_desc_t *desc);
void pd3d12_texture_release(pd3d12_t *d, pd3d12_texture_t *t);
/* Memory to write a box of a level's texels into, now: rows row_pitch apart,
 * slices slice_pitch apart. The copy to the texture is recorded. NULL when
 * there is no room. */
void *pd3d12_texture_write(pd3d12_t *d, pd3d12_texture_t *t, unsigned level, unsigned x, unsigned y, unsigned z,
		unsigned w, unsigned h, unsigned depth, unsigned *row_pitch, unsigned *slice_pitch);
/* The same from rows stride bytes apart. */
bool pd3d12_texture_upload(pd3d12_t *d, pd3d12_texture_t *t, unsigned level, unsigned x, unsigned y,
		unsigned w, unsigned h, const void *data, unsigned stride);
/* For a texture someone else reads (the frontend's upscaler): its
 * ID3D12Resource, left in a D3D12_RESOURCE_STATES from here on in the list
 * being recorded. Whoever reads it leaves it in that state. */
void *pd3d12_texture_resource(pd3d12_t *d, pd3d12_texture_t *t, unsigned state);
/* The release of a texture the frontend was handed: once the frames that may
 * still read it have gone by. */
void pd3d12_texture_retire(pd3d12_t *d, pd3d12_texture_t *t);
/* Bytes of a texel of an uncompressed format; 0 for the others. */
unsigned pd3d12_format_bytes(unsigned format);
/* w of 0: the whole of level 0. Depth copies whole or not at all. */
bool pd3d12_texture_copy(pd3d12_t *d, pd3d12_texture_t *dst, unsigned dx, unsigned dy,
		pd3d12_texture_t *src, unsigned sx, unsigned sy, unsigned w, unsigned h);
/* Submits and waits for the queue: the texels of a box of level 0, of the
 * backbuffer when t is NULL. Plane 0 is colour or depth (24 bits, in the low
 * bits of 4 bytes), plane 1 stencil (a byte). Rows go pitch bytes apart. */
bool pd3d12_texture_read(pd3d12_t *d, pd3d12_texture_t *t, unsigned plane, unsigned x, unsigned y,
		unsigned w, unsigned h, void *pixels, unsigned pitch);
/* The same read, lent: the rows where the queue left them, *pitch bytes apart and
 * *texel_bytes a texel (may be NULL), to convert from without a copy in between.
 * Valid until the next read; NULL when there is none. */
const void *pd3d12_texture_read_lend(pd3d12_t *d, pd3d12_texture_t *t, unsigned plane, unsigned x, unsigned y,
		unsigned w, unsigned h, unsigned *pitch, unsigned *texel_bytes);

/* A read of colour that the queue gets to in its turn. 0 if there is none. */
#define PD3D12_READS_MAX 16
int pd3d12_read_start(pd3d12_t *d, pd3d12_texture_t *t, unsigned x, unsigned y, unsigned w, unsigned h);
/* Whether its rows are there */
bool pd3d12_read_done(pd3d12_t *d, int read);
/* The rows, with a wait if they aren't there, until pd3d12_read_end(). *sent is set if what was recorded had to be sent. */
const void *pd3d12_read_lend(pd3d12_t *d, int read, unsigned *pitch, unsigned *w, unsigned *h, bool *sent);
void pd3d12_read_end(pd3d12_t *d, int read);

/* ---- Buffers ---- */

#define PD3D12_BUF_DYNAMIC 1 /* rewritten often: kept in memory and sent with the frames that use it */

pd3d12_buffer_t *pd3d12_buffer_create(pd3d12_t *d, size_t size, unsigned flags);
void pd3d12_buffer_release(pd3d12_t *d, pd3d12_buffer_t *b);
void pd3d12_buffer_update(pd3d12_t *d, pd3d12_buffer_t *b, size_t offset, const void *data, size_t size);

/* Memory that lives until the list being recorded has run, and where the device
 * reads it. NULL when there is no room. */
void *pd3d12_push(pd3d12_t *d, size_t size, size_t align, uint64_t *address);

/* ---- Samplers: made once per description, named by a number ---- */

typedef struct pd3d12_sampler_desc
{
	uint8_t filter;     /* D3D12_FILTER */
	uint8_t address[3]; /* D3D12_TEXTURE_ADDRESS_MODE */
	uint8_t compare;    /* D3D12_COMPARISON_FUNC */
	uint8_t border;     /* 0 transparent, 1 opaque black, 2 opaque white */
	uint8_t aniso;
	uint8_t pad;
	float max_lod;
	float min_lod;
	float lod_bias;
} pd3d12_sampler_desc_t;

unsigned pd3d12_sampler(pd3d12_t *d, const pd3d12_sampler_desc_t *desc);

/* ---- Pipelines: the pipeline state is made here, never at a draw ----
 *
 * A pipeline whose shaders the caller names (vs_id, ps_id, layout_id not 0)
 * takes its states from a cache by what they are made of: the specialization
 * words are not part of that, so one state serves every set of them. The keys
 * of the cache can be written out and the states made from them again at the
 * next load, before anything draws. */

#define PD3D12_TARGET_COLOR       1 /* a state for targets without depth */
#define PD3D12_TARGET_COLOR_DEPTH 2 /* ...and one for targets with it */

typedef struct pd3d12_attribute
{
	uint16_t offset;
	uint8_t location; /* semantic TEXCOORD location */
	uint8_t pad;
	unsigned format;
} pd3d12_attribute_t;

typedef struct pd3d12_pipeline_desc
{
	pd3d12_layout_t *layout;
	const void *vs;
	size_t vs_size;
	const void *ps;
	size_t ps_size;
	const pd3d12_attribute_t *attributes;
	unsigned attribute_count;
	unsigned stride;
	unsigned topology;      /* D3D_PRIMITIVE_TOPOLOGY */
	unsigned color_format;
	unsigned targets;       /* PD3D12_TARGET_* */
	/* the shaders' specialization words (D3D12ShaderBank.h), or NULL, and the
	 * layout's parameter for them */
	const uint32_t *spec;
	unsigned spec_param;
	/* the caller's names for the shaders and the layout: 0 keeps the states out of the cache */
	uint32_t vs_id, ps_id;
	uint8_t layout_id;
	uint8_t blend_enable;
	uint8_t blend_src, blend_dst, blend_op;
	uint8_t blend_src_alpha, blend_dst_alpha, blend_op_alpha;
	uint8_t write_mask;
	uint8_t logic_enable, logic_op;
	uint8_t depth_test, depth_write, depth_func;
	uint8_t stencil_enable, stencil_fail, stencil_depth_fail, stencil_pass, stencil_func;
	/* (Direct3D 12 has the masks in the pipeline state: only the reference is set with a draw) */
	uint8_t stencil_read_mask, stencil_write_mask;
	uint8_t cull;           /* D3D12_CULL_MODE */
	uint8_t front_ccw;
	uint8_t depth_clip;
} pd3d12_pipeline_desc_t;

pd3d12_pipeline_t *pd3d12_pipeline_create(pd3d12_t *d, const pd3d12_pipeline_desc_t *desc);
void pd3d12_pipeline_release(pd3d12_t *d, pd3d12_pipeline_t *p);

#define PD3D12_KEY_ATTRIBUTES 16

/* What a cached pipeline state is made of: plain bytes, the same in a file. */
typedef struct pd3d12_pipeline_key
{
	uint32_t vs_id, ps_id;
	uint32_t color_format;
	uint8_t layout_id;
	uint8_t depth;          /* for targets with depth */
	uint8_t topology_type;  /* D3D12_PRIMITIVE_TOPOLOGY_TYPE */
	uint8_t attribute_count;
	uint8_t state[24];
	struct
	{
		uint16_t offset;
		uint8_t location;
		uint8_t format;
	} attributes[PD3D12_KEY_ATTRIBUTES];
} pd3d12_pipeline_key_t;

/* The keys of the cache: up to max of them into keys, and how many there are. */
unsigned pd3d12_pipeline_keys(pd3d12_t *d, pd3d12_pipeline_key_t *keys, unsigned max);
/* The state of a key from an earlier run, with the layout and shaders its
 * names stand for. Not counted as made inside a frame: this is the load. */
bool pd3d12_pipeline_preload(pd3d12_t *d, const pd3d12_pipeline_key_t *key, pd3d12_layout_t *layout,
		const void *vs, size_t vs_size, const void *ps, size_t ps_size);
/* Where the device reads a block of the 16 specialization words: one per
 * distinct block, for pd3d12_bind_constants(). The block of zeros when there
 * are too many. */
uint64_t pd3d12_spec_block(pd3d12_t *d, const uint32_t *words);

/* ---- Drawing. What is bound stays bound until it is changed. ---- */

#define PD3D12_CLEAR_COLOR   1
#define PD3D12_CLEAR_DEPTH   2
#define PD3D12_CLEAR_STENCIL 4

/* color of NULL is the backbuffer, with its own depth. Viewport and scissor
 * become the whole target. */
void pd3d12_bind_target(pd3d12_t *d, pd3d12_texture_t *color, pd3d12_texture_t *depth,
		unsigned clear, const float *rgba, float z, unsigned stencil);
void pd3d12_clear(pd3d12_t *d, unsigned clear, const float *rgba, float z, unsigned stencil);
void pd3d12_target_size(const pd3d12_t *d, unsigned *w, unsigned *h);

void pd3d12_bind_pipeline(pd3d12_t *d, pd3d12_pipeline_t *p);
void pd3d12_bind_texture(pd3d12_t *d, unsigned param, pd3d12_texture_t *t);
pd3d12_texture_t *pd3d12_bound_texture(const pd3d12_t *d, unsigned param);
void pd3d12_bind_sampler(pd3d12_t *d, unsigned param, unsigned sampler);
void pd3d12_bind_constants(pd3d12_t *d, unsigned param, uint64_t address);
void pd3d12_bind_vertex_buffer(pd3d12_t *d, pd3d12_buffer_t *b, size_t offset);
void pd3d12_bind_index_buffer(pd3d12_t *d, pd3d12_buffer_t *b, size_t offset);
/* Vertices and 16-bit indices pushed with pd3d12_push(). */
void pd3d12_bind_vertices(pd3d12_t *d, uint64_t address, size_t size);
void pd3d12_bind_indices(pd3d12_t *d, uint64_t address, size_t size);
void pd3d12_set_viewport(pd3d12_t *d, float x, float y, float w, float h, float min_z, float max_z);
void pd3d12_set_scissor(pd3d12_t *d, int x, int y, int w, int h);
void pd3d12_set_blend_factor(pd3d12_t *d, const float *rgba);
void pd3d12_set_stencil_ref(pd3d12_t *d, unsigned ref);
void pd3d12_draw(pd3d12_t *d, unsigned count, unsigned first);
void pd3d12_draw_indexed(pd3d12_t *d, unsigned count, unsigned first, int base_vertex);

/* ---- The frame ---- */

#define PD3D12_BACKBUFFER_DEPTH 1

/* The textures handed to the frontend, one per sync index: made here, and made
 * again only when the size changes. */
bool pd3d12_backbuffer_size(pd3d12_t *d, unsigned width, unsigned height, unsigned format, unsigned flags);
/* Takes the frontend's sync index and waits, as its interface says, until the
 * frontend is done with that index's texture. */
void pd3d12_frame_begin(pd3d12_t *d);
/* Leaves the backbuffer in the frontend's state, submits and hands it over:
 * video_refresh(RETRO_HW_FRAME_BUFFER_VALID) is the caller's. False when there
 * is no backbuffer to hand over. */
bool pd3d12_frame_end(pd3d12_t *d);
/* Whether draws wait for a pipeline state: what the frame drew is not all
 * sent then, and pd3d12_frame_end() would not hand it over. */
bool pd3d12_held(const pd3d12_t *d);
/* Whether the end of a frame would wait for the queue: every command allocator
 * still has a list the queue has not run. */
bool pd3d12_queue_behind(const pd3d12_t *d);
/* Submits what is recorded and goes on recording. */
void pd3d12_flush(pd3d12_t *d);
/* The frame's sync index, and with mask every index the frontend may ask for:
 * what is handed over beside the frame is kept one per index, as the frame is. */
unsigned pd3d12_frame_index(const pd3d12_t *d, unsigned *mask);

/* What is bound, for a pass of its own to leave the list as it found it. */
typedef struct pd3d12_bound
{
	pd3d12_texture_t *color, *depth;
	pd3d12_pipeline_t *pipeline;
	pd3d12_buffer_t *vb, *ib;
	pd3d12_texture_t *textures[PD3D12_PARAMS_MAX];
	uint64_t addresses[PD3D12_PARAMS_MAX];
	uint64_t vb_address, ib_address;
	size_t vb_size, ib_size, vb_offset, ib_offset;
	unsigned samplers[PD3D12_PARAMS_MAX];
	float viewport[6];
	int scissor[4];
	bool backbuffer;
} pd3d12_bound_t;

void pd3d12_bound_save(const pd3d12_t *d, pd3d12_bound_t *b);
void pd3d12_bound_restore(pd3d12_t *d, const pd3d12_bound_t *b);

/* Changes with every list: what was pushed and bound for an earlier one has to
 * be pushed and bound again. The memory of the list before this one can still
 * be read. */
unsigned pd3d12_serial(const pd3d12_t *d);
/* The size of a texture's level 0. */
void pd3d12_texture_size(const pd3d12_texture_t *t, unsigned *w, unsigned *h);

RETRO_END_DECLS

#endif
