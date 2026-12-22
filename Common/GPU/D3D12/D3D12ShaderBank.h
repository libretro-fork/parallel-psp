/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef COMMON_GPU_D3D12_SHADER_BANK_H
#define COMMON_GPU_D3D12_SHADER_BANK_H

/* The Direct3D 12 renderer's shaders: every module of the Vulkan bank
 * (Common/GPU/Vulkan/BuiltinShaders.inl) as a signed DXIL container, made ahead by
 * Tools/BuildD3D12ShaderBank.py. No HLSL and nothing compiled at run time.
 *
 * A module's specialization constants are words of a constant block at register b0
 * of space 2 (word 8 + n for SpecId 200 + n of the software and 210 + n of the
 * hardware vertex shader, 12 + n for 220 + n of the game fragment shader, n for
 * 100 + n): one container serves every value, and the words change with a draw.
 * A resource at descriptor set S, binding B is register B of space S.
 *
 * Direct3D links a vertex and a pixel shader register for register. A pixel shader
 * reads some of the locations its family's vertex shaders write (its mask, a bit
 * a location); a vertex shader has a container for each such mask. C89. */

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Stages, as the Vulkan bank numbers them. */
#define D3D12_BANK_STAGE_VERTEX   1
#define D3D12_BANK_STAGE_PIXEL    16
#define D3D12_BANK_STAGE_COMPUTE  32

/* The first word of each kind of constant in the block. */
#define D3D12_BANK_SPEC_UTILITY   0
#define D3D12_BANK_SPEC_VERTEX    8
#define D3D12_BANK_SPEC_PIXEL     12
#define D3D12_BANK_SPEC_WORDS     16

typedef struct d3d12_bank_entry
{
	uint16_t blob[2];
	uint8_t mask[2];
	uint8_t count;   /* containers: 0 for a module with no Direct3D 12 form (stereo) */
	uint8_t stage;
	uint8_t family;  /* vertex and pixel shaders of one family link */
} d3d12_bank_entry_t;

/* How the device core's cache of pipeline states (psp_d3d12.h) and its file
 * name a shader and a root signature: a vertex shader by its module and the
 * mask of the pixel shader it links with, a pixel shader by its module. */
#define D3D12_BANK_VS_ID(index, mask) (1u + (uint32_t)(index) + ((uint32_t)(mask) << 16))
#define D3D12_BANK_PS_ID(index)       (1u + (uint32_t)(index))
#define D3D12_BANK_ID_INDEX(id)       (((id) & 0xffffu) - 1u)
#define D3D12_BANK_ID_MASK(id)        ((id) >> 16)
#define D3D12_LAYOUT_ID_THIN3D        1
#define D3D12_LAYOUT_ID_GAME          2

/* Unpacks the bank: once, when the device is made. False when out of memory. */
bool d3d12_bank_open(void);
void d3d12_bank_close(void);

/* How many modules the bank was made from, and the CRC-32 of that Vulkan bank. */
unsigned d3d12_bank_count(void);
uint32_t d3d12_bank_source_crc(void);

/* The module at index of the Vulkan bank; NULL past its end. */
const d3d12_bank_entry_t *d3d12_bank_entry(unsigned index);

/* Its container: a vertex shader's for the locations in mask, a pixel or compute
 * shader's whatever mask is. NULL when it has none or the bank is not open. */
const void *d3d12_bank_container(unsigned index, unsigned mask, size_t *size);

RETRO_END_DECLS

#endif
