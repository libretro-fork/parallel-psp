/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/GPU/D3D9/D3D9ShaderCode.h"

/* GPU/ge_constants.h and GPU/Common/GPUStateUtils.h are C++. */
enum { SC_COMP_NEVER, SC_COMP_ALWAYS, SC_COMP_EQUAL, SC_COMP_NOTEQUAL, SC_COMP_LESS, SC_COMP_LEQUAL, SC_COMP_GREATER, SC_COMP_GEQUAL };
enum { SC_TEXFUNC_MODULATE, SC_TEXFUNC_DECAL, SC_TEXFUNC_BLEND, SC_TEXFUNC_REPLACE, SC_TEXFUNC_ADD };
enum { SC_BLEND_NO, SC_BLEND_STANDARD, SC_BLEND_PRE_SRC, SC_BLEND_PRE_SRC_2X_ALPHA, SC_BLEND_2X_ALPHA, SC_BLEND_2X_SRC,
	SC_BLEND_READ_FRAMEBUFFER, SC_BLEND_BLUE_TO_ALPHA };
enum { SC_BLENDEQ_ADD, SC_BLENDEQ_SUBTRACT, SC_BLENDEQ_REVERSE_SUBTRACT, SC_BLENDEQ_MIN, SC_BLENDEQ_MAX, SC_BLENDEQ_ABSDIFF };
enum { SC_STENCIL_UNIFORM, SC_STENCIL_ZERO, SC_STENCIL_ONE, SC_STENCIL_KEEP, SC_STENCIL_INVERT, SC_STENCIL_INCR_4BIT,
	SC_STENCIL_INCR_8BIT, SC_STENCIL_DECR_4BIT, SC_STENCIL_DECR_8BIT };
enum { SC_LOGIC_NORMAL, SC_LOGIC_ONE, SC_LOGIC_INVERT };
enum { SC_LIGHT_DIRECTIONAL, SC_LIGHT_POINT };
enum { SC_LIGHT_ONLYDIFFUSE, SC_LIGHT_BOTH, SC_LIGHT_ONLYPOWDIFFUSE };
enum { SC_UV_COORDS, SC_UV_MATRIX, SC_UV_ENVIRONMENT };
enum { SC_UVSOURCE_POSITION, SC_UVSOURCE_UV, SC_UVSOURCE_NORMALIZED_NORMAL, SC_UVSOURCE_NORMAL };
enum { SC_FORMAT_565, SC_FORMAT_5551, SC_FORMAT_4444, SC_FORMAT_8888 };

/* ---- tokens ---- */

enum { SC_MOV = 1, SC_ADD = 2, SC_MAD = 4, SC_MUL = 5, SC_RCP = 6, SC_RSQ = 7, SC_DP3 = 8, SC_DP4 = 9, SC_MIN = 10, SC_MAX = 11,
	SC_SLT = 12, SC_SGE = 13, SC_LRP = 18, SC_FRC = 19, SC_DCL = 31, SC_POW = 32, SC_ABS = 35, SC_IFC = 41, SC_ENDIF = 43,
	SC_TEXKILL = 65, SC_TEXLD = 66, SC_DEF = 81, SC_CMP = 88 };
enum { SC_USAGE_POSITION = 0, SC_USAGE_NORMAL = 3, SC_USAGE_TEXCOORD = 5, SC_USAGE_COLOR = 10 };

#define SC_BIT31       0x80000000u
#define SC_TYPE(t)     (SC_BIT31 | (((uint32_t)(t) & 7u) << 28) | (((uint32_t)(t) & 0x18u) << 8))
#define SC_TYPE_MASK   0x70001800u
#define SC_NUMBER_MASK 0x7ffu
#define SC_KIND_TEMP   SC_TYPE(0)
#define SC_KIND_INPUT  SC_TYPE(1)
#define SC_KIND_CONST  SC_TYPE(2)
#define SC_KIND_COORD  SC_TYPE(3)     /* a texture coordinate a ps_2_0 reads */
#define SC_KIND_OPOS   SC_TYPE(4)
#define SC_KIND_OCOLOR SC_TYPE(5)
#define SC_KIND_OUT    SC_TYPE(6)     /* a vs_2_0's texture coordinate, a vs_3_0's anything */
#define SC_KIND_TARGET SC_TYPE(8)
#define SC_KIND_DEPTH  SC_TYPE(9)
#define SC_KIND_SAMPLER SC_TYPE(10)
#define SC_KIND_VPOS   SC_TYPE(17)

/* A source has a swizzle, a result a mask, both from bit 16. */
#define SC_SWIZZLE(x, y, z, w) (((uint32_t)(x) | (uint32_t)(y) << 2 | (uint32_t)(z) << 4 | (uint32_t)(w) << 6) << 16)
#define SC_XYZW        SC_SWIZZLE(0, 1, 2, 3)
#define SC_WZYX        SC_SWIZZLE(3, 2, 1, 0)
#define SC_ALL_OF(c)   SC_SWIZZLE(c, c, c, c)
#define SC_NEGATED     (1u << 24)
#define SC_ABSOLUTE    (11u << 24)     /* model 3 only */
#define SC_SATURATE    (1u << 20)

#define SC_R(n)        (SC_KIND_TEMP | (uint32_t)(n) | SC_XYZW)
#define SC_C(n)        (SC_KIND_CONST | (uint32_t)(n) | SC_XYZW)
#define SC_NEG(s)      ((s) ^ SC_NEGATED)
#define SC_SWZ(s, z)   (((s) & ~0x00ff0000u) | (z))
#define SC_X(s)        SC_SWZ(s, SC_ALL_OF(0))
#define SC_Y(s)        SC_SWZ(s, SC_ALL_OF(1))
#define SC_Z(s)        SC_SWZ(s, SC_ALL_OF(2))
#define SC_W(s)        SC_SWZ(s, SC_ALL_OF(3))

/* results: a register and what of it */
#define SC_TO(s, mask) (((s) & ~0x0fff0000u) | ((uint32_t)(mask) << 16))
#define SC_MX 1u
#define SC_MY 2u
#define SC_MZ 4u
#define SC_MW 8u
#define SC_MXY 3u
#define SC_MXYZ 7u
#define SC_MXYZW 15u
#define SC_RD(n, mask) SC_TO(SC_R(n), mask)

/* Declarations and literals come before the instructions: room for them. */
#define SC_MAX_LITERALS 16
#define SC_HEAD_WORDS   (1 + 3 * 16 + 6 * SC_MAX_LITERALS)

/* The last register is for what an instruction may not read by itself. */
#define SC_SCRATCH 11
#define SC_FIRST_VS_LITERAL 64
#define SC_FIRST_PS_LITERAL 23

typedef struct sc_writer
{
	d3d9sc_code_t *code;
	unsigned at;              /* in code->words, from SC_HEAD_WORDS on */
	unsigned declarations;
	uint32_t declaration[3 * 16];
	float literal[SC_MAX_LITERALS][4];
	uint8_t literal_used[SC_MAX_LITERALS];
	unsigned literals;
	unsigned outputs;         /* a vs_3_0's */
	unsigned inputs;          /* a ps_3_0's */
	bool pixel;
	bool model3;
	bool failed;
} sc_writer_t;

static void sc_begin(sc_writer_t *w, d3d9sc_code_t *code, enum d3d9sc_model model, bool pixel)
{
	w->code         = code;
	w->at           = SC_HEAD_WORDS;
	w->declarations = 0;
	w->literals     = 0;
	w->outputs      = 0;
	w->inputs       = 0;
	w->pixel        = pixel;
	w->model3       = model == D3D9SC_MODEL_3;
	w->failed       = model == D3D9SC_MODEL_NONE;
	code->count     = code->arithmetic = code->texture = 0;
}

static uint32_t sc_float_bits(float f)
{
	uint32_t u;
	memcpy(&u, &f, sizeof(u));
	return u;
}

static bool sc_end(sc_writer_t *w)
{
	d3d9sc_code_t *code = w->code;
	uint32_t *to        = code->words;
	unsigned i, k, body = w->at - SC_HEAD_WORDS;
	const unsigned first = w->pixel ? SC_FIRST_PS_LITERAL : SC_FIRST_VS_LITERAL;
	if (w->failed || (w->pixel && !w->model3 && (code->arithmetic > 64 || code->texture > 32)) || (!w->pixel && code->arithmetic > 256))
		return false;
	*to++ = (w->pixel ? 0xffff0000u : 0xfffe0000u) | (w->model3 ? 0x300u : 0x200u);
	for (i = 0; i < w->literals; i++)
	{
		*to++ = SC_DEF | (5u << 24);
		*to++ = SC_TO(SC_C(first + i), SC_MXYZW);
		for (k = 0; k < 4; k++)
			*to++ = sc_float_bits(k < w->literal_used[i] ? w->literal[i][k] : 0.0f);
	}
	memcpy(to, w->declaration, w->declarations * sizeof(*to));
	to += w->declarations;
	memmove(to, code->words + SC_HEAD_WORDS, body * sizeof(*to));
	to += body;
	*to++ = 0xffffu;
	code->count = (unsigned)(to - code->words);
	return true;
}

static void sc_declare(sc_writer_t *w, uint32_t what, uint32_t reg)
{
	if (w->declarations + 3 > ARRAY_SIZE(w->declaration))
	{
		w->failed = true;
		return;
	}
	w->declaration[w->declarations++] = SC_DCL | (2u << 24);
	w->declaration[w->declarations++] = SC_BIT31 | what;
	w->declaration[w->declarations++] = reg;
}

/* A literal, as one component of a register read four times. */
static uint32_t sc_lit(sc_writer_t *w, float value)
{
	unsigned i, k;
	for (i = 0; i < w->literals; i++)
		for (k = 0; k < w->literal_used[i]; k++)
			if (w->literal[i][k] == value)
				return SC_SWZ(SC_C((w->pixel ? SC_FIRST_PS_LITERAL : SC_FIRST_VS_LITERAL) + i), SC_ALL_OF(k));
	for (i = 0; i < w->literals && w->literal_used[i] == 4; i++)
		;
	if (i == w->literals)
	{
		if (i == SC_MAX_LITERALS || (w->pixel && SC_FIRST_PS_LITERAL + i > 31))
		{
			w->failed = true;
			return SC_C(0);
		}
		w->literal_used[w->literals++] = 0;
	}
	k = w->literal_used[i]++;
	w->literal[i][k] = value;
	return SC_SWZ(SC_C((w->pixel ? SC_FIRST_PS_LITERAL : SC_FIRST_VS_LITERAL) + i), SC_ALL_OF(k));
}

/* Four literals in a register of their own. */
static uint32_t sc_lit4(sc_writer_t *w, float x, float y, float z, float v)
{
	unsigned i;
	const unsigned first = w->pixel ? SC_FIRST_PS_LITERAL : SC_FIRST_VS_LITERAL;
	for (i = 0; i < w->literals; i++)
		if (w->literal_used[i] == 4 && w->literal[i][0] == x && w->literal[i][1] == y && w->literal[i][2] == z && w->literal[i][3] == v)
			return SC_C(first + i);
	if (i == SC_MAX_LITERALS || (w->pixel && first + i > 31))
	{
		w->failed = true;
		return SC_C(0);
	}
	w->literal[i][0]   = x;
	w->literal[i][1]   = y;
	w->literal[i][2]   = z;
	w->literal[i][3]   = v;
	w->literal_used[i] = 4;
	w->literals++;
	return SC_C(first + i);
}

static void sc_raw(sc_writer_t *w, uint32_t op, unsigned n, const uint32_t *tokens)
{
	unsigned i, slots = 1;
	d3d9sc_code_t *code = w->code;
	if (w->at + 1 + n + 1 > D3D9SC_MAX_WORDS)
	{
		w->failed = true;
		return;
	}
	switch (op & 0xffffu)
	{
		case SC_LRP:   slots = 2; break;
		case SC_POW:
		case SC_IFC:   slots = 3; break;
		default:       break;
	}
	if ((op & 0xffffu) == SC_TEXLD || (op & 0xffffu) == SC_TEXKILL)
		code->texture++;
	else
		code->arithmetic += slots;
	code->words[w->at++] = op | (n << 24);
	for (i = 0; i < n; i++)
		code->words[w->at++] = tokens[i];
}

static bool sc_plain_swizzle(uint32_t s)
{
	static const uint8_t plain[] = { 0xe4, 0x00, 0x55, 0xaa, 0xff, 0xc9, 0xd2, 0x1b };
	unsigned i;
	for (i = 0; i < sizeof(plain); i++)
		if (((s >> 16) & 0xffu) == plain[i])
			return true;
	return false;
}

/* An instruction. What its model has not is seen to: a second constant or input
 * register is read by way of the scratch register, which costs an instruction, and
 * so do the swizzles ps_2_0 lacks. */
static void sc_op(sc_writer_t *w, uint32_t op, uint32_t dst, unsigned n, uint32_t a, uint32_t b, uint32_t c)
{
	uint32_t t[4], fixed[2];
	unsigned i, k, moved = 0;
	const bool two = w->pixel && !w->model3;
	uint32_t constant = 0, input = 0;
	t[0] = dst;
	t[1] = a;
	t[2] = b;
	t[3] = c;
	for (i = 1; i <= n && (op & 0xffffu) != SC_TEXLD; i++)
	{
		const uint32_t kind = t[i] & (SC_BIT31 | SC_TYPE_MASK), reg = t[i] & (SC_BIT31 | SC_TYPE_MASK | SC_NUMBER_MASK);
		uint32_t *first     = kind == SC_KIND_CONST ? &constant : &input;
		const bool swizzled = two && !sc_plain_swizzle(t[i]);
		bool move           = swizzled;
		if (kind != SC_KIND_TEMP && !move)
		{
			if (!*first)
				*first = reg;
			move = *first != reg;
		}
		if (!move)
			continue;
		if (moved)
		{
			/* (no shader here comes to it) */
			w->failed = true;
			return;
		}
		if (swizzled)
		{
			for (k = 0; k < 4; k++)
			{
				fixed[0] = SC_RD(SC_SCRATCH, 1u << k);
				fixed[1] = SC_SWZ(t[i], SC_ALL_OF((t[i] >> (16 + 2 * k)) & 3u));
				if ((dst >> (16 + k)) & 1u)
					sc_raw(w, SC_MOV, 2, fixed);
			}
		}
		else
		{
			fixed[0] = SC_RD(SC_SCRATCH, SC_MXYZW);
			fixed[1] = t[i];
			sc_raw(w, SC_MOV, 2, fixed);
		}
		t[i]  = SC_R(SC_SCRATCH);
		moved = 1;
	}
	sc_raw(w, op, n + 1, t);
}

static void sc_op1(sc_writer_t *w, uint32_t op, uint32_t dst, uint32_t a) { sc_op(w, op, dst, 1, a, 0, 0); }
static void sc_op2(sc_writer_t *w, uint32_t op, uint32_t dst, uint32_t a, uint32_t b) { sc_op(w, op, dst, 2, a, b, 0); }
static void sc_op3(sc_writer_t *w, uint32_t op, uint32_t dst, uint32_t a, uint32_t b, uint32_t c) { sc_op(w, op, dst, 3, a, b, c); }

static void sc_sample(sc_writer_t *w, unsigned reg, uint32_t at, unsigned unit, bool project)
{
	sc_op2(w, SC_TEXLD | (project ? 1u << 16 : 0), SC_RD(reg, SC_MXYZW), at, SC_KIND_SAMPLER | unit | SC_XYZW);
}

static void sc_declare_sampler(sc_writer_t *w, unsigned unit, bool volume)
{
	sc_declare(w, (volume ? 4u : 2u) << 27, SC_TO(SC_KIND_SAMPLER | unit, SC_MXYZW));
}

/* r.component = floor(source), with another register's component to work in */
static void sc_floor(sc_writer_t *w, uint32_t dst, uint32_t source, uint32_t work_dst, uint32_t work)
{
	sc_op1(w, SC_FRC, work_dst, source);
	sc_op2(w, SC_ADD, dst, source, SC_NEG(work));
}

/* What links the two: a vs_2_0 has registers for it, a vs_3_0 names what it is. */
static uint32_t sc_vs_out(sc_writer_t *w, unsigned usage, unsigned index, unsigned mask)
{
	uint32_t reg;
	if (!w->model3)
		return SC_TO((usage == SC_USAGE_POSITION ? SC_KIND_OPOS : usage == SC_USAGE_COLOR ? SC_KIND_OCOLOR : SC_KIND_OUT) | index, mask);
	reg = SC_TO(SC_KIND_OUT | w->outputs++, mask);
	sc_declare(w, usage | (index << 16), reg);
	return reg;
}

static uint32_t sc_vs_in(sc_writer_t *w, unsigned usage, unsigned index)
{
	const uint32_t reg = SC_KIND_INPUT | w->inputs++;
	sc_declare(w, usage | (index << 16), SC_TO(reg, SC_MXYZW));
	return reg | SC_XYZW;
}

static uint32_t sc_ps_in(sc_writer_t *w, unsigned usage, unsigned index, unsigned mask)
{
	uint32_t reg;
	if (w->model3)
	{
		reg = SC_KIND_INPUT | w->inputs++;
		sc_declare(w, usage | (index << 16), SC_TO(reg, mask));
	}
	else
	{
		reg = (usage == SC_USAGE_COLOR ? SC_KIND_INPUT : SC_KIND_COORD) | index;
		sc_declare(w, 0, SC_TO(reg, SC_MXYZW));
	}
	return reg | SC_XYZW;
}

/* ---- constants ---- */

enum d3d9sc_model d3d9sc_pick_model(uint32_t vertex_version, uint32_t pixel_version)
{
	const uint32_t vs = vertex_version & 0xffffu, ps = pixel_version & 0xffffu;
	if (vs >= 0x300u && ps >= 0x300u)
		return D3D9SC_MODEL_3;
	return vs >= 0x200u && ps >= 0x200u ? D3D9SC_MODEL_2 : D3D9SC_MODEL_NONE;
}

/* The weight of 2^-k * n's fraction, for k from 1. */
static float sc_mask_weight(uint32_t mask, int k)
{
	return (float)(1 << k) * ((float)((mask >> (k - 1)) & 1u) - (k < 8 ? (float)((mask >> k) & 1u) : 0.0f));
}

void d3d9sc_color_mask(float constants[D3D9SC_PS_ALPHAMASK_COUNT][4], uint32_t mask)
{
	int k, c;
	for (k = 0; k < 8; k++)
		constants[k >> 2][k & 3] = sc_mask_weight(mask >> 24, k + 1);
	for (k = 0; k < 8; k++)
		for (c = 0; c < 4; c++)
			constants[2 + k][c] = sc_mask_weight((mask >> (8 * c)) & 0xffu, k + 1);
	/* (all of a byte is the byte) */
	for (c = 0; c < 4; c++)
		constants[9][c] *= 1.0f / 256.0f;
}

void d3d9sc_depth_range(float constant[4], int least, int most)
{
	/* 2 * floor(z / 2 + 0.5) < least, 2 * floor(z / 2) > most: whole numbers to compare
	 * with, and the float just under the second, which itself is out of the range. */
	const float end = (float)(2 * (most / 2) + 2);
	uint32_t under;
	float f;
	memcpy(&under, &end, sizeof(under));
	under--;
	memcpy(&f, &under, sizeof(f));
	constant[0] = most < 65535 ? f : 1.0e9f;
	constant[1] = least > 0 ? -(float)(2 * ((least + 1) / 2) - 1) : 1.0e9f;
	constant[2] = 1.0f;
	constant[3] = -1.0f;
}

/* ---- the game's pixel shaders ---- */

/* r0 the texture's color, r1 the color so far, r2 the target's, r3 to r5 to work in,
 * r6 what kills the pixel where it is less than 0, r7.x the depth */

/* r0 to be sampled with r0's or an input's coordinates */
static void sc_pixel_texture(sc_writer_t *w, const d3d9sc_pixel_desc_t *d)
{
	const uint32_t coord = sc_ps_in(w, SC_USAGE_TEXCOORD, 0, SC_MXYZ);
	const uint32_t size = SC_C(D3D9SC_PS_TEXSIZEOFF), part = SC_C(D3D9SC_PS_TEXCLAMP), off = SC_SWZ(size, SC_WZYX);
	bool project = d->project != 0;
	uint32_t at  = coord;
	sc_declare_sampler(w, 0, d->texture == 3);
	if (d->wrap)
	{
		const unsigned clamped = (d->clamp_s ? SC_MX : 0) | (d->clamp_t ? SC_MY : 0);
		const unsigned repeated = SC_MXY & ~clamped;
		if (project)
		{
			sc_op1(w, SC_RCP, SC_RD(3, SC_MX), SC_Z(coord));
			sc_op2(w, SC_MUL, SC_RD(3, SC_MXY), coord, SC_X(SC_R(3)));
			at      = SC_R(3);
			project = false;
		}
		if (repeated)
		{
			sc_op2(w, SC_MUL, SC_RD(4, repeated), at, SC_SWZ(part, SC_WZYX));
			if (w->model3)
			{
				/* what HLSL's fmod() is: the sign stays */
				sc_op1(w, SC_FRC, SC_RD(5, repeated), SC_R(4) | SC_ABSOLUTE);
				sc_op3(w, SC_CMP, SC_RD(4, repeated), SC_R(4), SC_R(5), SC_NEG(SC_R(5)));
			}
			else
				sc_op1(w, SC_FRC, SC_RD(4, repeated), SC_R(4));
			sc_op3(w, SC_MAD, SC_RD(0, repeated), SC_R(4), size, off);
		}
		if (clamped)
		{
			/* from half a texel to half a texel before the end */
			sc_op2(w, SC_MAX, SC_RD(4, clamped), at, part);
			sc_op2(w, SC_MIN, SC_RD(4, clamped), SC_SWZ(SC_C(D3D9SC_PS_MIPBIAS), SC_WZYX), SC_R(4));
			sc_op2(w, SC_ADD, SC_RD(0, clamped), SC_R(4), off);
		}
		at = SC_R(0);
	}
	if (project || d->texture == 3)
	{
		if (at != SC_R(0))
			sc_op1(w, SC_MOV, SC_RD(0, SC_MXYZ), at);
		if (project)
			sc_op1(w, SC_MOV, SC_RD(0, SC_MW), SC_Z(coord));
		if (d->texture == 3)
			sc_op1(w, SC_MOV, SC_RD(0, SC_MZ), SC_X(SC_C(D3D9SC_PS_MIPBIAS)));
		at = SC_R(0);
	}
	sc_sample(w, 0, at, 0, project);
}

static void sc_pixel_function(sc_writer_t *w, const d3d9sc_pixel_desc_t *d, uint32_t color)
{
	const uint32_t t = SC_R(0), full = SC_X(SC_C(D3D9SC_PS_TEXNOALPHAMUL));
	const unsigned rgb = SC_MXYZ;
	/* the texture's alpha, or 1 where the function leaves it out */
	if (d->function != SC_TEXFUNC_REPLACE)
		sc_op2(w, SC_MAX, SC_RD(0, SC_MW), SC_W(t), full);
	switch (d->function)
	{
		case SC_TEXFUNC_MODULATE:
			sc_op2(w, SC_MUL, SC_RD(1, SC_MXYZW), t, color);
			break;
		case SC_TEXFUNC_DECAL:
			sc_op3(w, SC_LRP, SC_RD(1, rgb), SC_W(t), t, color);
			sc_op1(w, SC_MOV, SC_RD(1, SC_MW), SC_W(color));
			break;
		case SC_TEXFUNC_BLEND:
			sc_op3(w, SC_LRP, SC_RD(1, rgb), t, SC_C(D3D9SC_PS_TEXENV), color);
			sc_op2(w, SC_MUL, SC_RD(1, SC_MW), SC_W(t), SC_W(color));
			break;
		case SC_TEXFUNC_REPLACE:
			sc_op1(w, SC_MOV, SC_RD(1, rgb), t);
			sc_op3(w, SC_LRP, SC_RD(1, SC_MW), full, SC_W(color), SC_W(t));
			break;
		default:
			sc_op2(w, SC_ADD, SC_RD(1, rgb), t, color);
			sc_op2(w, SC_MUL, SC_RD(1, SC_MW), SC_W(t), SC_W(color));
			break;
	}
}

/* r1's alpha to 0 where @value is less than 0, or (@less) where it is not */
static void sc_pixel_to_zero(sc_writer_t *w, uint32_t value, bool less)
{
	const uint32_t alpha = SC_W(SC_R(1)), zero = sc_lit(w, 0.0f);
	sc_op3(w, SC_CMP, SC_RD(1, SC_MW), value, less ? zero : alpha, less ? alpha : zero);
}

/* A test of @d, a whole number that is what is tested less what it is held against.
 * r6's component is less than 0 where it fails, or alpha is made 0 there. */
static void sc_pixel_compare(sc_writer_t *w, unsigned func, bool to_zero, unsigned mask, uint32_t d)
{
	const uint32_t half = sc_lit(w, 0.5f), kill = SC_RD(6, mask), squared = SC_X(SC_R(4));
	switch (func)
	{
		case SC_COMP_EQUAL:
		case SC_COMP_NOTEQUAL:
			if (to_zero)
			{
				sc_op2(w, SC_MUL, SC_RD(4, SC_MX), d, d);
				sc_pixel_to_zero(w, SC_NEG(squared), func == SC_COMP_NOTEQUAL);
			}
			else if (func == SC_COMP_EQUAL)
				sc_op3(w, SC_MAD, kill, SC_NEG(d), d, half);
			else
				sc_op3(w, SC_MAD, kill, d, d, SC_NEG(half));
			break;
		case SC_COMP_LESS:
		case SC_COMP_GEQUAL:
			if (to_zero)
				sc_pixel_to_zero(w, d, func == SC_COMP_LESS);
			else
				sc_op2(w, SC_ADD, kill, func == SC_COMP_LESS ? SC_NEG(d) : d, func == SC_COMP_LESS ? SC_NEG(half) : half);
			break;
		default:
			if (to_zero)
				sc_pixel_to_zero(w, SC_NEG(d), func == SC_COMP_GREATER);
			else
				sc_op2(w, SC_ADD, kill, func == SC_COMP_LEQUAL ? SC_NEG(d) : d, func == SC_COMP_LEQUAL ? half : SC_NEG(half));
			break;
	}
}

/* The masks a test takes its color by: see d3d9sc_color_mask(). r5 = the color as
 * bytes, masked: all four of it, or alpha's alone, which is a third of the work.
 * @over: some of it may be more than 1, and its lowest 8 bits are what is looked at. */
static void sc_pixel_mask(sc_writer_t *w, bool all, bool over)
{
	const uint32_t r3 = SC_R(3), r4 = SC_R(4);
	const unsigned mask = all ? SC_MXYZW : SC_MX;
	unsigned k;
	sc_op3(w, SC_MAD, SC_RD(3, mask), all ? SC_R(1) : SC_W(SC_R(1)), sc_lit(w, 255.0f), sc_lit(w, 0.5f));
	sc_floor(w, SC_RD(3, mask), r3, SC_RD(4, mask), r4);
	if (over)
	{
		sc_op2(w, SC_MUL, SC_RD(3, SC_MXYZW), r3, sc_lit(w, 0.00390625f));
		sc_op1(w, SC_FRC, SC_RD(3, SC_MXYZW), r3);
		sc_op2(w, SC_MUL, SC_RD(3, SC_MXYZW), r3, sc_lit(w, 256.0f));
	}
	if (!all)
	{
		const uint32_t low = sc_lit4(w, 0.5f, 0.25f, 0.125f, 0.0625f), high = sc_lit4(w, 0.03125f, 0.015625f, 0.0078125f, 0.00390625f);
		sc_op2(w, SC_MUL, SC_RD(4, SC_MXYZW), SC_X(r3), low);
		sc_op1(w, SC_FRC, SC_RD(4, SC_MXYZW), r4);
		sc_op2(w, SC_MUL, SC_RD(3, SC_MXYZW), SC_X(r3), high);
		sc_op1(w, SC_FRC, SC_RD(3, SC_MXYZW), r3);
		sc_op2(w, SC_DP4, SC_RD(4, SC_MX), r4, SC_C(D3D9SC_PS_ALPHAMASK));
		sc_op2(w, SC_DP4, SC_RD(3, SC_MX), r3, SC_C(D3D9SC_PS_ALPHAMASK + 1));
		sc_op2(w, SC_ADD, SC_RD(5, SC_MW), SC_X(r4), SC_X(r3));
		return;
	}
	for (k = 0; k < 7; k++)
	{
		const uint32_t weight = SC_C(D3D9SC_PS_ALPHAMASK + 2 + k);
		const uint32_t scale  = SC_SWZ(k < 4 ? sc_lit4(w, 0.5f, 0.25f, 0.125f, 0.0625f)
			: sc_lit4(w, 0.03125f, 0.015625f, 0.0078125f, 0.00390625f), SC_ALL_OF(k & 3));
		sc_op2(w, SC_MUL, SC_RD(4, SC_MXYZW), r3, scale);
		sc_op1(w, SC_FRC, SC_RD(4, SC_MXYZW), r4);
		if (k)
			sc_op3(w, SC_MAD, SC_RD(5, SC_MXYZW), r4, weight, SC_R(5));
		else
			sc_op2(w, SC_MUL, SC_RD(5, SC_MXYZW), r4, weight);
	}
	sc_op3(w, SC_MAD, SC_RD(5, SC_MXYZW), r3, SC_C(D3D9SC_PS_ALPHAMASK + 9), SC_R(5));
}

static bool sc_compares(unsigned func) { return func >= SC_COMP_EQUAL; }

/* What fails the alpha or the color test: r6.x and r6.y. Returns which of them the
 * pixel is killed by. */
static unsigned sc_pixel_tests(sc_writer_t *w, const d3d9sc_pixel_desc_t *d)
{
	const uint32_t v = SC_R(1);
	/* about half of 1 / 255 */
	const float least    = 0.002f;
	const bool alpha_ref = d->alpha_test && !d->alpha_zero && sc_compares(d->alpha_func);
	const bool color_ref = d->color_test && !d->color_zero && (d->color_func == SC_COMP_EQUAL || d->color_func == SC_COMP_NOTEQUAL);
	unsigned kills = 0;
	if (alpha_ref || color_ref)
	{
		sc_pixel_mask(w, color_ref, color_ref && !d->texture && d->secondary);
		sc_op2(w, SC_ADD, SC_RD(3, (color_ref ? SC_MXYZ : 0) | (alpha_ref ? SC_MW : 0)), SC_R(5), SC_NEG(SC_C(D3D9SC_PS_ALPHACOLORREF)));
	}
	if (d->alpha_test)
	{
		if (alpha_ref)
			sc_pixel_compare(w, d->alpha_func, d->fail_to_zero != 0, SC_MX, SC_W(SC_R(3)));
		else
		{
			if (!d->alpha_zero || d->alpha_func == SC_COMP_NEVER)
				sc_op1(w, SC_MOV, SC_RD(6, SC_MX), sc_lit(w, -1.0f));
			else if (d->alpha_func == SC_COMP_NOTEQUAL || d->alpha_func == SC_COMP_GREATER)
				sc_op2(w, SC_ADD, SC_RD(6, SC_MX), SC_W(v), SC_NEG(sc_lit(w, least)));
			else
				sc_op2(w, SC_ADD, SC_RD(6, SC_MX), sc_lit(w, least), SC_NEG(SC_W(v)));
			if (d->fail_to_zero)
				sc_pixel_to_zero(w, SC_X(SC_R(6)), false);
		}
		kills |= SC_MX;
	}
	if (d->color_test)
	{
		const uint32_t r3 = SC_R(3);
		if (color_ref)
		{
			/* the distance squared: at least 1 where any of the three differs */
			sc_op2(w, SC_DP3, SC_RD(3, SC_MX), r3, r3);
			if (d->fail_to_zero)
				sc_pixel_to_zero(w, SC_NEG(SC_X(r3)), d->color_func == SC_COMP_NOTEQUAL);
			else if (d->color_func == SC_COMP_EQUAL)
				sc_op2(w, SC_ADD, SC_RD(6, SC_MY), sc_lit(w, 0.5f), SC_NEG(SC_X(r3)));
			else
				sc_op2(w, SC_ADD, SC_RD(6, SC_MY), SC_X(r3), SC_NEG(sc_lit(w, 0.5f)));
		}
		else
		{
			if (!d->color_zero || d->color_func == SC_COMP_NEVER)
				sc_op1(w, SC_MOV, SC_RD(6, SC_MY), sc_lit(w, -1.0f));
			else
			{
				sc_op2(w, SC_MAX, SC_RD(3, SC_MX), SC_X(v), SC_Y(v));
				sc_op2(w, SC_MAX, SC_RD(3, SC_MX), SC_X(r3), SC_Z(v));
				if (d->color_func == SC_COMP_NOTEQUAL)
					sc_op2(w, SC_ADD, SC_RD(6, SC_MY), SC_X(r3), SC_NEG(sc_lit(w, least)));
				else
					sc_op2(w, SC_ADD, SC_RD(6, SC_MY), sc_lit(w, least), SC_NEG(SC_X(r3)));
			}
			if (d->fail_to_zero)
				sc_pixel_to_zero(w, SC_Y(SC_R(6)), false);
		}
		kills |= SC_MY;
	}
	return d->fail_to_zero ? 0 : kills;
}

/* r.rgb = color * the factor, of GEBlendSrcFactor or GEBlendDstFactor. The two are the
 * same but for whose color 0 and 1 are (@other) and whose constant (@fix). */
static void sc_pixel_factor(sc_writer_t *w, unsigned reg, uint32_t color, unsigned factor, uint32_t other, uint32_t fix)
{
	const uint32_t to = SC_RD(reg, SC_MXYZ);
	uint32_t f;
	if (factor >= 10)
	{
		sc_op2(w, SC_MUL, to, color, fix);
		return;
	}
	f = factor < 2 ? other : factor == 2 || factor == 3 || factor == 6 || factor == 7 ? SC_W(SC_R(1)) : SC_W(SC_R(2));
	if (factor >= 6)
	{
		sc_op2(w, SC_ADD, SC_RD(5, SC_MX), f, f);
		f = SC_X(SC_R(5));
	}
	if (factor & 1)
		sc_op3(w, SC_MAD, to, SC_NEG(f), color, color);
	else
		sc_op2(w, SC_MUL, to, color, f);
}

static void sc_pixel_blend(sc_writer_t *w, const d3d9sc_pixel_desc_t *d)
{
	const uint32_t v = SC_R(1), dest = SC_R(2), rgb = SC_RD(1, SC_MXYZ);
	switch (d->blend)
	{
		case SC_BLEND_2X_SRC:
			sc_op2(w, SC_ADD, rgb, v, v);
			break;
		case SC_BLEND_PRE_SRC:
		case SC_BLEND_PRE_SRC_2X_ALPHA:
		case SC_BLEND_BLUE_TO_ALPHA:
			/* The source's part of the blending. 8 stands for twice the source here, and what
			 * would be of the target is no factor at all. */
			if (d->blend_a == 8)
				sc_op2(w, SC_ADD, rgb, v, v);
			else if (d->blend_a == 2 || d->blend_a == 3 || d->blend_a == 6 || d->blend_a == 7 || d->blend_a >= 10)
				sc_pixel_factor(w, 1, v, d->blend_a, v, SC_C(D3D9SC_PS_BLENDFIXA));
			break;
		case SC_BLEND_READ_FRAMEBUFFER:
			switch (d->blend_eq)
			{
				case SC_BLENDEQ_MIN: sc_op2(w, SC_MIN, rgb, v, dest); break;
				case SC_BLENDEQ_MAX: sc_op2(w, SC_MAX, rgb, v, dest); break;
				case SC_BLENDEQ_ABSDIFF:
					sc_op2(w, SC_ADD, rgb, v, SC_NEG(dest));
					sc_op2(w, SC_MAX, rgb, v, SC_NEG(v));
					break;
				default:
					sc_pixel_factor(w, 3, v, d->blend_a, dest, SC_C(D3D9SC_PS_BLENDFIXA));
					sc_pixel_factor(w, 4, dest, d->blend_b, v, SC_C(D3D9SC_PS_BLENDFIXB));
					sc_op2(w, SC_ADD, rgb, d->blend_eq == SC_BLENDEQ_REVERSE_SUBTRACT ? SC_NEG(SC_R(3)) : SC_R(3),
						d->blend_eq == SC_BLENDEQ_SUBTRACT ? SC_NEG(SC_R(4)) : SC_R(4));
					break;
			}
			break;
		default:
			break;
	}
}

/* What alpha is to be, where it stands for the stencil */
static uint32_t sc_pixel_stencil(sc_writer_t *w, unsigned value)
{
	switch (value)
	{
		case SC_STENCIL_UNIFORM:   return SC_X(SC_C(D3D9SC_PS_STENCILREPLACE));
		case SC_STENCIL_ONE:
		case SC_STENCIL_INVERT:    return sc_lit(w, 1.0f);
		case SC_STENCIL_INCR_4BIT:
		case SC_STENCIL_DECR_4BIT: return sc_lit(w, 0.066667f);
		case SC_STENCIL_INCR_8BIT:
		case SC_STENCIL_DECR_8BIT: return sc_lit(w, 0.003922f);
		default:                   return sc_lit(w, 0.0f);
	}
}

bool d3d9sc_pixel(d3d9sc_code_t *code, enum d3d9sc_model model, const d3d9sc_pixel_desc_t *d)
{
	sc_writer_t writer, *w = &writer;
	const uint32_t v = SC_R(1);
	const bool reads  = !d->clear && d->blend == SC_BLEND_READ_FRAMEBUFFER;
	const bool depth  = d->depth_test || d->depth_clamp || d->round_depth;
	uint32_t color;
	unsigned kills = 0;
	sc_begin(w, code, model, true);
	color = sc_ps_in(w, SC_USAGE_COLOR, 0, SC_MXYZW);
	if (reads)
	{
		uint32_t at;
		if (w->model3)
		{
			const uint32_t size = SC_C(D3D9SC_PS_FBOTEXSIZE);
			sc_declare(w, 0, SC_TO(SC_KIND_VPOS, SC_MXY));
			sc_op3(w, SC_MAD, SC_RD(2, SC_MXY), SC_KIND_VPOS | SC_XYZW, size, SC_SWZ(size, SC_SWIZZLE(2, 3, 2, 3)));
			at = SC_R(2);
		}
		else
			at = sc_ps_in(w, SC_USAGE_TEXCOORD, 3, SC_MXYZW);
		sc_declare_sampler(w, 1, false);
		sc_sample(w, 2, at, 1, !w->model3);
	}
	if (d->clear)
		sc_op1(w, SC_MOV, SC_RD(1, SC_MXYZW), color);
	else
	{
		uint32_t second = 0;
		if (d->texture)
		{
			/* (what comes after may want it no more than 1, as the target would have it) */
			const bool more = d->fog || d->color_test || d->blend != SC_BLEND_NO || d->logic != SC_LOGIC_NORMAL;
			sc_pixel_texture(w, d);
			sc_pixel_function(w, d, color);
			if (d->secondary)
			{
				second = sc_ps_in(w, SC_USAGE_COLOR, 1, SC_MXYZ);
				sc_op2(w, SC_ADD, SC_RD(1, SC_MXYZ), v, second);
			}
			sc_op2(w, SC_MUL, SC_RD(1, SC_MXYZ) | (more ? SC_SATURATE : 0), v, SC_Y(SC_C(D3D9SC_PS_TEXNOALPHAMUL)));
		}
		else
		{
			sc_op1(w, SC_MOV, SC_RD(1, SC_MXYZW), color);
			if (d->secondary)
			{
				second = sc_ps_in(w, SC_USAGE_COLOR, 1, SC_MXYZ);
				sc_op2(w, SC_ADD, SC_RD(1, SC_MXYZ), v, second);
			}
		}
		if (d->fog)
		{
			sc_op1(w, SC_MOV, SC_RD(3, SC_MX) | SC_SATURATE, SC_X(sc_ps_in(w, SC_USAGE_TEXCOORD, 1, SC_MX)));
			sc_op3(w, SC_LRP, SC_RD(1, SC_MXYZ), SC_X(SC_R(3)), v, SC_C(D3D9SC_PS_FOGCOLOR));
		}
		if (d->alpha_test || d->color_test)
			kills = sc_pixel_tests(w, d);
		if (d->logic != SC_LOGIC_ONE || d->blend == SC_BLEND_BLUE_TO_ALPHA)
			sc_pixel_blend(w, d);
		if ((d->blend == SC_BLEND_2X_ALPHA || d->blend == SC_BLEND_PRE_SRC_2X_ALPHA) && !d->replace_alpha)
			sc_op2(w, SC_ADD, SC_RD(1, SC_MW), SC_W(v), SC_W(v));
	}
	if (d->replace_alpha)
		sc_op1(w, SC_MOV, SC_RD(1, SC_MW), sc_pixel_stencil(w, d->stencil_value));
	if (d->logic == SC_LOGIC_ONE)
		sc_op1(w, SC_MOV, SC_RD(1, SC_MXYZ), sc_lit(w, 1.0f));
	else if (d->logic == SC_LOGIC_INVERT)
		sc_op2(w, SC_ADD, SC_RD(1, SC_MXYZ), sc_lit(w, 1.0f), SC_NEG(v));
	if (!d->clear && d->blend == SC_BLEND_BLUE_TO_ALPHA)
	{
		sc_op1(w, SC_MOV, SC_RD(1, SC_MW), SC_Z(v));
		sc_op1(w, SC_MOV, SC_RD(1, SC_MXYZ), sc_lit(w, 0.0f));
	}
	if (depth)
	{
		const uint32_t zw = sc_ps_in(w, SC_USAGE_TEXCOORD, 2, SC_MXY), z = SC_X(SC_R(7));
		sc_op1(w, SC_RCP, SC_RD(7, SC_MX), SC_Y(zw));
		sc_op2(w, SC_MUL, SC_RD(7, SC_MX), z, SC_X(zw));
		if (d->depth_test)
		{
			/* r6.zw: z - the least, the most - z */
			const uint32_t range = SC_C(D3D9SC_PS_DEPTHRANGE);
			sc_op3(w, SC_MAD, SC_RD(6, SC_MZ | SC_MW), z, range, SC_SWZ(range, SC_WZYX));
			kills |= SC_MZ | SC_MW;
		}
	}
	if (kills)
	{
		/* A kill looks at x, y and z, and at w too on some: each is something to go by. */
		unsigned component;
		if (kills & SC_MZ)
		{
			if (kills & SC_MXY)
				sc_op2(w, SC_MIN, SC_RD(6, SC_MZ), SC_Z(SC_R(6)), SC_W(SC_R(6)));
			else
			{
				sc_op1(w, SC_MOV, SC_RD(6, SC_MXY), SC_W(SC_R(6)));
				kills |= SC_MXY;
			}
		}
		for (component = 0; !((kills >> component) & 1u); component++)
			;
		if (kills != SC_MXYZW)
			sc_op1(w, SC_MOV, SC_RD(6, SC_MXYZW & ~kills), SC_SWZ(SC_R(6), SC_ALL_OF(component)));
		{
			const uint32_t killed = SC_RD(6, SC_MXYZW);
			sc_raw(w, SC_TEXKILL, 1, &killed);
		}
	}
	sc_op1(w, SC_MOV, SC_TO(SC_KIND_TARGET, SC_MXYZW), v);
	if (d->depth_clamp || d->round_depth)
	{
		const uint32_t z = SC_X(SC_R(7));
		if (d->round_depth)
			sc_floor(w, SC_RD(7, SC_MX), z, SC_RD(7, SC_MY), SC_Y(SC_R(7)));
		sc_op2(w, SC_MUL, SC_RD(7, SC_MX) | SC_SATURATE, z, sc_lit(w, 1.0f / 65535.0f));
		sc_op1(w, SC_MOV, SC_TO(SC_KIND_DEPTH, SC_MXYZW), z);
	}
	return sc_end(w);
}

/* ---- the game's vertex shaders ---- */

/* r0 the position on the screen (while there is light: a distance), r1 in the world,
 * r2 the normal there, r3 the way to the viewer, r4 to r6 the light, r7 the way to a
 * light, r8 to r10 to work in */

/* r.xyz made one long; where it is nothing, 0 or (0, 0, 1). r.w is lost. */
static void sc_normalize(sc_writer_t *w, unsigned reg, bool z)
{
	const uint32_t r = SC_R(reg);
	if (z)
		/* (nothing beside a vector that is something) */
		sc_op2(w, SC_ADD, SC_RD(reg, SC_MZ), r, sc_lit(w, 1.0e-15f));
	sc_op2(w, SC_DP3, SC_RD(reg, SC_MW), r, r);
	if (!z)
		sc_op2(w, SC_MAX, SC_RD(reg, SC_MW), SC_W(r), sc_lit(w, 1.0e-30f));
	sc_op1(w, SC_RSQ, SC_RD(reg, SC_MW), SC_W(r));
	sc_op2(w, SC_MUL, SC_RD(reg, SC_MXYZ), r, SC_W(r));
}

/* dst = base to the exponent, as the lights have it: 1 for an exponent of 0, whatever
 * the base, else 0 for a base not over 0. @none is 1 for an exponent of 0. */
static void sc_power(sc_writer_t *w, unsigned reg, unsigned mask, uint32_t base, uint32_t exponent, uint32_t none)
{
	const uint32_t to = SC_RD(reg, mask), r = SC_SWZ(SC_R(reg), SC_ALL_OF(mask == SC_MX ? 0 : mask == SC_MY ? 1 : mask == SC_MZ ? 2 : 3));
	sc_op2(w, SC_MAX, to, base, sc_lit(w, 0.0f));
	sc_op2(w, SC_POW, to, r, exponent);
	sc_op2(w, SC_MAX, to, r, none);
}

/* What a light adds up to: r4 for the ambient color to be multiplied with, r5 for the
 * diffuse and r6 for the specular one. r0.x is 1. */
static void sc_vertex_light(sc_writer_t *w, const d3d9sc_vertex_desc_t *d, unsigned i)
{
	const uint32_t normal = SC_R(2), to = SC_R(7), far_off = SC_R(0), r8 = SC_R(8), r10 = SC_R(10);
	const uint32_t shine  = SC_W(SC_C(D3D9SC_VS_MATSPECULAR)), no_shine = SC_W(SC_C(D3D9SC_VS_MATDIFFUSE));
	const uint32_t spot   = SC_C(D3D9SC_VS_LIGHTANGLE + i);
	const unsigned type   = d->light[i].type;
	/* r8.x: how much of the light is here. r10.x: how much it is faced. */
	if (type == SC_LIGHT_DIRECTIONAL)
		sc_op1(w, SC_MOV, SC_RD(7, SC_MXYZ), SC_C(D3D9SC_VS_LIGHTPOS + i));
	else
	{
		sc_op2(w, SC_ADD, SC_RD(7, SC_MXYZ), SC_C(D3D9SC_VS_LIGHTPOS + i), SC_NEG(SC_R(1)));
		/* r0 = 1, the distance, its square */
		sc_op2(w, SC_DP3, SC_RD(0, SC_MZ), to, to);
		sc_op1(w, SC_RSQ, SC_RD(7, SC_MW), SC_Z(far_off));
		sc_op2(w, SC_MUL, SC_RD(0, SC_MY), SC_Z(far_off), SC_W(to));
		sc_op2(w, SC_MUL, SC_RD(7, SC_MXYZ), to, SC_W(to));
		/* clamp(1 / x, 0, 1) */
		sc_op2(w, SC_DP3, SC_RD(8, SC_MX), SC_C(D3D9SC_VS_LIGHTATT + i), far_off);
		sc_op1(w, SC_RCP, SC_RD(8, SC_MX), SC_X(r8));
		sc_op2(w, SC_MAX, SC_RD(8, SC_MX), SC_X(r8), sc_lit(w, 0.0f));
		sc_op2(w, SC_MIN, SC_RD(8, SC_MX), SC_X(r8), sc_lit(w, 1.0f));
		if (type != SC_LIGHT_POINT)
		{
			/* a spot: nothing outside its angle */
			sc_op2(w, SC_DP3, SC_RD(8, SC_MY), SC_C(D3D9SC_VS_LIGHTDIR + i), to);
			sc_power(w, 8, SC_MZ, SC_Y(r8), SC_Y(spot), SC_Z(spot));
			sc_op2(w, SC_MUL, SC_RD(8, SC_MX), SC_X(r8), SC_Z(r8));
			sc_op2(w, SC_SGE, SC_RD(8, SC_MY), SC_Y(r8), SC_X(spot));
			sc_op2(w, SC_MUL, SC_RD(8, SC_MX), SC_X(r8), SC_Y(r8));
		}
	}
	sc_op2(w, SC_DP3, SC_RD(10, SC_MX), to, normal);
	if (d->light[i].computation == SC_LIGHT_ONLYPOWDIFFUSE)
		sc_power(w, 10, SC_MX, SC_X(r10), shine, no_shine);
	if (d->light[i].computation == SC_LIGHT_BOTH)
	{
		/* halfway between the light and the viewer, where the light is faced at all */
		sc_op2(w, SC_ADD, SC_RD(7, SC_MXYZ), to, SC_R(3));
		sc_op2(w, SC_DP3, SC_RD(7, SC_MW), to, to);
		sc_op1(w, SC_RSQ, SC_RD(7, SC_MW), SC_W(to));
		sc_op2(w, SC_DP3, SC_RD(10, SC_MY), to, normal);
		sc_op2(w, SC_MUL, SC_RD(10, SC_MY), SC_Y(r10), SC_W(to));
		sc_power(w, 10, SC_MY, SC_Y(r10), shine, no_shine);
		sc_op2(w, SC_SGE, SC_RD(10, SC_MZ), SC_X(r10), sc_lit(w, 0.0f));
		sc_op2(w, SC_MUL, SC_RD(10, SC_MY), SC_Y(r10), SC_Z(r10));
		if (type != SC_LIGHT_DIRECTIONAL)
			sc_op2(w, SC_MUL, SC_RD(10, SC_MY), SC_Y(r10), SC_X(r8));
		sc_op3(w, SC_MAD, SC_RD(6, SC_MXYZ), SC_C(D3D9SC_VS_LIGHTSPECULAR + i), SC_Y(r10), SC_R(6));
	}
	sc_op2(w, SC_MAX, SC_RD(10, SC_MX), SC_X(r10), sc_lit(w, 0.0f));
	if (type != SC_LIGHT_DIRECTIONAL)
	{
		sc_op2(w, SC_MUL, SC_RD(10, SC_MX), SC_X(r10), SC_X(r8));
		sc_op3(w, SC_MAD, SC_RD(4, SC_MXYZ), SC_C(D3D9SC_VS_LIGHTAMBIENT + i), SC_X(r8), SC_R(4));
	}
	else
		sc_op2(w, SC_ADD, SC_RD(4, SC_MXYZ), SC_C(D3D9SC_VS_LIGHTAMBIENT + i), SC_R(4));
	sc_op3(w, SC_MAD, SC_RD(5, SC_MXYZ), SC_C(D3D9SC_VS_LIGHTDIFFUSE + i), SC_X(r10), SC_R(5));
}

/* r5 = the color of the vertex, and r6 its second one, if it has that */
static void sc_vertex_lights(sc_writer_t *w, const d3d9sc_vertex_desc_t *d, uint32_t ambient, uint32_t diffuse, uint32_t specular)
{
	const uint32_t zero = sc_lit(w, 0.0f), r4 = SC_R(4), r5 = SC_R(5), r6 = SC_R(6);
	bool lights = false, speculars = false;
	unsigned i;
	for (i = 0; i < 4; i++)
	{
		lights    = lights || d->light[i].enabled;
		speculars = speculars || (d->light[i].enabled && d->light[i].computation == SC_LIGHT_BOTH);
	}
	sc_op1(w, SC_MOV, SC_RD(4, SC_MXYZW), SC_C(D3D9SC_VS_AMBIENT));
	if (lights)
	{
		sc_op1(w, SC_MOV, SC_RD(0, SC_MX), sc_lit(w, 1.0f));
		sc_op1(w, SC_MOV, SC_RD(5, SC_MXYZ), zero);
	}
	if (speculars || d->secondary)
		sc_op1(w, SC_MOV, SC_RD(6, SC_MXYZ), zero);
	for (i = 0; i < 4; i++)
		if (d->light[i].enabled)
			sc_vertex_light(w, d, i);
	sc_op2(w, SC_MUL, SC_RD(4, SC_MXYZW), r4, ambient);
	if (lights)
		sc_op3(w, SC_MAD, SC_RD(4, SC_MXYZ), r5, diffuse, r4);
	if (speculars && !d->secondary)
		sc_op3(w, SC_MAD, SC_RD(4, SC_MXYZ), r6, specular, r4);
	else if (speculars)
		sc_op2(w, SC_MUL, SC_RD(6, SC_MXYZ), r6, specular);
	sc_op2(w, SC_ADD, SC_RD(4, SC_MXYZ), r4, SC_C(D3D9SC_VS_MATEMISSIVE));
	/* (nothing here is under 0) */
	sc_op2(w, SC_MIN, sc_vs_out(w, SC_USAGE_COLOR, 0, SC_MXYZW), r4, sc_lit(w, 1.0f));
	if (d->secondary)
		sc_op2(w, SC_MIN, sc_vs_out(w, SC_USAGE_COLOR, 1, SC_MXYZ), r6, sc_lit(w, 1.0f));
}

/* dst = the light's (or the halfway's) part along the normal, for shade mapping */
static void sc_vertex_shade(sc_writer_t *w, const d3d9sc_vertex_desc_t *d, unsigned i, uint32_t dst)
{
	const uint32_t to = SC_R(7);
	if (d->light[i].type != SC_LIGHT_DIRECTIONAL)
	{
		sc_op2(w, SC_ADD, SC_RD(7, SC_MXYZ), SC_C(D3D9SC_VS_LIGHTPOS + i), SC_NEG(SC_R(1)));
		sc_normalize(w, 7, false);
	}
	else
		sc_op1(w, SC_MOV, SC_RD(7, SC_MXYZ), SC_C(D3D9SC_VS_LIGHTPOS + i));
	if (d->light[i].computation == SC_LIGHT_BOTH)
	{
		sc_op2(w, SC_ADD, SC_RD(7, SC_MXYZ), to, SC_R(3));
		sc_normalize(w, 7, false);
	}
	sc_op2(w, SC_DP3, dst, to, SC_R(2));
}

/* r.xyz = v * a matrix of four rows and three columns, a register a column */
static void sc_transform3(sc_writer_t *w, unsigned reg, uint32_t v, unsigned matrix, uint32_t op)
{
	sc_op2(w, op, SC_RD(reg, SC_MX), v, SC_C(matrix));
	sc_op2(w, op, SC_RD(reg, SC_MY), v, SC_C(matrix + 1));
	sc_op2(w, op, SC_RD(reg, SC_MZ), v, SC_C(matrix + 2));
}

/* From the position on the screen in r0 to clip space: what every vertex shader ends
 * on. r8.x: 0 for a vertex the near plane cuts off, if @clipped_known. */
static void sc_vertex_position(sc_writer_t *w, const d3d9sc_vertex_desc_t *d, bool clipped_known)
{
	const uint32_t p = SC_R(0), half = SC_C(D3D9SC_VS_HALFPIXEL), screen = SC_C(D3D9SC_VS_XYWH), t = SC_R(9);
	uint32_t out;
	if (d->depth_varying)
	{
		out = sc_vs_out(w, SC_USAGE_TEXCOORD, 2, SC_MXY);
		sc_op2(w, SC_MUL, SC_TO(out, SC_MX), SC_Z(p), SC_W(p));
		sc_op1(w, SC_MOV, SC_TO(out, SC_MY), SC_W(p));
	}
	if (!d->through)
	{
		if (d->range_cull && w->model3)
		{
			/* How far outside it is, unless the near plane cuts it anyway. A vertex that is no
			 * number takes the whole triangle with it. */
			sc_op2(w, SC_SLT, SC_RD(9, SC_MXY), p, sc_lit(w, 0.0f));
			sc_op2(w, SC_SGE, SC_RD(10, SC_MXY), p, sc_lit(w, 4096.0f));
			sc_op2(w, SC_ADD, SC_RD(9, SC_MXY), t, SC_R(10));
			sc_op2(w, SC_ADD, SC_RD(9, SC_MX), SC_X(t), SC_Y(t));
			sc_op2(w, SC_SLT, SC_RD(9, SC_MY), SC_W(p), sc_lit(w, -1.0f));
			sc_op2(w, SC_ADD, SC_RD(9, SC_MX), SC_X(t), SC_Y(t));
			if (clipped_known)
				sc_op2(w, SC_MUL, SC_RD(9, SC_MX), SC_X(t), SC_X(SC_R(8)));
			{
				uint32_t compared[2];
				compared[0] = SC_X(t);
				compared[1] = sc_lit(w, 0.0f);
				sc_raw(w, SC_IFC | (1u << 16), 2, compared);      /* greater */
				sc_op1(w, SC_MOV, SC_RD(0, SC_MXYZW), SC_W(SC_C(D3D9SC_VS_VPSCALE_NAN)));
				sc_raw(w, SC_ENDIF, 0, NULL);
			}
		}
		/* (where the picture is in the target, less the drawing's offset) */
		sc_op2(w, SC_ADD, SC_RD(0, SC_MXY), p, SC_SWZ(half, SC_SWIZZLE(2, 3, 2, 3)));
	}
	else
		sc_op2(w, SC_ADD, SC_RD(0, SC_MXY), p, screen);
	sc_op3(w, SC_MAD, SC_RD(0, SC_MXY), p, SC_SWZ(screen, SC_SWIZZLE(2, 3, 2, 3)), sc_lit(w, -1.0f));
	sc_op2(w, SC_MUL, SC_RD(0, SC_MXY), p, SC_W(p));
	if (d->depth_clamp)
		/* a depth the clipping leaves alone: the pixel shader has the real one */
		sc_op2(w, SC_MUL, SC_RD(0, SC_MZ), SC_Z(SC_C(D3D9SC_VS_FOGCOEF)), SC_W(p));
	else
	{
		if (d->round_depth)
		{
			/* to a whole number that is even */
			sc_op2(w, SC_MUL, SC_RD(9, SC_MX), SC_Z(p), sc_lit(w, 0.5f));
			sc_op1(w, SC_FRC, SC_RD(9, SC_MX), SC_X(t));
			sc_op3(w, SC_MAD, SC_RD(0, SC_MZ), SC_X(t), sc_lit(w, -2.0f), p);
		}
		sc_op2(w, SC_MUL, SC_RD(0, SC_MZ), p, SC_W(p));
		sc_op2(w, SC_MUL, SC_RD(0, SC_MZ), p, sc_lit(w, 1.0f / 65536.0f));
	}
	if (d->screen_varying)
	{
		/* where the target is under it, to be divided by w: before the half pixel, which is
		 * the way of a pixel's middle to a texel's */
		out = sc_vs_out(w, SC_USAGE_TEXCOORD, 3, SC_MXYZW);
		sc_op2(w, SC_ADD, SC_RD(9, SC_MXY), p, SC_W(p));
		sc_op2(w, SC_MUL, SC_TO(out, SC_MXY), t, sc_lit(w, 0.5f));
		sc_op1(w, SC_MOV, SC_TO(out, SC_MZ | SC_MW), SC_W(p));
	}
	/* the picture's first row is the top one, and pixels have their middle at whole numbers */
	sc_op1(w, SC_MOV, SC_RD(0, SC_MY), SC_NEG(p));
	sc_op3(w, SC_MAD, SC_RD(0, SC_MXY), half, SC_W(p), p);
	out = sc_vs_out(w, SC_USAGE_POSITION, 0, SC_MXYZW);
	sc_op1(w, SC_MOV, out, p);
}

bool d3d9sc_vertex(d3d9sc_code_t *code, enum d3d9sc_model model, const d3d9sc_vertex_desc_t *d)
{
	sc_writer_t writer, *w = &writer;
	uint32_t position, texcoord = 0, color = 0, normal = 0;
	sc_begin(w, code, model, false);
	position = sc_vs_in(w, SC_USAGE_POSITION, 0);
	if (!d->transform || d->texcoord)
		texcoord = sc_vs_in(w, SC_USAGE_TEXCOORD, 0);
	if (!d->transform || d->color)
		color = SC_SWZ(sc_vs_in(w, SC_USAGE_COLOR, 0), d->bgra ? SC_SWIZZLE(2, 1, 0, 3) : SC_XYZW);
	if (!d->transform || d->normal)
		normal = sc_vs_in(w, SC_USAGE_NORMAL, 0);

	if (!d->transform)
	{
		const uint32_t out = sc_vs_out(w, SC_USAGE_TEXCOORD, 0, SC_MXYZ);
		if (d->uv_mode == SC_UV_MATRIX && !d->through)
			sc_op1(w, SC_MOV, out, texcoord);
		else
		{
			sc_op1(w, SC_MOV, SC_TO(out, SC_MXY), texcoord);
			sc_op1(w, SC_MOV, SC_TO(out, SC_MZ), sc_lit(w, 1.0f));
		}
		sc_op1(w, SC_MOV, sc_vs_out(w, SC_USAGE_COLOR, 0, SC_MXYZW), color);
		if (d->secondary)
			sc_op1(w, SC_MOV, sc_vs_out(w, SC_USAGE_COLOR, 1, SC_MXYZ),
				SC_SWZ(sc_vs_in(w, SC_USAGE_COLOR, 1), d->bgra ? SC_SWIZZLE(2, 1, 0, 3) : SC_XYZW));
		sc_op1(w, SC_MOV, sc_vs_out(w, SC_USAGE_TEXCOORD, 1, SC_MX), SC_X(normal));
		sc_op1(w, SC_MOV, SC_RD(0, SC_MXYZW), position);
		sc_vertex_position(w, d, false);
		return sc_end(w);
	}

	{
		const uint32_t p = SC_R(0), world = SC_R(1), n = SC_R(2), view = SC_R(4), r9 = SC_R(9);
		const uint32_t uvscale = SC_C(D3D9SC_VS_UVSCALEOFFSET), fog = SC_C(D3D9SC_VS_FOGCOEF);
		const bool shade = d->uv_mode == SC_UV_ENVIRONMENT;
		uint32_t ambient, diffuse, specular, out;

		/* the world (a position's w is 1) */
		sc_transform3(w, 1, position, D3D9SC_VS_WORLD, SC_DP4);
		if (d->lighting || shade)
		{
			if (d->normal)
				sc_transform3(w, 2, d->flip_normal ? SC_NEG(normal) : normal, D3D9SC_VS_WORLD, SC_DP3);
			else
			{
				/* (0, 0, 1): the matrix's third row */
				sc_op1(w, SC_MOV, SC_RD(2, SC_MX), SC_Z(SC_C(D3D9SC_VS_WORLD)));
				sc_op1(w, SC_MOV, SC_RD(2, SC_MY), SC_Z(SC_C(D3D9SC_VS_WORLD + 1)));
				sc_op1(w, SC_MOV, SC_RD(2, SC_MZ), SC_Z(SC_C(D3D9SC_VS_WORLD + 2)));
				if (d->flip_normal)
					sc_op1(w, SC_MOV, SC_RD(2, SC_MXYZ), SC_NEG(n));
			}
			sc_normalize(w, 2, true);
			/* the viewer is ever so far along the view's z */
			sc_op1(w, SC_MOV, SC_RD(3, SC_MXYZ), SC_C(D3D9SC_VS_VIEW + 2));
			sc_normalize(w, 3, true);
		}

		/* colors */
		ambient  = (d->material_update & 1) && d->color ? color : SC_C(D3D9SC_VS_MATAMBIENT);
		diffuse  = (d->material_update & 2) && d->color ? color : SC_C(D3D9SC_VS_MATDIFFUSE);
		specular = (d->material_update & 4) && d->color ? color : SC_C(D3D9SC_VS_MATSPECULAR);
		if (d->lighting)
			sc_vertex_lights(w, d, ambient, diffuse, specular);
		else
		{
			sc_op1(w, SC_MOV, sc_vs_out(w, SC_USAGE_COLOR, 0, SC_MXYZW), d->color ? color : SC_C(D3D9SC_VS_MATAMBIENT));
			if (d->secondary)
				sc_op1(w, SC_MOV, sc_vs_out(w, SC_USAGE_COLOR, 1, SC_MXYZ), sc_lit(w, 0.0f));
		}

		/* texture coordinates */
		out = sc_vs_out(w, SC_USAGE_TEXCOORD, 0, SC_MXYZ);
		if (d->uv_mode == SC_UV_MATRIX)
		{
			switch (d->uv_source)
			{
				case SC_UVSOURCE_POSITION:
					sc_op1(w, SC_MOV, SC_RD(9, SC_MXYZ), position);
					break;
				case SC_UVSOURCE_UV:
					if (d->texcoord)
						sc_op1(w, SC_MOV, SC_RD(9, SC_MXY), texcoord);
					else
						sc_op1(w, SC_MOV, SC_RD(9, SC_MXY), sc_lit(w, 0.0f));
					sc_op1(w, SC_MOV, SC_RD(9, SC_MZ), sc_lit(w, 0.0f));
					break;
				default:
					if (!d->normal)
						sc_op1(w, SC_MOV, SC_RD(9, SC_MXYZ), sc_lit4(w, 0.0f, 0.0f, 1.0f, 0.0f));
					else
					{
						const uint32_t from = d->flip_normal ? SC_NEG(normal) : normal;
						if (d->uv_source == SC_UVSOURCE_NORMALIZED_NORMAL)
						{
							sc_op1(w, SC_MOV, SC_RD(9, SC_MXYZ), from);
							sc_normalize(w, 9, false);
						}
						else if (d->short_normal)
							sc_op2(w, SC_MUL, SC_RD(9, SC_MXYZ), from, sc_lit(w, 1.0f / 32767.0f));
						else
							sc_op1(w, SC_MOV, SC_RD(9, SC_MXYZ), from);
					}
					break;
			}
			sc_op1(w, SC_MOV, SC_RD(9, SC_MW), sc_lit(w, 1.0f));
			sc_transform3(w, 10, r9, D3D9SC_VS_TEXMTX, SC_DP4);
			sc_op2(w, SC_MUL, SC_TO(out, SC_MXY), SC_R(10), uvscale);
			sc_op1(w, SC_MOV, SC_TO(out, SC_MZ), SC_R(10));
		}
		else if (shade)
		{
			sc_vertex_shade(w, d, d->shade_light[0], SC_RD(10, SC_MX));
			sc_vertex_shade(w, d, d->shade_light[1], SC_RD(10, SC_MY));
			sc_op3(w, SC_MAD, SC_RD(10, SC_MXY), SC_R(10), sc_lit(w, 0.5f), sc_lit(w, 0.5f));
			sc_op2(w, SC_MUL, SC_TO(out, SC_MXY), SC_R(10), uvscale);
			sc_op1(w, SC_MOV, SC_TO(out, SC_MZ), sc_lit(w, 1.0f));
		}
		else
		{
			if (d->texcoord)
				sc_op2(w, SC_MUL, SC_TO(out, SC_MXY), texcoord, uvscale);
			else
				sc_op1(w, SC_MOV, SC_TO(out, SC_MXY), sc_lit(w, 0.0f));
			sc_op1(w, SC_MOV, SC_TO(out, SC_MZ), sc_lit(w, 0.0f));
		}

		/* the viewer, and the screen */
		sc_op1(w, SC_MOV, SC_RD(1, SC_MW), sc_lit(w, 1.0f));
		sc_transform3(w, 4, world, D3D9SC_VS_VIEW, SC_DP4);
		sc_op2(w, SC_ADD, SC_RD(9, SC_MX), SC_Z(view), SC_X(fog));
		sc_op2(w, SC_MUL, sc_vs_out(w, SC_USAGE_TEXCOORD, 1, SC_MX), SC_X(r9), SC_Y(fog));
		sc_op2(w, SC_MUL, SC_RD(0, SC_MXYZW), SC_Y(view), SC_C(D3D9SC_VS_PROJ + 1));
		sc_op3(w, SC_MAD, SC_RD(0, SC_MXYZW), SC_C(D3D9SC_VS_PROJ), SC_X(view), p);
		sc_op3(w, SC_MAD, SC_RD(0, SC_MXYZW), SC_C(D3D9SC_VS_PROJ + 2), SC_Z(view), p);
		sc_op2(w, SC_ADD, SC_RD(0, SC_MXYZW), p, SC_C(D3D9SC_VS_PROJ + 3));
		if (d->range_cull && w->model3)
			sc_op2(w, SC_SGE, SC_RD(8, SC_MX), SC_Z(p), SC_NEG(SC_W(p)));
		sc_op1(w, SC_RCP, SC_RD(9, SC_MX), SC_W(p));
		sc_op2(w, SC_MUL, SC_RD(0, SC_MXYZ), p, SC_C(D3D9SC_VS_VPSCALE_NAN));
		sc_op3(w, SC_MAD, SC_RD(0, SC_MXYZ), p, SC_X(r9), SC_C(D3D9SC_VS_VPOFFSET));
		sc_vertex_position(w, d, true);
	}
	return sc_end(w);
}

/* ---- thin3d's shaders, and those of what draws with it ---- */

#define SC_MAX_ARGUMENTS 4

typedef struct sc_line
{
	char word[32];
	char channel;             /* of a first argument that is a letter */
	float argument[SC_MAX_ARGUMENTS];
	unsigned arguments;
} sc_line_t;

static bool sc_parse(sc_line_t *l, const char *line)
{
	size_t n = strcspn(line, " \n");
	memset(l, 0, sizeof(*l));
	if (!n || n >= sizeof(l->word))
		return false;
	memcpy(l->word, line, n);
	line += n;
	if (line[0] == ' ' && line[1] >= 'a' && line[1] <= 'z')
	{
		l->channel = line[1];
		line      += 2;
	}
	while (*line == ' ')
	{
		char *end;
		if (l->arguments == SC_MAX_ARGUMENTS)
			return false;
		l->argument[l->arguments++] = (float)strtod(line, &end);
		if (end == line)
			return false;
		line = end;
	}
	return *line == '\0' || *line == '\n';
}

/* A vertex color given back with its hue moved and its saturation scaled:
 * c4.x and c4.y. r0 the color, r1 to r3 to work in. */
static void sc_vertex_tint(sc_writer_t *w)
{
	const uint32_t c = SC_R(0), p = SC_R(1), q = SC_R(2), t = SC_R(3), tint = SC_C(4), one = sc_lit(w, 1.0f);
	/* p: the greater of green and blue, the lesser, and what the hue starts from */
	sc_op2(w, SC_SGE, SC_RD(3, SC_MX), SC_Y(c), SC_Z(c));
	sc_op2(w, SC_MAX, SC_RD(1, SC_MX), SC_Y(c), SC_Z(c));
	sc_op2(w, SC_MIN, SC_RD(1, SC_MY), SC_Y(c), SC_Z(c));
	sc_op2(w, SC_ADD, SC_RD(1, SC_MZ), SC_X(t), SC_NEG(one));
	sc_op2(w, SC_ADD, SC_RD(1, SC_MW), SC_NEG(SC_X(t)), sc_lit(w, 2.0f / 3.0f));
	/* q: the same with red */
	sc_op2(w, SC_SGE, SC_RD(3, SC_MX), SC_X(c), SC_X(p));
	sc_op2(w, SC_MAX, SC_RD(2, SC_MX), SC_X(c), SC_X(p));
	sc_op2(w, SC_MIN, SC_RD(2, SC_MW), SC_X(c), SC_X(p));
	sc_op3(w, SC_LRP, SC_RD(2, SC_MZ), SC_X(t), SC_Z(p), SC_W(p));
	sc_op2(w, SC_MIN, SC_RD(3, SC_MY), SC_W(q), SC_Y(p));
	sc_op2(w, SC_ADD, SC_RD(3, SC_MY), SC_X(q), SC_NEG(SC_Y(t)));
	/* the hue, r1.x, and the saturation, r1.y */
	sc_op3(w, SC_MAD, SC_RD(3, SC_MZ), SC_Y(t), sc_lit(w, 6.0f), sc_lit(w, 1.0e-10f));
	sc_op1(w, SC_RCP, SC_RD(3, SC_MZ), SC_Z(t));
	sc_op2(w, SC_ADD, SC_RD(3, SC_MW), SC_W(q), SC_NEG(SC_Y(p)));
	sc_op3(w, SC_MAD, SC_RD(3, SC_MW), SC_W(t), SC_Z(t), SC_Z(q));
	sc_op2(w, SC_MAX, SC_RD(1, SC_MX), SC_W(t), SC_NEG(SC_W(t)));
	sc_op2(w, SC_ADD, SC_RD(3, SC_MZ), SC_X(q), sc_lit(w, 1.0e-10f));
	sc_op1(w, SC_RCP, SC_RD(3, SC_MZ), SC_Z(t));
	sc_op2(w, SC_MUL, SC_RD(1, SC_MY), SC_Y(t), SC_Z(t));
	sc_op2(w, SC_ADD, SC_RD(1, SC_MX), SC_X(p), SC_X(tint));
	sc_op2(w, SC_MUL, SC_RD(1, SC_MY), SC_Y(p), SC_Y(tint));
	/* and back */
	sc_op2(w, SC_ADD, SC_RD(3, SC_MXYZ), SC_X(p), sc_lit4(w, 1.0f, 2.0f / 3.0f, 1.0f / 3.0f, 0.0f));
	sc_op1(w, SC_FRC, SC_RD(3, SC_MXYZ), t);
	sc_op3(w, SC_MAD, SC_RD(3, SC_MXYZ), t, sc_lit(w, 6.0f), sc_lit(w, -3.0f));
	sc_op2(w, SC_MAX, SC_RD(3, SC_MXYZ), t, SC_NEG(t));
	sc_op2(w, SC_ADD, SC_RD(3, SC_MXYZ), t, SC_NEG(one));
	sc_op2(w, SC_MAX, SC_RD(3, SC_MXYZ), t, sc_lit(w, 0.0f));
	sc_op2(w, SC_MIN, SC_RD(3, SC_MXYZ), t, one);
	sc_op2(w, SC_ADD, SC_RD(3, SC_MXYZ), t, SC_NEG(one));
	sc_op3(w, SC_MAD, SC_RD(3, SC_MXYZ), t, SC_Y(p), one);
	sc_op2(w, SC_MUL, SC_RD(0, SC_MXYZ), SC_X(q), t);
}

static void sc_utility_vertex(sc_writer_t *w, const sc_line_t *l, bool bgra)
{
	const uint32_t position = sc_vs_in(w, SC_USAGE_POSITION, 0);
	const uint32_t r = SC_R(0);
	if (!strcmp(l->word, "preset") && l->arguments == 2)
	{
		const bool textured = l->argument[0] != 0.0f;
		const uint32_t color = sc_vs_in(w, SC_USAGE_COLOR, 0);
		sc_op1(w, SC_MOV, SC_RD(0, SC_MXYZW), bgra ? SC_SWZ(color, SC_SWIZZLE(2, 1, 0, 3)) : color);
		if (l->argument[1] != 0.0f)
			sc_vertex_tint(w);
		sc_op1(w, SC_MOV, sc_vs_out(w, SC_USAGE_COLOR, 0, SC_MXYZW), r);
		if (textured)
			sc_op1(w, SC_MOV, sc_vs_out(w, SC_USAGE_TEXCOORD, 0, SC_MXY), sc_vs_in(w, SC_USAGE_TEXCOORD, 0));
		sc_op2(w, SC_MUL, SC_RD(1, SC_MXYZW), SC_Y(position), SC_C(1));
		sc_op3(w, SC_MAD, SC_RD(1, SC_MXYZW), SC_X(position), SC_C(0), SC_R(1));
		sc_op3(w, SC_MAD, SC_RD(1, SC_MXYZW), SC_Z(position), SC_C(2), SC_R(1));
		sc_op2(w, SC_ADD, SC_RD(0, SC_MXYZW), SC_R(1), SC_C(3));
	}
	else if (!strcmp(l->word, "quad"))
	{
		sc_op1(w, SC_MOV, sc_vs_out(w, SC_USAGE_TEXCOORD, 0, SC_MXY), sc_vs_in(w, SC_USAGE_TEXCOORD, 0));
		sc_op1(w, SC_MOV, SC_RD(0, SC_MXY), position);
		sc_op1(w, SC_MOV, SC_RD(0, SC_MZ), sc_lit(w, 0.0f));
		sc_op1(w, SC_MOV, SC_RD(0, SC_MW), sc_lit(w, 1.0f));
	}
	else if (!strcmp(l->word, "screen"))
	{
		/* 0 to 2 across the picture, from 0 to 1. A pixel's middle is where its corner is
		 * elsewhere: the position is moved by the half pixel, and the coordinates not. */
		sc_op2(w, SC_ADD, SC_RD(0, SC_MXY), position, position);
		sc_op1(w, SC_MOV, sc_vs_out(w, SC_USAGE_TEXCOORD, 0, SC_MXY), r);
		sc_op3(w, SC_MAD, SC_RD(0, SC_MXY), r, sc_lit(w, 2.0f), SC_C(D3D9SC_VS_SCREEN));
		sc_op1(w, SC_MOV, SC_RD(0, SC_MZ), sc_lit(w, 0.0f));
		sc_op1(w, SC_MOV, SC_RD(0, SC_MW), sc_lit(w, 1.0f));
	}
	else
		w->failed = true;
	sc_op1(w, SC_MOV, SC_RD(0, SC_MY), SC_NEG(r));
	sc_op1(w, SC_MOV, sc_vs_out(w, SC_USAGE_POSITION, 0, SC_MXYZW), r);
}

/* r.component = the 16 bits a color of @format is (of 8888 the half in @color's xy):
 * r.xyzw is worked in */
static void sc_pack16(sc_writer_t *w, unsigned reg, uint32_t color, unsigned format)
{
	const uint32_t r = SC_R(reg), r5 = SC_R(5);
	uint32_t weights;
	switch (format)
	{
		case SC_FORMAT_4444:
			sc_op2(w, SC_MUL, SC_RD(reg, SC_MXYZW), color, sc_lit(w, 15.99f));
			weights = sc_lit4(w, 1.0f, 16.0f, 256.0f, 4096.0f);
			break;
		case SC_FORMAT_5551:
			sc_op2(w, SC_MUL, SC_RD(reg, SC_MXYZ), color, sc_lit(w, 31.99f));
			sc_op2(w, SC_ADD, SC_RD(reg, SC_MW), SC_W(color), sc_lit(w, 0.5f));
			weights = sc_lit4(w, 1.0f, 32.0f, 1024.0f, 32768.0f);
			break;
		case SC_FORMAT_565:
			sc_op2(w, SC_MUL, SC_RD(reg, SC_MXYZW), color, sc_lit4(w, 31.99f, 63.99f, 31.99f, 0.0f));
			weights = sc_lit4(w, 1.0f, 32.0f, 2048.0f, 0.0f);
			break;
		default:
			sc_op2(w, SC_MUL, SC_RD(reg, SC_MXYZW), color, sc_lit4(w, 255.99f, 255.99f, 0.0f, 0.0f));
			weights = sc_lit4(w, 1.0f, 256.0f, 0.0f, 0.0f);
			break;
	}
	sc_floor(w, SC_RD(reg, SC_MXYZW), r, SC_RD(5, SC_MXYZW), r5);
	sc_op2(w, SC_DP4, SC_RD(reg, SC_MX), r, weights);
}

/* r0 = r0, 16 bits in all four, as a color of @format (of 8888: two in xy and zw) */
static void sc_unpack16(sc_writer_t *w, unsigned format)
{
	const uint32_t r0 = SC_R(0), r5 = SC_R(5);
	uint32_t down, part, up;
	switch (format)
	{
		case SC_FORMAT_4444:
			down = sc_lit4(w, 1.0f, 1.0f / 16.0f, 1.0f / 256.0f, 1.0f / 4096.0f);
			part = sc_lit(w, 1.0f / 16.0f);
			up   = sc_lit(w, 16.0f / 15.0f);
			break;
		case SC_FORMAT_5551:
			down = sc_lit4(w, 1.0f, 1.0f / 32.0f, 1.0f / 1024.0f, 1.0f / 32768.0f);
			part = sc_lit4(w, 1.0f / 32.0f, 1.0f / 32.0f, 1.0f / 32.0f, 0.5f);
			up   = sc_lit4(w, 32.0f / 31.0f, 32.0f / 31.0f, 32.0f / 31.0f, 2.0f);
			break;
		case SC_FORMAT_565:
			down = sc_lit4(w, 1.0f, 1.0f / 32.0f, 1.0f / 2048.0f, 0.0f);
			part = sc_lit4(w, 1.0f / 32.0f, 1.0f / 64.0f, 1.0f / 32.0f, 0.0f);
			up   = sc_lit4(w, 32.0f / 31.0f, 64.0f / 63.0f, 32.0f / 31.0f, 0.0f);
			break;
		default:
			down = sc_lit4(w, 1.0f, 1.0f / 256.0f, 1.0f, 1.0f / 256.0f);
			part = sc_lit(w, 1.0f / 256.0f);
			up   = sc_lit(w, 256.0f / 255.0f);
			break;
	}
	sc_op2(w, SC_MUL, SC_RD(0, SC_MXYZW), r0, down);
	sc_floor(w, SC_RD(0, SC_MXYZW), r0, SC_RD(5, SC_MXYZW), r5);
	sc_op2(w, SC_MUL, SC_RD(0, SC_MXYZW), r0, part);
	sc_op1(w, SC_FRC, SC_RD(0, SC_MXYZW), r0);
	sc_op2(w, SC_MUL, SC_RD(0, SC_MXYZW), r0, up);
	if (format == SC_FORMAT_565)
		sc_op1(w, SC_MOV, SC_RD(0, SC_MW), sc_lit(w, 1.0f));
}

/* A framebuffer read as another format than it was drawn in. c0.x: its width. */
static void sc_reinterpret(sc_writer_t *w, uint32_t at, unsigned from, unsigned to)
{
	const uint32_t r0 = SC_R(0), r1 = SC_R(1), r2 = SC_R(2);
	if (from != SC_FORMAT_8888 && to == SC_FORMAT_8888)
	{
		/* two of its pixels make one */
		sc_op1(w, SC_RCP, SC_RD(2, SC_MX), SC_X(SC_C(0)));
		sc_op2(w, SC_MUL, SC_RD(2, SC_MX), SC_X(r2), sc_lit(w, 0.25f));
		sc_op1(w, SC_MOV, SC_RD(2, SC_MY), sc_lit(w, 0.0f));
		sc_op2(w, SC_ADD, SC_RD(0, SC_MXY), at, SC_NEG(r2));
		sc_op2(w, SC_ADD, SC_RD(1, SC_MXY), at, r2);
		sc_sample(w, 0, r0, 0, false);
		sc_sample(w, 1, r1, 0, false);
		sc_pack16(w, 0, r0, from);
		sc_pack16(w, 1, r1, from);
		sc_op1(w, SC_MOV, SC_RD(0, SC_MY), SC_X(r0));
		sc_op1(w, SC_MOV, SC_RD(0, SC_MZ | SC_MW), SC_X(r1));
	}
	else if (from == SC_FORMAT_8888 && to != SC_FORMAT_8888)
	{
		/* one of its pixels makes two: its first half where this one is even */
		sc_sample(w, 0, at, 0, false);
		sc_op2(w, SC_MUL, SC_RD(2, SC_MX), SC_X(at), SC_X(SC_C(0)));
		sc_op2(w, SC_ADD, SC_RD(2, SC_MX), SC_X(r2), SC_X(r2));
		sc_floor(w, SC_RD(2, SC_MX), SC_X(r2), SC_RD(2, SC_MY), SC_Y(r2));
		sc_op2(w, SC_MUL, SC_RD(2, SC_MX), SC_X(r2), sc_lit(w, 0.5f));
		sc_op1(w, SC_FRC, SC_RD(2, SC_MX), SC_X(r2));
		sc_op1(w, SC_MOV, SC_RD(1, SC_MX), SC_Z(r0));
		sc_op1(w, SC_MOV, SC_RD(1, SC_MY), SC_W(r0));
		sc_op3(w, SC_CMP, SC_RD(0, SC_MXY), SC_NEG(SC_X(r2)), r0, r1);
		sc_pack16(w, 0, r0, from);
		sc_op1(w, SC_MOV, SC_RD(0, SC_MXYZW), SC_X(r0));
	}
	else
	{
		sc_sample(w, 0, at, 0, false);
		if (from == SC_FORMAT_8888 && to == SC_FORMAT_8888)
			return;
		sc_pack16(w, 0, r0, from);
		sc_op1(w, SC_MOV, SC_RD(0, SC_MXYZW), SC_X(r0));
	}
	sc_unpack16(w, to);
}

/* r0.x = the depth that r0's 565 color is */
static void sc_depth_of_565(sc_writer_t *w)
{
	sc_pack16(w, 0, SC_R(0), SC_FORMAT_565);
	sc_op2(w, SC_MUL, SC_RD(0, SC_MX), SC_X(SC_R(0)), sc_lit(w, 1.0f / 65535.0f));
}

static void sc_utility_pixel(sc_writer_t *w, const sc_line_t *l)
{
	const uint32_t r0 = SC_R(0), r1 = SC_R(1), r2 = SC_R(2);
	const char *word = l->word;
	bool depth = false;
	uint32_t at;
	if (!strcmp(word, "color") || !strncmp(word, "texture", 7))
	{
		/* thin3d's presets give the color times its alpha */
		const uint32_t color = sc_ps_in(w, SC_USAGE_COLOR, 0, SC_MXYZW);
		if (word[0] == 't')
		{
			at = sc_ps_in(w, SC_USAGE_TEXCOORD, 0, SC_MXY);
			sc_declare_sampler(w, 0, false);
			sc_sample(w, 0, at, 0, false);
			if (!strcmp(word, "texture_swizzled"))
			{
				sc_op1(w, SC_MOV, SC_RD(1, SC_MX), SC_Z(r0));
				sc_op1(w, SC_MOV, SC_RD(1, SC_MZ), SC_X(r0));
				sc_op1(w, SC_MOV, SC_RD(0, SC_MX), SC_X(r1));
				sc_op1(w, SC_MOV, SC_RD(0, SC_MZ), SC_Z(r1));
			}
			sc_op2(w, SC_MUL, SC_RD(0, SC_MXYZW), r0, color);
			if (!strcmp(word, "texture_alpha"))
				sc_op1(w, SC_MOV, SC_RD(0, SC_MXYZ), SC_W(r0));
		}
		else
			sc_op1(w, SC_MOV, SC_RD(0, SC_MXYZW), color);
		sc_op2(w, SC_MUL, SC_RD(0, SC_MXYZ), r0, SC_W(color));
		sc_op1(w, SC_MOV, SC_TO(SC_KIND_TARGET, SC_MXYZW), r0);
		return;
	}
	at = sc_ps_in(w, SC_USAGE_TEXCOORD, 0, SC_MXY);
	sc_declare_sampler(w, 0, false);
	if (!strcmp(word, "copy"))
		sc_sample(w, 0, at, 0, false);
	else if (!strcmp(word, "rect_to_line"))
	{
		/* a line on for every time across. c0 the texture's size, c1.x its scale. */
		sc_op1(w, SC_FRC, SC_RD(0, SC_MXYZW), SC_X(at));
		sc_op2(w, SC_ADD, SC_RD(1, SC_MX), SC_X(at), SC_NEG(SC_X(r0)));
		sc_op1(w, SC_RCP, SC_RD(1, SC_MY), SC_Y(SC_C(0)));
		sc_op2(w, SC_MUL, SC_RD(1, SC_MX), SC_X(r1), SC_X(SC_C(1)));
		sc_op2(w, SC_MUL, SC_RD(0, SC_MY), SC_X(r1), SC_Y(r1));
		sc_sample(w, 0, r0, 0, false);
	}
	else if (!strcmp(word, "copy_depth"))
	{
		sc_sample(w, 0, at, 0, false);
		depth = true;
	}
	else if (!strcmp(word, "565_to_depth"))
	{
		sc_sample(w, 0, at, 0, false);
		sc_depth_of_565(w);
		depth = true;
	}
	else if (!strcmp(word, "565_to_depth_deswizzle"))
	{
		/* every four lines upside down: y' = y - 2 * (y mod 4) + 4, in units of a line at
		 * this scale. c0 the texture's size, c1.x its scale. */
		sc_op1(w, SC_RCP, SC_RD(1, SC_MW), SC_Y(SC_C(0)));
		sc_op2(w, SC_MUL, SC_RD(1, SC_MX), SC_Y(at), SC_Y(SC_C(0)));
		sc_op2(w, SC_MUL, SC_RD(1, SC_MY), SC_X(SC_C(1)), sc_lit(w, 4.0f));
		sc_op1(w, SC_RCP, SC_RD(1, SC_MZ), SC_Y(r1));
		sc_op2(w, SC_MUL, SC_RD(1, SC_MZ), SC_X(r1), SC_Z(r1));
		sc_op1(w, SC_FRC, SC_RD(1, SC_MZ), SC_Z(r1));
		sc_op3(w, SC_MAD, SC_RD(1, SC_MZ), SC_Z(r1), sc_lit(w, -2.0f), sc_lit(w, 1.0f));
		sc_op3(w, SC_MAD, SC_RD(1, SC_MX), SC_Z(r1), SC_Y(r1), SC_X(r1));
		sc_op1(w, SC_MOV, SC_RD(0, SC_MX), SC_X(at));
		sc_op2(w, SC_MUL, SC_RD(0, SC_MY), SC_X(r1), SC_W(r1));
		sc_sample(w, 0, r0, 0, false);
		sc_depth_of_565(w);
		depth = true;
	}
	else if (!strcmp(word, "reinterpret") && l->arguments == 2)
		sc_reinterpret(w, at, (unsigned)l->argument[0], (unsigned)l->argument[1]);
	else if (!strcmp(word, "stencil"))
	{
		/* only where alpha has the bit c0.x is */
		sc_sample(w, 0, at, 0, false);
		sc_op1(w, SC_MOV, SC_RD(1, SC_MX), SC_W(r0));
		sc_op1(w, SC_MOV, SC_RD(1, SC_MY), SC_X(SC_C(0)));
		sc_op2(w, SC_MUL, SC_RD(1, SC_MXY), r1, sc_lit(w, 255.99f));
		sc_floor(w, SC_RD(1, SC_MXY), r1, SC_RD(2, SC_MXY), r2);
		sc_op1(w, SC_RCP, SC_RD(1, SC_MY), SC_Y(r1));
		sc_op2(w, SC_MUL, SC_RD(1, SC_MX), SC_X(r1), SC_Y(r1));
		sc_floor(w, SC_RD(1, SC_MX), SC_X(r1), SC_RD(1, SC_MY), SC_Y(r1));
		sc_op2(w, SC_MUL, SC_RD(1, SC_MX), SC_X(r1), sc_lit(w, 0.5f));
		sc_op1(w, SC_FRC, SC_RD(1, SC_MX), SC_X(r1));
		sc_op2(w, SC_ADD, SC_RD(1, SC_MXYZW), SC_X(r1), sc_lit(w, -0.25f));
		{
			const uint32_t killed = SC_RD(1, SC_MXYZW);
			sc_raw(w, SC_TEXKILL, 1, &killed);
		}
		sc_op1(w, SC_MOV, SC_RD(0, SC_MXYZW), SC_W(r0));
	}
	else if (!strcmp(word, "depth_encode"))
	{
		/* the depth's bytes: c0 what brings each to the lowest, c1 what is made of it */
		sc_sample(w, 0, at, 0, false);
		sc_op1(w, SC_MOV, SC_RD(0, SC_MX) | SC_SATURATE, SC_X(r0));
		sc_op2(w, SC_MUL, SC_RD(1, SC_MXYZW), SC_X(r0), SC_C(0));
		sc_op2(w, SC_MUL, SC_RD(1, SC_MXYZW), r1, sc_lit(w, 1.0f / 256.0f));
		sc_op1(w, SC_FRC, SC_RD(1, SC_MXYZW), r1);
		sc_op2(w, SC_MUL, SC_RD(1, SC_MXYZW), r1, sc_lit(w, 256.0f));
		sc_floor(w, SC_RD(1, SC_MXYZW), r1, SC_RD(2, SC_MXYZW), r2);
		sc_op2(w, SC_MUL, SC_RD(1, SC_MXYZW), r1, SC_C(1));
		sc_op1(w, SC_MOV, SC_RD(0, SC_MXYZW), SC_SWZ(r1, SC_SWIZZLE(1, 2, 3, 3)));
	}
	else if (!strcmp(word, "depal_depth_565"))
	{
		sc_sample(w, 0, at, 0, false);
		sc_op1(w, SC_MOV, SC_RD(0, SC_MX) | SC_SATURATE, SC_X(r0));
		sc_op2(w, SC_MUL, SC_RD(0, SC_MXYZW), SC_X(r0), sc_lit(w, 65535.0f));
		sc_unpack16(w, SC_FORMAT_565);
	}
	else if (!strcmp(word, "depal") && l->arguments == 4)
	{
		/* a color's channel, as the place in the palette it stands for */
		const unsigned channel = l->channel == 'r' ? 0 : l->channel == 'g' ? 1 : l->channel == 'b' ? 2 : 3;
		sc_declare_sampler(w, 1, false);
		sc_sample(w, 0, at, 0, false);
		at = SC_SWZ(r0, SC_ALL_OF(channel));
		if (l->argument[1] != 0.0f)
		{
			sc_op2(w, SC_MUL, SC_RD(1, SC_MX), at, sc_lit(w, l->argument[0] / l->argument[1]));
			sc_op1(w, SC_FRC, SC_RD(1, SC_MX), SC_X(r1));
			sc_op3(w, SC_MAD, SC_RD(0, SC_MX), SC_X(r1), sc_lit(w, l->argument[1] * l->argument[2]), sc_lit(w, l->argument[3]));
		}
		else
			sc_op3(w, SC_MAD, SC_RD(0, SC_MX), at, sc_lit(w, l->argument[0] * l->argument[2]), sc_lit(w, l->argument[3]));
		sc_op1(w, SC_MOV, SC_RD(0, SC_MY), sc_lit(w, 0.0f));
		sc_sample(w, 0, r0, 1, false);
	}
	else if (!strcmp(word, "depal_5551_clut8") && l->arguments == 2)
	{
		/* the upper byte of it, but for green's two bits */
		sc_declare_sampler(w, 1, false);
		sc_sample(w, 0, at, 0, false);
		sc_floor(w, SC_RD(1, SC_MX), SC_W(r0), SC_RD(1, SC_MY), SC_Y(r1));
		sc_op2(w, SC_MUL, SC_RD(1, SC_MX), SC_X(r1), sc_lit(w, 128.0f));
		sc_op3(w, SC_MAD, SC_RD(1, SC_MX), SC_Z(r0), sc_lit(w, 64.0f), SC_X(r1));
		sc_floor(w, SC_RD(1, SC_MX), SC_X(r1), SC_RD(1, SC_MY), SC_Y(r1));
		sc_op3(w, SC_MAD, SC_RD(0, SC_MX), SC_X(r1), sc_lit(w, l->argument[0]), sc_lit(w, l->argument[1]));
		sc_op1(w, SC_MOV, SC_RD(0, SC_MY), sc_lit(w, 0.0f));
		sc_sample(w, 0, r0, 1, false);
	}
	else
		w->failed = true;
	if (depth)
	{
		sc_op1(w, SC_MOV, SC_TO(SC_KIND_DEPTH, SC_MXYZW), SC_X(r0));
		sc_op1(w, SC_MOV, SC_RD(1, SC_MXYZW), sc_lit(w, 0.0f));
		sc_op1(w, SC_MOV, SC_TO(SC_KIND_TARGET, SC_MXYZW), r1);
	}
	else
		sc_op1(w, SC_MOV, SC_TO(SC_KIND_TARGET, SC_MXYZW), r0);
}

bool d3d9sc_utility(d3d9sc_code_t *code, enum d3d9sc_model model, bool pixel, bool bgra, const char *line)
{
	sc_writer_t w;
	sc_line_t l;
	sc_begin(&w, code, model, pixel);
	if (!sc_parse(&l, line))
		return false;
	if (pixel)
		sc_utility_pixel(&w, &l);
	else
		sc_utility_vertex(&w, &l, bgra);
	return sc_end(&w);
}
