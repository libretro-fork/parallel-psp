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

/* UASTC, a block format of 16 bytes that is made to become another one. Output is as the Basis
 * Universal transcoder has it. Damaged blocks are refused. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"

/* 16 bytes each. In and out may be the same. */
bool uastc_to_astc(const u8 *in, u8 *out);
bool uastc_to_bc7(const u8 *in, u8 *out);
/* 4x4, R in the low byte. */
bool uastc_to_rgba(const u8 *in, u32 *pixels);
