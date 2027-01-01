/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
 * The Direct3D 12 shader bank (Common/GPU/D3D12/D3D12ShaderBank.h) against the
 * Vulkan bank it is made from: a module for a module, made from the bank that is
 * checked in, every container signed, and every pixel shader's inputs where the
 * vertex shaders of its family leave them. */
#include <string.h>

#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#include "Common/GPU/Vulkan/BuiltinVulkanShaders.h"
#include "Tools/d3d12/dxbc_hash.h"
#include "unittest/UnitTest.h"

#define MOST_ELEMENTS 32

typedef struct element
{
	const char *name;
	uint32_t index, reg, mask;
} element_t;

static uint32_t word(const uint8_t *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* The elements of a container's input (ISG1) or output (OSG1) signature, and how many there are */
static unsigned signature(const uint8_t *c, size_t size, const char *part, element_t *elements)
{
	const uint32_t parts = word(c + 28);
	unsigned count = 0;
	uint32_t i, k;

	for (i = 0; i < parts; i++)
	{
		const uint32_t at = word(c + 32 + 4 * i);
		const uint8_t *p = c + at + 8;

		if (at + 8 > size || memcmp(c + at, part, 4))
			continue;
		for (k = 0; k < word(p) && count < MOST_ELEMENTS; k++)
		{
			const uint8_t *e = p + 8 + k * 32;

			elements[count].name = (const char *)p + word(e + 4);
			elements[count].index = word(e + 8);
			elements[count].reg = word(e + 20);
			elements[count++].mask = e[24];
		}
	}
	return count;
}

/* Direct3D 12 refuses a container whose checksum is not its own. */
static bool is_signed(const uint8_t *c, size_t size)
{
	uint8_t *copy = (uint8_t *)test_alloc(size);
	bool same;

	memcpy(copy, c, size);
	memset(copy + 4, 0, 16);
	dxbc_sign(copy, (unsigned)size);
	same = !memcmp(copy + 4, c + 4, 16);
	free(copy);
	return same;
}

/* Whether all that the pixel shader reads is where the vertex shader leaves it */
static bool fits(const element_t *inputs, unsigned num_inputs, const element_t *outputs, unsigned num_outputs)
{
	unsigned i, k;

	for (i = 0; i < num_inputs; i++)
	{
		for (k = 0; k < num_outputs; k++)
			if (!strcmp(inputs[i].name, outputs[k].name) && inputs[i].index == outputs[k].index)
				break;
		if (k == num_outputs || inputs[i].reg != outputs[k].reg || (inputs[i].mask & ~outputs[k].mask))
			return false;
	}
	return true;
}

bool TestD3D12ShaderBank(void)
{
	static element_t inputs[MOST_ELEMENTS], outputs[MOST_ELEMENTS];
	unsigned containers = 0, links = 0, i, k, v;
	size_t size = 0;

	EXPECT_TRUE(d3d12_bank_open());
	/* Made from the Vulkan bank as it is: regenerate with Tools/BuildD3D12ShaderBank.py. */
	EXPECT_EQ_INT(d3d12_bank_count(), builtin_shader_count());
	EXPECT_EQ_HEX(d3d12_bank_source_crc(), builtin_shader_bank_crc());

	for (i = 0; i < d3d12_bank_count(); i++)
	{
		const d3d12_bank_entry_t *entry = d3d12_bank_entry(i);
		const uint8_t *c;
		unsigned num_inputs;

		EXPECT_EQ_INT(entry->stage, builtin_shader_stage(i));
		for (k = 0; k < entry->count; k++)
		{
			c = (const uint8_t *)d3d12_bank_container(i, entry->mask[k], &size);
			EXPECT_TRUE(c && size > 32 && !memcmp(c, "DXBC", 4));
			EXPECT_EQ_INT(word(c + 24), (uint32_t)size);
			EXPECT_TRUE(is_signed(c, size));
			containers++;
		}
		if (entry->stage != D3D12_BANK_STAGE_PIXEL || !entry->count)
			continue;
		c = (const uint8_t *)d3d12_bank_container(i, 0, &size);
		num_inputs = signature(c, size, "ISG1", inputs);
		for (v = 0; v < d3d12_bank_count(); v++)
		{
			const d3d12_bank_entry_t *vertex = d3d12_bank_entry(v);

			if (vertex->stage != D3D12_BANK_STAGE_VERTEX || vertex->family != entry->family || !vertex->count)
				continue;
			c = (const uint8_t *)d3d12_bank_container(v, entry->mask[0], &size);
			EXPECT_TRUE(c);
			EXPECT_TRUE(fits(inputs, num_inputs, outputs, signature(c, size, "OSG1", outputs)));
			links++;
		}
	}
	EXPECT_TRUE(containers > 0 && links > 0);
	/* A module past the end, and a vertex shader asked for outputs no pixel shader reads. */
	EXPECT_TRUE(!d3d12_bank_entry(d3d12_bank_count()));
	for (i = 0; i < d3d12_bank_count(); i++)
		if (d3d12_bank_entry(i)->stage == D3D12_BANK_STAGE_VERTEX && d3d12_bank_entry(i)->count)
			break;
	EXPECT_TRUE(i < d3d12_bank_count() && !d3d12_bank_container(i, 0x80, &size));
	d3d12_bank_close();
	EXPECT_TRUE(!d3d12_bank_container(0, 0, &size));
	return true;
}
