/* Copyright (c) 2015- PPSSPP Project.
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

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include "GPU/D3D11/GPU_D3D11.h"

#include "Common/GPU/D3D9/D3DCompilerLoader.h"
#include "Common/MemoryUtil.h"
#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/VertexShaderGenerator.h"
#include "GPU/GPUState.h"

enum
{
	CODE_BUFFER_SIZE = 32768
};

typedef char base_block_fits[sizeof(UB_VS_FS_Base) <= 512 ? 1 : -1];
typedef char light_block_fits[sizeof(UB_VS_Lights) <= 512 ? 1 : -1];

/* The end of a line, and how long it is without what is blank at its end */
static const char *line_end(const char *line, const char *end, int *length)
{
	const char *next = line;

	while (next < end && *next && *next != '\n')
		next++;
	*length = (int)(next - line);
	while (*length > 0 && (unsigned char)line[*length - 1] <= ' ')
		(*length)--;
	return next;
}

static void log_warnings(const char *text, size_t size)
{
	const char *end;
	static const char useless[] = "pow(f, e) will not work for negative f";
	end = text + size;
	while (text < end && *text)
	{
		const char *next;
		bool skip;
		int length, i;

		next = line_end(text, end, &length);
		skip = length <= 1; /* ignore single nulls, not sure how they appear. */
		for (i = 0; !skip && i + (int)sizeof(useless) - 1 <= length; i++)
			skip = !memcmp(text + i, useless, sizeof(useless) - 1);
		if (!skip)
			WARN_LOG(LOG_G3D, "%.*s", length, text);
		text = next + 1;
	}
}

static void log_errors(const char *text, size_t size, const char *code)
{
	const char *end = code + strlen(code);
	int number = 1;

	ERROR_LOG(LOG_G3D, "%.*s", (int)size, text);
	OutputDebugStringA(text);
	while (code < end)
	{
		int length;
		const char *next = line_end(code, end, &length);

		ERROR_LOG(LOG_G3D, "%4d: %.*s", number++, length, code);
		code = next + 1;
	}
}

ID3DBlob *d3d11_compile(const char *code, const char *target)
{
	ID3DBlob *compiled = NULL;
	ID3DBlob *messages = NULL;
	const HRESULT result = ptr_D3DCompile(code, strlen(code), NULL, NULL, NULL, "main", target, 0, 0, &compiled, &messages);

	if (messages)
	{
		const char *text = (const char *)ID3D10Blob_GetBufferPointer(messages);
		const size_t size = ID3D10Blob_GetBufferSize(messages);

		if (SUCCEEDED(result))
			log_warnings(text, size);
		else
			log_errors(text, size, code);
		ID3D10Blob_Release(messages);
	}
	return compiled;
}

static void init_device_objects(d3d11_shaders_t *s)
{
	D3D11_BUFFER_DESC desc;

	memset(&desc, 0, sizeof(desc));
	desc.Usage = D3D11_USAGE_DYNAMIC;
	desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	desc.ByteWidth = sizeof(UB_VS_FS_Base);
	D3D11_CHECK(ID3D11Device_CreateBuffer(s->device, &desc, NULL, &s->baseBuffer));
	desc.ByteWidth = sizeof(UB_VS_Lights);
	D3D11_CHECK(ID3D11Device_CreateBuffer(s->device, &desc, NULL, &s->lightBuffer));
}

static void clear(d3d11_shaders_t *s)
{
	void *shader;
	u32 i = 0;

	while ((shader = key_map_next(&s->fragment, &i)))
		ID3D11PixelShader_Release((ID3D11PixelShader *)shader);
	i = 0;
	while ((shader = key_map_next(&s->vertex, &i)))
	{
		d3d11_vertex_shader_t *vs = (d3d11_vertex_shader_t *)shader;

		if (vs->module)
			ID3D11VertexShader_Release(vs->module);
		if (vs->bytecode)
			ID3D10Blob_Release(vs->bytecode);
		free(vs);
	}
	key_map_clear(&s->fragment);
	key_map_clear(&s->vertex);
	s->lastFSID = SHADER_ID_INVALID;
	s->lastVSID = SHADER_ID_INVALID;
	s->lastVertex = NULL;
	s->lastFragment = NULL;
	gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

static void destroy_device_objects(d3d11_shaders_t *s)
{
	if (s->baseBuffer)
		ID3D11Buffer_Release(s->baseBuffer);
	if (s->lightBuffer)
		ID3D11Buffer_Release(s->lightBuffer);
	s->baseBuffer = NULL;
	s->lightBuffer = NULL;
	clear(s);
}

void d3d11_shaders_device_lost(d3d11_shaders_t *s)
{
	destroy_device_objects(s);
	s->draw = NULL;
	s->device = NULL;
	s->context = NULL;
}

void d3d11_shaders_device_restore(d3d11_shaders_t *s, DrawContext *draw)
{
	/* The restored context can be a new device, so don't keep the old pointers. */
	s->draw = draw;
	s->device = (ID3D11Device *)draw_native(draw, DRAW_NATIVE_DEVICE);
	s->context = (ID3D11DeviceContext *)draw_native(draw, DRAW_NATIVE_CONTEXT);
	s->featureLevel = (D3D_FEATURE_LEVEL)draw_native(draw, DRAW_NATIVE_FEATURE_LEVEL);
	init_device_objects(s);
}

bool d3d11_shaders_init(d3d11_shaders_t *s, DrawContext *draw)
{
	key_map_init(&s->vertex, sizeof(VShaderID));
	key_map_init(&s->fragment, sizeof(FShaderID));
	s->code = (char *)malloc(CODE_BUFFER_SIZE);
	s->uniforms = (d3d11_uniforms_t *)AllocateAlignedMemory(sizeof(*s->uniforms), 16);
	d3d11_shaders_device_restore(s, draw);
	if (!s->code || !s->uniforms)
		return false;
	memset(s->uniforms, 0, sizeof(*s->uniforms));
	return true;
}

void d3d11_shaders_free(d3d11_shaders_t *s)
{
	destroy_device_objects(s);
	key_map_free(&s->fragment);
	key_map_free(&s->vertex);
	FreeAlignedMemory(s->uniforms);
	free(s->code);
}

void d3d11_shaders_clear(d3d11_shaders_t *s)
{
	clear(s);
	gstate_c_dirty(DIRTY_ALL_UNIFORMS);
}

static void upload(d3d11_shaders_t *s, ID3D11Buffer *buffer, const void *data, size_t size)
{
	D3D11_MAPPED_SUBRESOURCE map;
	/* Map fails after device removal, and map.pData is garbage then. */
	if (SUCCEEDED(ID3D11DeviceContext_Map(s->context, (ID3D11Resource *)buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
	{
		memcpy(map.pData, data, size);
		ID3D11DeviceContext_Unmap(s->context, (ID3D11Resource *)buffer, 0);
	}
}

static void update_uniforms(d3d11_shaders_t *s, bool pixelMapped)
{
	const uint64_t dirty = gstate_c_dirty_uniforms();
	ID3D11Buffer *buffers[2];

	if (dirty & DIRTY_BASE_UNIFORMS)
	{
		BaseUpdateUniforms(&s->uniforms->base, dirty, pixelMapped);
		upload(s, s->baseBuffer, &s->uniforms->base, sizeof(s->uniforms->base));
	}
	if (dirty & DIRTY_LIGHT_UNIFORMS)
	{
		LightUpdateUniforms(&s->uniforms->lights, dirty);
		upload(s, s->lightBuffer, &s->uniforms->lights, sizeof(s->uniforms->lights));
	}
	gstate_c_clean_uniforms();
	buffers[0] = s->baseBuffer;
	buffers[1] = s->lightBuffer;
	ID3D11DeviceContext_VSSetConstantBuffers(s->context, 0, 2, buffers);
	ID3D11DeviceContext_PSSetConstantBuffers(s->context, 0, 1, buffers);
}

static const d3d11_vertex_shader_t *vertex_shader(d3d11_shaders_t *s, VShaderID id)
{
	d3d11_vertex_shader_t *vs;
	uint64_t uniformMask;

	void **found = key_map_find(&s->vertex, &id);
	uint32_t attrMask, flags;
	if (found)
		return (const d3d11_vertex_shader_t *)*found;
	vs = (d3d11_vertex_shader_t *)calloc(1, sizeof(*vs));
	if (!vs || !key_map_add(&s->vertex, &id, vs))
	{
		free(vs);
		return NULL;
	}
	GenerateVertexShader(id, s->code, &s->draw->shaderLanguageDesc, s->draw->bugs, &attrMask, &uniformMask, &flags, false);
	vs->bytecode = d3d11_compile(s->code, s->featureLevel <= D3D_FEATURE_LEVEL_9_3 ? "vs_4_0_level_9_1" : "vs_4_0");
	if (vs->bytecode && FAILED(ID3D11Device_CreateVertexShader(s->device, ID3D10Blob_GetBufferPointer(vs->bytecode), ID3D10Blob_GetBufferSize(vs->bytecode), NULL, &vs->module)))
		vs->module = NULL;
	return vs;
}

static ID3D11PixelShader *fragment_shader(d3d11_shaders_t *s, FShaderID id)
{
	ID3D11PixelShader *fs;
	ID3DBlob *bytecode;
	uint64_t uniformMask;
	uint32_t flags;

	void **found = key_map_find(&s->fragment, &id);
	fs = NULL;
	if (found)
		return (ID3D11PixelShader *)*found;
	GenerateFragmentShader(id, s->code, &s->draw->shaderLanguageDesc, s->draw->bugs, &uniformMask, &flags, false);
	bytecode = d3d11_compile(s->code, s->featureLevel <= D3D_FEATURE_LEVEL_9_3 ? "ps_4_0_level_9_1" : "ps_4_0");
	if (bytecode)
	{
		if (FAILED(ID3D11Device_CreatePixelShader(s->device, ID3D10Blob_GetBufferPointer(bytecode), ID3D10Blob_GetBufferSize(bytecode), NULL, &fs)))
			fs = NULL;
		ID3D10Blob_Release(bytecode);
	}
	if (!key_map_add(&s->fragment, &id, fs) && fs)
	{
		ID3D11PixelShader_Release(fs);
		return NULL;
	}
	return fs;
}

const d3d11_vertex_shader_t *d3d11_shaders_apply(d3d11_shaders_t *s, u32 vertexType, const ComputedPipelineState *pipelineState, bool useHWTransform, ClipInfoFlags clipInfoFlags, bool pixelMapped)
{
	VShaderID vsid = s->lastVSID;
	FShaderID fsid = s->lastFSID;

	if (gstate_c_is_dirty(DIRTY_VERTEXSHADER_STATE))
	{
		gstate_c_clean(DIRTY_VERTEXSHADER_STATE);
		vsid = ComputeVertexShaderID(vertexType, useHWTransform, clipInfoFlags);
	}
	if (gstate_c_is_dirty(DIRTY_FRAGMENTSHADER_STATE))
	{
		gstate_c_clean(DIRTY_FRAGMENTSHADER_STATE);
		fsid = ComputeFragmentShaderID(pipelineState, s->draw->bugs, clipInfoFlags);
	}
	/* No need to look up the same shaders as last time. */
	if (!s->lastVertex || vsid != s->lastVSID)
		s->lastVertex = vertex_shader(s, vsid);
	if (!s->lastFragment || fsid != s->lastFSID)
		s->lastFragment = fragment_shader(s, fsid);
	s->lastVSID = vsid;
	s->lastFSID = fsid;
	if (!s->lastVertex || !s->lastVertex->module || !s->lastFragment)
		return NULL;

	ID3D11DeviceContext_PSSetShader(s->context, s->lastFragment, NULL, 0);
	ID3D11DeviceContext_VSSetShader(s->context, s->lastVertex->module, NULL, 0);
	update_uniforms(s, pixelMapped);
	return s->lastVertex;
}
