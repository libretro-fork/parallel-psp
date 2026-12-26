/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef LIBRETRO_TEST_D3D9SM2_H
#define LIBRETRO_TEST_D3D9SM2_H

#include <d3d9.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Makes a Direct3D 9 device out to be one of shader model 2.0, for the whole
 * process: its capabilities say so, and what such a device has not is a fault,
 * named on stderr. @one: of 1.4 instead, by its word alone. C89. */
void d3d9sm2_wrap(IDirect3DDevice9 *device, int one);

/* How many faults there were, and draws. */
unsigned d3d9sm2_faults(void);
unsigned d3d9sm2_draws(void);

#ifdef __cplusplus
}
#endif

#endif
