#include <cstring>
#include <cstdint>

#include "Common/Data/Convert/ColorConv.h"
#include "Common/GPU/thin3d.h"
#include "Common/Log.h"

namespace Draw {

RefCountedObject::~RefCountedObject() {
	const int rc = retro_atomic_load_acquire_int(&refcount_);
	_dbg_assert_msg_(rc == 0xDEDEDE, "Unexpected refcount %d in object of type '%s'", rc, name_);
}

bool RefCountedObject::Release() {
	const int before = retro_atomic_fetch_sub_int(&refcount_, 1);
	if (before > 0 && before < 10000) {
		if (before == 1) {
			// Make it very obvious if we try to free this again.
			retro_atomic_store_relaxed_int(&refcount_, 0xDEDEDE);
			delete this;
			return true;
		}
	} else {
		// No point in printing the name here if the object has already been free-d, it'll be corrupt and dangerous to print.
		_dbg_assert_msg_(false, "Refcount (%d) invalid for object %p - corrupt?", before, this);
	}
	return false;
}

static const UniformDesc vsUniforms[] = {
	{ "WorldViewProj", 0, -1, UNIFORM_MATRIX4X4, 0 },
	{ "TintSaturation", 4, -1, UNIFORM_FLOAT2, 64 },
};

const UniformBufferDesc vsColBufDesc = { sizeof(VsColUB), vsUniforms, 2 };
const UniformBufferDesc vsTexColBufDesc = { sizeof(VsTexColUB), vsUniforms, 2 };

ShaderModule *CreateShader(DrawContext *draw, ShaderStage stage, const std::vector<ShaderSource> &sources) {
	uint32_t supported = draw->GetSupportedShaderLanguages();
	for (const auto &iter : sources) {
		if ((uint32_t)iter.lang & supported) {
			return draw->CreateShaderModule(stage, iter.lang, (const uint8_t *)iter.src, strlen(iter.src));
		}
	}
	return nullptr;
}

bool DrawContext::CreatePresets() {
	INFO_LOG(Log::G3D, "Creating thin3d preset shaders...");
	bool tintSupported = !(bugs_ & GPU_BUG_RASPBERRY_SHADER_COMP_HANG);

	char code[PRESET_SHADER_SIZE];

	for (int i = 0; i < VS_MAX_PRESET; i++) {
		GeneratePresetVs(code, &shaderLanguageDesc_, (VertexShaderPreset)i, tintSupported);
		vsPresets_[i] = CreateShaderModule(SHADER_STAGE_VERTEX, shaderLanguageDesc_.shaderLanguage, (const uint8_t *)code, strlen(code));
		if (!vsPresets_[i]) {
			WARN_LOG(Log::G3D, "Failed to create vertex shader preset %d", i);
			return false;
		}
	}
	for (int i = 0; i < FS_MAX_PRESET; i++) {
		GeneratePresetFs(code, &shaderLanguageDesc_, (FragmentShaderPreset)i);
		fsPresets_[i] = CreateShaderModule(SHADER_STAGE_FRAGMENT, shaderLanguageDesc_.shaderLanguage, (const uint8_t *)code, strlen(code));
		if (!fsPresets_[i]) {
			WARN_LOG(Log::G3D, "Failed to create fragment shader preset %d", i);
			return false;
		}
	}
	return true;
}

void DrawContext::DestroyPresets() {
	for (int i = 0; i < VS_MAX_PRESET; i++) {
		if (vsPresets_[i]) {
			vsPresets_[i]->Release();
			vsPresets_[i] = nullptr;
		}
	}
	for (int i = 0; i < FS_MAX_PRESET; i++) {
		if (fsPresets_[i]) {
			fsPresets_[i]->Release();
			fsPresets_[i] = nullptr;
		}
	}
}

// TODO: This is missing the conversion to the quarter-range we use if depth clamp is not available.
// That conversion doesn't necessarily belong here in thin3d, though.
}  // namespace Draw
