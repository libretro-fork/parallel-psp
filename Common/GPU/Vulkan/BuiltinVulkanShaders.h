/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The bank of Vulkan shaders that were compiled ahead, found by their GLSL source. The numbers of the constants that the
 * core declares in it (psp_spec_) don't have to be the same, as they are put in. Line ends may be CRLF or LF, for
 * sources from files. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BUILTIN_SHADER_MAX_SPECS 32

/* A constant of a module */
typedef struct builtin_spec {
	u32 id;
	u32 value;
} builtin_spec_t;

typedef struct builtin_shader_match {
	u32 index;       /* in the bank */
	u32 words;       /* of SPIR-V */
	int spec_count;
	builtin_spec_t specs[BUILTIN_SHADER_MAX_SPECS];
} builtin_shader_match_t;

/* stage is one of Vulkan's bits. match is only good if there is one. */
bool builtin_shader_find(u32 stage, const char *source, builtin_shader_match_t *match);
/* The SPIR-V. words has space for one more than match->words. */
bool builtin_shader_read(const builtin_shader_match_t *match, u32 *words);

/* For what is generated from the bank (that of Direct3D 12): how many modules it has, a module's stage, and the CRC-32
 * of the packed modules in order */
u32 builtin_shader_count(void);
u32 builtin_shader_stage(u32 index);
u32 builtin_shader_bank_crc(void);

#ifdef __cplusplus
}
#endif
