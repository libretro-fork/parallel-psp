/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef GPU_D3D12_PSP_D3D12_MOTION_H
#define GPU_D3D12_PSP_D3D12_MOTION_H

/* The temporal upscaler's motion vector pass (GPU/Common/temporal_upscaler.h)
 * on Direct3D 12: GPU/Vulkan/MotionPassVulkan.h's part. Once the displayed
 * frame is drawn, its kept draws are drawn again into the vectors' texture,
 * tested against a copy of the depth the frame left. That copy and the
 * vectors are what the frontend's upscaler reads beside the picture.
 *
 * The pipeline states are made with the pass, never at a draw. The textures
 * are made for a size, a pair for each sync index the frame may be handed
 * over under, and let go some frames after the size changes. C89. */

#include "Common/GPU/D3D12/psp_d3d12.h"
#include "GPU/Common/temporal_upscaler.h"

RETRO_BEGIN_DECLS

typedef struct pd3d12_motion pd3d12_motion_t;

/* NULL where the device cannot draw the vectors: frames are then shown as they are. */
pd3d12_motion_t *pd3d12_motion_create(pd3d12_t *d);
void pd3d12_motion_destroy(pd3d12_t *d, pd3d12_motion_t *m);

/* At display, onto the list being recorded: the pass of frame, whose picture is
 * in the framebuffer that source_depth is the depth of, then tu_submit(). What
 * was bound is bound again after. False when the frame brings no inputs. */
bool pd3d12_motion_draw(pd3d12_t *d, pd3d12_motion_t *m, pd3d12_texture_t *source_depth, const tu_frame_t *frame);

RETRO_END_DECLS

#endif
