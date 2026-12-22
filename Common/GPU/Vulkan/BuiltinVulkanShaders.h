// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

// Uses Vulkan shader stage bits without depending on Vulkan headers. Returns
// false without changing spirv when the source is not in the fixed bank.
// Source matching treats CRLF and LF identically, including asset-pack inputs.
bool LookupBuiltinVulkanShader(uint32_t stage, const char *source, std::vector<uint32_t> &spirv);

// The same match for a renderer that has the bank in a form of its own (the
// Direct3D 12 shader bank): the module's index in the bank, and the (id, value)
// of each specialization constant the source sets.
bool LookupBuiltinVulkanShaderIndex(uint32_t stage, const char *source, size_t *index, std::vector<std::pair<uint32_t, uint32_t>> &specializations);

// For what is generated from the bank (the Direct3D 12 shader bank): how many
// modules it has, a module's stage, and the CRC-32 of the packed modules in order.
size_t BuiltinVulkanShaderCount();
uint32_t BuiltinVulkanShaderStage(size_t index);
uint32_t BuiltinVulkanShaderBankCrc();
