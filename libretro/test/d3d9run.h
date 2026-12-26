/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef LIBRETRO_TEST_D3D9RUN_H
#define LIBRETRO_TEST_D3D9RUN_H

/* Direct3D 9 shader tokens, models 2.0 and 3.0: held to the rules the runtime's
 * validator has, and run. C89. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct d9r_state
{
	/* what it is given: inputs by usage * 16 + index (position 0, normal 3, texcoord 5, color 10) */
	float constant[256][4];
	float input[176][4];
	float vpos[4];
	void (*sample)(void *user, unsigned unit, const float *at, float *rgba);
	void *user;
	/* what it gives */
	float output[176][4];
	uint8_t written[176];
	float target[4];
	float depth;
	int killed;
	int wrote_depth;
	const char *broken;
} d9r_state_t;

#define D9R_KEY(usage, index) ((usage) * 16u + (index))

static unsigned d9r_type(uint32_t t) { return ((t >> 28) & 7u) | ((t >> 8) & 0x18u); }
static float d9r_times(float a, float b) { return a == 0.0f || b == 0.0f ? 0.0f : a * b; }
static float d9r_dot(const float *a, const float *b, int n)
{
	float s = 0.0f;
	int i;
	for (i = 0; i < n; i++)
		s += d9r_times(a[i], b[i]);
	return s;
}

/* sources, slots, and what it is: 1 vertex, 2 pixel, 4 a scalar, 8 model 3 only */
static int d9r_op(unsigned op, unsigned *sources, unsigned *slots, unsigned *how)
{
	static const uint8_t table[][4] = {
		{ 1, 1, 1, 3 }, { 2, 2, 1, 3 }, { 4, 3, 1, 3 }, { 5, 2, 1, 3 }, { 6, 1, 1, 7 }, { 7, 1, 1, 7 }, { 8, 2, 1, 3 },
		{ 9, 2, 1, 3 }, { 10, 2, 1, 3 }, { 11, 2, 1, 3 }, { 12, 2, 1, 1 }, { 13, 2, 1, 1 }, { 14, 1, 1, 7 }, { 15, 1, 1, 7 },
		{ 18, 3, 2, 3 }, { 19, 1, 1, 3 }, { 32, 2, 3, 7 }, { 35, 1, 1, 3 }, { 36, 1, 3, 3 }, { 41, 2, 3, 11 }, { 42, 0, 1, 11 },
		{ 43, 0, 1, 11 }, { 65, 0, 1, 2 }, { 66, 2, 1, 2 }, { 88, 3, 1, 2 }, { 90, 3, 2, 2 }
	};
	unsigned i;
	for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
		if (table[i][0] == op)
		{
			*sources = table[i][1];
			*slots   = table[i][2];
			*how     = table[i][3];
			return 1;
		}
	return 0;
}

#define D9R_BREAK(why) do { if (!s->broken) s->broken = (why); } while (0)

/* Runs a shader; s->broken says what stops it. With @rules it is held to the
 * model's rules too, which Microsoft's compiler is trusted with for its own. The
 * instruction slots go to @arithmetic and @textures. */
static void d9r_run(d9r_state_t *s, const uint32_t *t, unsigned count, int rules, unsigned *arithmetic, unsigned *textures)
{
	static const uint8_t swizzles[8] = { 0xe4, 0x00, 0x55, 0xaa, 0xff, 0xc9, 0xd2, 0x1b };
	const int pixel = (t[0] >> 16) == 0xffffu, three = (t[0] & 0xffffu) == 0x300u;
	float temp[32][4], constant[256][4];
	uint8_t written[32], order[32], key_of_input[32], key_of_output[32], input_mask[32], output_mask[32];
	unsigned samplers = 0, at = 1, i, k, skip = 0, nest = 0, kinds, slots_done = 0, textures_done = 0, positioned = 0;
	int colored = 0;
	memset(temp, 0, sizeof(temp));
	memset(written, 0, sizeof(written));
	memset(order, 0, sizeof(order));
	memset(key_of_input, 255, sizeof(key_of_input));
	memset(key_of_output, 255, sizeof(key_of_output));
	memset(input_mask, 0, sizeof(input_mask));
	memset(output_mask, 0, sizeof(output_mask));
	memcpy(constant, s->constant, sizeof(constant));
	memset(s->written, 0, sizeof(s->written));
	memset(s->output, 0, sizeof(s->output));
	s->killed = s->wrote_depth = 0;
	s->depth  = 0.0f;
	s->broken = NULL;
	if (t[0] != ((pixel ? 0xffff0000u : 0xfffe0000u) | (three ? 0x300u : 0x200u)))
		D9R_BREAK("the version");
	while (!s->broken)
	{
		uint32_t word, d = 0, src[3];
		unsigned op, length, sources, slots, how, mask = 15, reg = 0, type = 0, constants = 0, inputs = 0, creg = 0, vreg = 0, deep = 0;
		float v[3][4], r[4];
		if (at >= count)
		{
			D9R_BREAK("no end");
			break;
		}
		word   = t[at];
		op     = word & 0xffffu;
		if (op == 0xffffu)
		{
			if (rules && at + 1 != count)
				D9R_BREAK("something after the end");
			break;
		}
		if (op == 0xfffeu)
		{
			at += 1 + ((word >> 16) & 0x7fffu);
			continue;
		}
		length = (word >> 24) & 15u;
		if (at + length >= count)
		{
			D9R_BREAK("cut short");
			break;
		}
		if (op == 81)
		{
			reg = t[at + 1] & 0x7ffu;
			if (reg >= (pixel ? (three ? 224u : 32u) : 256u))
				D9R_BREAK("a constant past the last");
			else
				memcpy(constant[reg], &t[at + 2], 16);
			at += 6;
			continue;
		}
		if (op == 31)
		{
			const uint32_t usage = t[at + 1];
			const unsigned key = D9R_KEY(usage & 15u, (usage >> 16) & 15u);
			d    = t[at + 2];
			type = d9r_type(d);
			reg  = d & 0x7ffu;
			mask = (d >> 16) & 15u;
			if (type == 10)
				samplers |= 1u << reg;
			else if (type == 17)
				;
			else if (type == 1 || type == 3)
			{
				/* a ps_2_0 says no usage: colors are v, texture coordinates t */
				const unsigned slot = type == 3 ? 16 + reg : reg;
				key_of_input[slot] = (uint8_t)(pixel && !three ? D9R_KEY(type == 3 ? 5u : 10u, reg) : key);
				input_mask[slot]   = (uint8_t)mask;
				if (rules && pixel && !three && usage != 0x80000000u)
					D9R_BREAK("a usage in a ps_2_0");
				if (rules && pixel && !three && type == 1 && reg > 1)
					D9R_BREAK("a color past the second");
			}
			else if (type == 6 && three && !pixel)
			{
				key_of_output[reg] = (uint8_t)key;
				output_mask[reg]   = (uint8_t)mask;
			}
			else
				D9R_BREAK("a declaration of an unknown kind");
			at += 3;
			continue;
		}
		if (!d9r_op(op, &sources, &slots, &how) || ((how & 8u) && !three) || !(how & (pixel ? 2u : 1u)))
		{
			static char why[64];
			sprintf(why, "an instruction the model has not: %u", op);
			D9R_BREAK(why);
			break;
		}
		if (op == 65 || op == 66)
			textures_done++;
		else
			slots_done += slots;
		if (op == 42 || op == 43)
		{
			if (op == 43)
			{
				nest--;
				if (skip > nest)
					skip = 0;
			}
			else if (!skip || skip == nest)
				skip = skip ? 0 : nest;
			at += 1 + length;
			continue;
		}
		kinds = op == 41 ? 0 : 1;
		if (kinds)
		{
			d    = t[at + 1];
			mask = (d >> 16) & 15u;
			reg  = d & 0x7ffu;
			type = d9r_type(d);
		}
		if (rules && length != kinds + sources)
			D9R_BREAK("an instruction of another length");
		for (i = 0; i < sources && op != 65; i++)
			src[i] = t[at + 1 + kinds + i];
		if (op == 65)
		{
			src[0]  = (d & ~0x00ff0000u) | 0x00e40000u;
			sources = 1;
			if (rules && mask != 15)
				D9R_BREAK("a kill by part of a register");
		}
		memset(v, 0, sizeof(v));
		for (i = 0; i < sources; i++)
		{
			const unsigned kind = d9r_type(src[i]), n = src[i] & 0x7ffu, modifier = (src[i] >> 24) & 15u, sw = (src[i] >> 16) & 0xffu;
			const float *from;
			unsigned need = op == 8 ? 7u : op == 9 ? 15u : op == 90 ? (i < 2 ? 3u : 1u) : op == 66 ? ((word >> 16) & 1u ? 11u : 3u)
				: op == 65 ? 15u : (how & 4u) || op == 41 ? 1u : op == 36 ? 7u : mask;
			if (op == 66 && i == 1)
				continue;
			if (rules)
			{
				if (modifier != 0 && modifier != 1 && !(three && modifier == 11) && !(three && modifier == 12))
					D9R_BREAK("a modifier the model has not");
				if (((how & 4u) || op == 41) && sw != 0x00u && sw != 0x55u && sw != 0xaau && sw != 0xffu)
					D9R_BREAK("a scalar that is not one component four times");
				if (pixel && !three)
				{
					for (k = 0; k < 8 && swizzles[k] != sw; k++)
						;
					if (k == 8)
						D9R_BREAK("a swizzle the model has not");
					if (op == 66 && (sw != 0xe4u || modifier))
						D9R_BREAK("a swizzled or negated coordinate");
				}
			}
			if (kind == 2)
			{
				from = constant[n & 255u];
				if (n >= (pixel ? (three ? 224u : 32u) : 256u))
					D9R_BREAK("a constant past the last");
				if (constants && creg != n && rules)
					D9R_BREAK("two constant registers in an instruction");
				constants = 1;
				creg      = n;
			}
			else if (kind == 1 || kind == 3)
			{
				const unsigned slot = kind == 3 ? 16 + n : n;
				if (slot > 31 || key_of_input[slot] >= 176)
				{
					D9R_BREAK("an input that is not declared");
					break;
				}
				from = s->input[key_of_input[slot]];
				if (inputs && vreg != slot && rules)
					D9R_BREAK("two input registers in an instruction");
				inputs = 1;
				vreg   = slot;
				for (k = 0; k < 4 && rules; k++)
					if (((need >> k) & 1u) && !((input_mask[slot] >> ((sw >> (2 * k)) & 3u)) & 1u))
						D9R_BREAK("a component read that is not declared");
			}
			else if (kind == 17)
				from = s->vpos;
			else if (kind == 0 && n < (pixel && !three ? 12u : pixel ? 32u : three ? 32u : 12u))
			{
				from = temp[n];
				for (k = 0; k < 4 && rules && !skip; k++)
					if (((need >> k) & 1u) && !((written[n] >> ((sw >> (2 * k)) & 3u)) & 1u))
						D9R_BREAK("a component read before it is written");
				if (order[n] > deep)
					deep = order[n];
			}
			else
			{
				D9R_BREAK("a source of an unknown kind");
				break;
			}
			for (k = 0; k < 4; k++)
			{
				float x = from[(sw >> (2 * k)) & 3u];
				if (modifier == 11 || modifier == 12)
					x = (float)fabs(x);
				v[i][k] = modifier == 1 || modifier == 12 ? -x : x;
			}
		}
		if (s->broken)
			break;
		if (op == 41)
		{
			const unsigned how_compared = (word >> 16) & 7u;
			const float a = v[0][0], b = v[1][0];
			const int yes = how_compared == 1 ? a > b : how_compared == 2 ? a == b : how_compared == 3 ? a >= b
				: how_compared == 4 ? a < b : how_compared == 5 ? a != b : a <= b;
			nest++;
			if (!skip && !yes)
				skip = nest;
			at += 1 + length;
			continue;
		}
		if (skip)
		{
			at += 1 + length;
			continue;
		}
		if (op == 65)
		{
			/* (x, y and z on some devices, w as well on others) */
			if (v[0][0] < 0.0f || v[0][1] < 0.0f || v[0][2] < 0.0f || (rules && v[0][3] < 0.0f))
				s->killed = 1;
			at += 1 + length;
			continue;
		}
		for (k = 0; k < 4; k++)
		{
			const float a = v[0][k], b = v[1][k], c = v[2][k];
			switch (op)
			{
				case 1:  r[k] = a; break;
				case 2:  r[k] = a + b; break;
				case 4:  r[k] = d9r_times(a, b) + c; break;
				case 5:  r[k] = d9r_times(a, b); break;
				case 6:  r[k] = a == 0.0f ? 3.4e38f : 1.0f / a; break;
				case 7:  r[k] = a == 0.0f ? 3.4e38f : (float)(1.0 / sqrt(fabs(a))); break;
				case 8:  r[k] = d9r_dot(v[0], v[1], 3); break;
				case 9:  r[k] = d9r_dot(v[0], v[1], 4); break;
				case 10: r[k] = a < b ? a : b; break;
				case 11: r[k] = a >= b ? a : b; break;
				case 12: r[k] = a < b ? 1.0f : 0.0f; break;
				case 13: r[k] = a >= b ? 1.0f : 0.0f; break;
				case 14: r[k] = (float)pow(2.0, a); break;
				case 15: r[k] = a == 0.0f ? -3.4e38f : (float)(log(fabs(a)) / log(2.0)); break;
				case 18: r[k] = d9r_times(a, b) + d9r_times(1.0f - a, c); break;
				case 19: r[k] = a - (float)floor(a); break;
				case 32: r[k] = (float)pow(fabs(a), b); break;
				case 35: r[k] = (float)fabs(a); break;
				case 36: r[k] = d9r_times(a, (float)(1.0 / sqrt(d9r_dot(v[0], v[0], 3)))); break;
				case 88: r[k] = a >= 0.0f ? b : c; break;
				case 90: r[k] = d9r_dot(v[0], v[1], 2) + v[2][0]; break;
				default: r[k] = 0.0f; break;
			}
		}
		if (op == 66)
		{
			const unsigned unit = src[1] & 15u;
			float where[4];
			if (rules && (d9r_type(src[1]) != 10 || !((samplers >> unit) & 1u)))
				D9R_BREAK("a sampler that was not declared");
			if (rules && (mask != 15 || type != 0))
				D9R_BREAK("a texture read to part of a register");
			memcpy(where, v[0], sizeof(where));
			if ((word >> 16) & 1u)
				for (k = 0; k < 3; k++)
					where[k] /= v[0][3];
			s->sample(s->user, unit, where, r);
			deep++;
			if (rules && !three && deep > 4)
				D9R_BREAK("dependent texture reads too deep");
		}
		if ((d >> 20) & 1u)
		{
			if (rules && !pixel && !three)
				D9R_BREAK("a vs_2_0's result clamped");
			for (k = 0; k < 4; k++)
				r[k] = r[k] >= 0.0f ? (r[k] > 1.0f ? 1.0f : r[k]) : 0.0f;
		}
		if (rules && op == 32 && d9r_type(src[1]) == 0 && type == 0 && (src[1] & 0x7ffu) == reg)
			D9R_BREAK("a power written over its exponent");
		if (rules && op == 18 && type == 0 && ((d9r_type(src[0]) == 0 && (src[0] & 0x7ffu) == reg) || (d9r_type(src[2]) == 0 && (src[2] & 0x7ffu) == reg)))
			D9R_BREAK("a lrp written over its first or third source");
		if (type == 0)
		{
			if (reg >= (three ? 32u : 12u))
			{
				D9R_BREAK("a register past the last");
				break;
			}
			for (k = 0; k < 4; k++)
				if ((mask >> k) & 1u)
					temp[reg][k] = r[k];
			written[reg] |= (uint8_t)mask;
			if (op == 66 || deep > order[reg])
				order[reg] = (uint8_t)deep;
		}
		else if (pixel && (type == 8 || type == 9))
		{
			if (rules && op != 1)
				D9R_BREAK("a result that is not moved there");
			if (type == 9)
			{
				s->depth       = r[0];
				s->wrote_depth = 1;
				for (k = 0; k < 4; k++)
					if ((mask >> k) & 1u)
						s->depth = r[k];
			}
			else
			{
				for (k = 0; k < 4; k++)
					if ((mask >> k) & 1u)
						s->target[k] = r[k];
				colored = 1;
				if (rules && (mask != 15 || reg))
					D9R_BREAK("part of a target, or another");
			}
		}
		else if (!pixel && (type == 4 || type == 5 || type == 6))
		{
			const unsigned key = three ? key_of_output[reg & 31u] : D9R_KEY(type == 4 ? 0u : type == 5 ? 10u : 5u, reg);
			if (key >= 176)
			{
				D9R_BREAK("an output that is not declared");
				break;
			}
			if (rules && three && (mask & ~output_mask[reg & 31u]))
				D9R_BREAK("a component written that is not declared");
			for (k = 0; k < 4; k++)
				if ((mask >> k) & 1u)
					s->output[key][k] = r[k];
			s->written[key] |= (uint8_t)mask;
			if (key == 0)
				positioned |= mask;
		}
		else
			D9R_BREAK("a result of an unknown kind");
		at += 1 + length;
	}
	if (!s->broken && rules)
	{
		if (pixel ? !colored : positioned != 15)
			D9R_BREAK("a result that is not written");
		if (nest)
			D9R_BREAK("a branch without its end");
		if (!three && slots_done > (pixel ? 64u : 256u))
			D9R_BREAK("too many instructions");
		if (!three && textures_done > 32)
			D9R_BREAK("too many texture instructions");
	}
	if (arithmetic)
		*arithmetic = slots_done;
	if (textures)
		*textures = textures_done;
}

#endif
