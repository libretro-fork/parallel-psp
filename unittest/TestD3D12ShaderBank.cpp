// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
// The Direct3D 12 shader bank (Common/GPU/D3D12/D3D12ShaderBank.h) against the
// Vulkan bank it is made from: a module for a module, made from the bank that is
// checked in, every container signed, and every pixel shader's inputs where the
// vertex shaders of its family leave them.
#include <cstring>
#include <vector>

#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#include "Common/GPU/Vulkan/BuiltinVulkanShaders.h"
#include "Tools/d3d12/dxbc_hash.h"
#include "unittest/UnitTest.h"

namespace {
struct Element {
	char name[24];
	uint32_t index, reg, mask;
};

uint32_t Word(const uint8_t *p) {
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

// The elements of a container's input (ISG1) or output (OSG1) signature.
std::vector<Element> Signature(const uint8_t *c, size_t size, const char *part) {
	std::vector<Element> elements;
	const uint32_t parts = Word(c + 28);
	for (uint32_t i = 0; i < parts; i++) {
		const uint32_t at = Word(c + 32 + 4 * i);
		if (at + 8 > size || memcmp(c + at, part, 4) != 0)
			continue;
		const uint8_t *p = c + at + 8;
		for (uint32_t k = 0; k < Word(p); k++) {
			const uint8_t *e = p + 8 + k * 32;
			Element element{};
			strncpy(element.name, (const char *)p + Word(e + 4), sizeof(element.name) - 1);
			element.index = Word(e + 8);
			element.reg = Word(e + 20);
			element.mask = e[24];
			elements.push_back(element);
		}
	}
	return elements;
}
}  // namespace

bool TestD3D12ShaderBank() {
	EXPECT_TRUE(d3d12_bank_open());
	// Made from the Vulkan bank as it is: regenerate with Tools/BuildD3D12ShaderBank.py.
	EXPECT_EQ_INT(d3d12_bank_count(), (unsigned)BuiltinVulkanShaderCount());
	EXPECT_EQ_HEX(d3d12_bank_source_crc(), BuiltinVulkanShaderBankCrc());

	unsigned containers = 0, links = 0;
	for (unsigned i = 0; i < d3d12_bank_count(); i++) {
		const d3d12_bank_entry_t *entry = d3d12_bank_entry(i);
		EXPECT_EQ_INT(entry->stage, BuiltinVulkanShaderStage(i));
		for (unsigned k = 0; k < entry->count; k++) {
			size_t size = 0;
			const uint8_t *c = (const uint8_t *)d3d12_bank_container(i, entry->mask[k], &size);
			EXPECT_TRUE(c != nullptr && size > 32 && !memcmp(c, "DXBC", 4));
			EXPECT_EQ_INT(Word(c + 24), (uint32_t)size);
			// Direct3D 12 refuses a container whose checksum is not its own.
			std::vector<uint8_t> copy(c, c + size);
			memset(copy.data() + 4, 0, 16);
			dxbc_sign(copy.data(), (unsigned)size);
			EXPECT_TRUE(!memcmp(copy.data() + 4, c + 4, 16));
			containers++;
		}
		if (entry->stage != D3D12_BANK_STAGE_PIXEL || !entry->count)
			continue;
		size_t pixelSize = 0;
		const uint8_t *pixel = (const uint8_t *)d3d12_bank_container(i, 0, &pixelSize);
		const std::vector<Element> inputs = Signature(pixel, pixelSize, "ISG1");
		for (unsigned v = 0; v < d3d12_bank_count(); v++) {
			const d3d12_bank_entry_t *vertex = d3d12_bank_entry(v);
			if (vertex->stage != D3D12_BANK_STAGE_VERTEX || vertex->family != entry->family || !vertex->count)
				continue;
			size_t vertexSize = 0;
			const uint8_t *c = (const uint8_t *)d3d12_bank_container(v, entry->mask[0], &vertexSize);
			EXPECT_TRUE(c != nullptr);
			const std::vector<Element> outputs = Signature(c, vertexSize, "OSG1");
			for (const Element &in : inputs) {
				bool found = false;
				for (const Element &out : outputs) {
					if (!strcmp(in.name, out.name) && in.index == out.index) {
						found = in.reg == out.reg && (in.mask & ~out.mask) == 0;
						break;
					}
				}
				EXPECT_TRUE(found);
			}
			links++;
		}
	}
	EXPECT_TRUE(containers > 0 && links > 0);
	// A module past the end, and a vertex shader asked for outputs no pixel shader reads.
	size_t size = 0;
	EXPECT_TRUE(d3d12_bank_entry(d3d12_bank_count()) == nullptr);
	for (unsigned i = 0; i < d3d12_bank_count(); i++) {
		if (d3d12_bank_entry(i)->stage == D3D12_BANK_STAGE_VERTEX && d3d12_bank_entry(i)->count) {
			EXPECT_TRUE(d3d12_bank_container(i, 0x80, &size) == nullptr);
			break;
		}
	}
	d3d12_bank_close();
	EXPECT_TRUE(d3d12_bank_container(0, 0, &size) == nullptr);
	return true;
}
