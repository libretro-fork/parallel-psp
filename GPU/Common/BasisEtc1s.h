/* Copyright (c) 2026- PPSSPP Project, after basisu_transcoder.cpp,
 * Copyright (C) 2017-2021 Binomial LLC. All Rights Reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *    http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License. */

/* ETC1S, the smaller kind of Basis Universal: each block is an index of two colors and one of a
 * pattern, with Huffman codes over that (BasisLZ). Output is as the Basis Universal transcoder has
 * it. Damaged data is refused. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

typedef struct etc1s etc1s_t;

typedef struct
{
	const u8 *data;
	u32 size;
} etc1s_part_t;

typedef enum
{
	ETC1S_TO_BC1,
	ETC1S_TO_ETC1,
	ETC1S_TO_RGBA,       /* With alpha 255 */
	ETC1S_TO_ALPHA       /* Green goes to the alpha of what is there. */
} etc1s_target_t;

/* The memory one takes, for images of up to blocks_x blocks a line. */
size_t etc1s_size(unsigned ends, unsigned patterns, unsigned blocks_x);
/* mem is of that size. False if the data is damaged. video: a block may be as it was in the image before. */
bool etc1s_init(etc1s_t *e, unsigned ends, const etc1s_part_t *ends_data, unsigned patterns, const etc1s_part_t *patterns_data,
	const etc1s_part_t *tables, unsigned blocks_x, bool video);
/* width and height are in pixels. Blocks go to out without gaps, and so do pixels. */
bool etc1s_decode(etc1s_t *e, const etc1s_part_t *image, unsigned width, unsigned height, etc1s_target_t target, u8 *out);
