/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef GPU_D3D12_PSP_D3D12_GAME_H
#define GPU_D3D12_PSP_D3D12_GAME_H

/* What the PSP's draws need of the Direct3D 12 device core
 * (Common/GPU/D3D12/psp_d3d12.h): their root signature, a pipeline from the
 * state that Direct3D 12 keeps in a pipeline state, and the file of pipeline
 * state keys a game's states are made from at its next load. C89. */

/* (the core's files are libretro-common's streams: FILE, fread and fwrite are theirs) */
#include <wchar.h>  /* before FILE is another name */
#include <streams/file_stream_transforms.h>
#include "Common/GPU/D3D12/psp_d3d12.h"

RETRO_BEGIN_DECLS

/* The root parameters. The textures and samplers are where thin3d's layout has
 * its three, so what thin3d binds to a slot is bound here too. */
#define PD3D12_GAME_BASE          0 /* the base uniform block */
#define PD3D12_GAME_TEXTURE       1
#define PD3D12_GAME_FRAMEBUFFER   2 /* the target's copy, for blending in the shader */
#define PD3D12_GAME_PALETTE       3
#define PD3D12_GAME_SAMPLER       4 /* ...and the two after it */
#define PD3D12_GAME_SPEC_VERTEX   7 /* the vertex shader's specialization words */
#define PD3D12_GAME_LIGHTS        8
#define PD3D12_GAME_SPEC_PIXEL    9
#define PD3D12_GAME_PARAMS        10

pd3d12_layout_t *pd3d12_game_layout(pd3d12_t *d);

/* The state a pipeline state fixes, in Direct3D 12's values. What is left is
 * set with a draw: viewport, scissor, blend factor, stencil reference. */
typedef struct pd3d12_game_key
{
	uint8_t blend_enable;
	uint8_t blend_src, blend_dst, blend_op;
	uint8_t blend_src_alpha, blend_dst_alpha, blend_op_alpha;
	uint8_t write_mask;
	uint8_t depth_test, depth_write, depth_func, depth_clamp;
	uint8_t stencil_enable, stencil_func, stencil_pass, stencil_fail, stencil_depth_fail;
	uint8_t stencil_read_mask, stencil_write_mask;
	uint8_t cull;
	uint8_t topology;
	uint8_t pad[3];
} pd3d12_game_key_t;

/* vs and ps are the shader bank's names (D3D12ShaderBank.h) for containers of
 * the bank. NULL when the bank has not the containers or the state fails. */
pd3d12_pipeline_t *pd3d12_game_pipeline(pd3d12_t *d, pd3d12_layout_t *layout, const pd3d12_game_key_t *key,
		uint32_t vs_id, uint32_t ps_id, const pd3d12_attribute_t *attributes, unsigned attribute_count, unsigned stride);

/* The keys of every cached pipeline state, to a file; false when it cannot be written. */
bool pd3d12_game_cache_save(pd3d12_t *d, FILE *f);
/* Makes the states of a file's keys: layouts[id - 1] is the layout of
 * D3D12_LAYOUT_ID id. The count made, or -1 for a file of another version or
 * another bank, or a damaged one. */
int pd3d12_game_cache_load(pd3d12_t *d, FILE *f, pd3d12_layout_t *const *layouts, unsigned layout_count);

RETRO_END_DECLS

#endif
