/* Copyright (c) 2026- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

/* The compiler for vertex decoders on RISC-V and LoongArch. What goes through x, y and z (or u and v) is in VertexDecoderNative.c,
 * in RISC-V's words. This is what each CPU has for it. */

#ifndef GPU_COMMON_VERTEX_DECODER_NATIVE_H
#define GPU_COMMON_VERTEX_DECODER_NATIVE_H

#include "Common/NativeEmitter.h"
#include "GPU/Common/VertexDecoderCommon.h"

#if PPSSPP_ARCH(RISCV64)

/* The first four are arguments. */
#define srcReg X10
#define dstReg X11
#define counterReg X12
#define scaleReg X13
#define tempReg1 X13
#define tempReg2 X14
#define tempReg3 X15
#define scratchReg X16
#define fullAlphaReg X17
#define boundsMinUReg X28
#define boundsMinVReg X29
#define boundsMaxUReg X30
#define boundsMaxVReg X31

/* Most of these are in the short forms. */
#define floatReg1 F13
#define floatReg2 F14
#define floatReg3 F15
#define floatMinReg F4
#define floatMaxReg F5

#elif PPSSPP_ARCH(LOONGARCH64)

#define srcReg R4
#define dstReg R5
#define counterReg R6
#define scaleReg R7
#define tempReg1 R7
#define tempReg2 R8
#define tempReg3 R9
#define scratchReg R10
#define fullAlphaReg R11
#define boundsMinUReg R17
#define boundsMinVReg R18
#define boundsMaxUReg R19
#define boundsMaxVReg R20

#define floatReg1 F2
#define floatReg2 F3
#define floatReg3 F10
/* There are no weights for a vertex that needs these. */
#define floatMinReg F12
#define floatMaxReg F13

#endif

/* False if it can't on this one */
bool vertex_native_can(void);
/* Before the loop. With prescaled, scaleReg points to the scale and offset of u and v. */
void vertex_native_begin(const VertexDecoder *dec, bool prescaled);
void vertex_native_end(const VertexDecoder *dec);

/* The matrix of the vertex */
void vertex_native_weights(const VertexDecoder *dec);

/* bits is 8, 16 or 32 of each. Integers get to be from -1 to 1, or from 0 to 2 for u and v, unless they're prescaled: then the
 * scale does that too. The ones with morph add up those of all targets. */
void vertex_native_load_uv(int offset, int bits, bool prescaled);
void vertex_native_morph_uv(const VertexDecoder *dec, int bits, bool prescaled);
void vertex_native_prescale_uv(void);
void vertex_native_store_uv(int offset);
void vertex_native_load_xyz(int offset, int bits);
void vertex_native_morph_xyz(const VertexDecoder *dec, int offset, int bits);
void vertex_native_store_xyz(int offset);
/* And stores it */
void vertex_native_transform_xyz(const VertexDecoder *dec, int offset, bool translate);

/* As it is */
void vertex_native_copy_normal(const VertexDecoder *dec, int bits);

/* Of a GE_VTYPE_COL_* */
void vertex_native_morph_color(const VertexDecoder *dec, u32 type);

/* fd = rs, both of 32 bits */
void vertex_native_to_float(int fd, int rs);
/* Without what comes after the point */
void vertex_native_truncate(int fd);

#endif
