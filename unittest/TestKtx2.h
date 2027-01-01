/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* Two small KTX2 files */

#pragma once

#include <stdint.h>

#define KTX2_ETC1S_SIZE 418
#define KTX2_UASTC_SIZE 4368

extern const uint8_t ktx2_etc1s[KTX2_ETC1S_SIZE];
void ktx2_make_uastc(uint8_t *file);
