#include <cstdio>
#include <vector>
#include <string>
#include <map>

#include "ppsspp_config.h"

#include "Common/Data/Convert/ColorConv.h"
#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/Math/math_util.h"
#include "Common/System/System.h"
#include "Common/Log.h"
#include "Common/GPU/thin3d_class.h"
#include "Common/GPU/Shader.h"
#include "Common/GPU/OpenGL/DataFormatGL.h"
#include "Common/GPU/OpenGL/GLCommon.h"
#include "Common/GPU/OpenGL/GLFeatures.h"

#include "Common/GPU/OpenGL/GLRenderManager.h"

// #define DEBUG_READ_PIXELS 1


static const unsigned short compToGL[] = {
	GL_NEVER,
	GL_LESS,
	GL_EQUAL,
	GL_LEQUAL,
	GL_GREATER,
	GL_NOTEQUAL,
	GL_GEQUAL,
	GL_ALWAYS
};

static const unsigned short blendEqToGL[] = {
	GL_FUNC_ADD,
	GL_FUNC_SUBTRACT,
	GL_FUNC_REVERSE_SUBTRACT,
	GL_MIN,
	GL_MAX,
};

static const unsigned short blendFactorToGL[] = {
	GL_ZERO,
	GL_ONE,
	GL_SRC_COLOR,
	GL_ONE_MINUS_SRC_COLOR,
	GL_DST_COLOR,
	GL_ONE_MINUS_DST_COLOR,
	GL_SRC_ALPHA,
	GL_ONE_MINUS_SRC_ALPHA,
	GL_DST_ALPHA,
	GL_ONE_MINUS_DST_ALPHA,
	GL_CONSTANT_COLOR,
	GL_ONE_MINUS_CONSTANT_COLOR,
	GL_CONSTANT_ALPHA,
	GL_ONE_MINUS_CONSTANT_ALPHA,
#if !defined(USING_GLES2)   // TODO: Remove when we have better headers
	GL_SRC1_COLOR,
	GL_ONE_MINUS_SRC1_COLOR,
	GL_SRC1_ALPHA,
	GL_ONE_MINUS_SRC1_ALPHA,
#elif !PPSSPP_PLATFORM(IOS)
	GL_SRC1_COLOR_EXT,
	GL_ONE_MINUS_SRC1_COLOR_EXT,
	GL_SRC1_ALPHA_EXT,
	GL_ONE_MINUS_SRC1_ALPHA_EXT,
#else
	GL_INVALID_ENUM,
	GL_INVALID_ENUM,
	GL_INVALID_ENUM,
	GL_INVALID_ENUM,
#endif
};

static const unsigned short texWrapToGL[] = {
	GL_REPEAT,
	GL_MIRRORED_REPEAT,
	GL_CLAMP_TO_EDGE,
#if !defined(USING_GLES2)
	GL_CLAMP_TO_BORDER,
#else
	GL_CLAMP_TO_EDGE,
#endif
};

static const unsigned short texFilterToGL[] = {
	GL_NEAREST,
	GL_LINEAR,
};

static const unsigned short texMipFilterToGL[2][2] = {
	// Min nearest:
	{ GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST_MIPMAP_LINEAR },
	// Min linear:
	{ GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_LINEAR },
};

#ifndef USING_GLES2
static const unsigned short logicOpToGL[] = {
	GL_CLEAR,
	GL_SET,
	GL_COPY,
	GL_COPY_INVERTED,
	GL_NOOP,
	GL_INVERT,
	GL_AND,
	GL_NAND,
	GL_OR,
	GL_NOR,
	GL_XOR,
	GL_EQUIV,
	GL_AND_REVERSE,
	GL_AND_INVERTED,
	GL_OR_REVERSE,
	GL_OR_INVERTED,
};
#endif

static const GLuint stencilOpToGL[8] = {
	GL_KEEP,
	GL_ZERO,
	GL_REPLACE,
	GL_INCR,
	GL_DECR,
	GL_INVERT,
	GL_INCR_WRAP,
	GL_DECR_WRAP,
};

static const unsigned short primToGL[] = {
	GL_POINTS,
	GL_LINES,
	GL_LINE_STRIP,
	GL_TRIANGLES,
	GL_TRIANGLE_STRIP,
	GL_TRIANGLE_FAN,
};

struct OpenGLBlendState {
	bool enabled;
	GLuint eqCol, eqAlpha;
	GLuint srcCol, srcAlpha, dstCol, dstAlpha;
	int colorMask;
	// uint32_t fixedColor;

	void Apply(GLRenderManager *render) {
		render->SetBlendAndMask(colorMask, enabled, srcCol, dstCol, srcAlpha, dstAlpha, eqCol, eqAlpha);
	}
};

struct OpenGLSamplerState : DrawClass<OpenGLSamplerState, DrawSampler> {
	GLint wrapU;
	GLint wrapV;
	GLint wrapW;
	GLint magFilt;
	GLint minFilt;
	GLint mipMinFilt;
};

struct OpenGLDepthStencilState {
	bool depthTestEnabled;
	bool depthWriteEnabled;
	GLuint depthComp;
	// TODO: Two-sided. Although in practice, do we care?
	bool stencilEnabled;
	GLuint stencilFail;
	GLuint stencilZFail;
	GLuint stencilPass;
	GLuint stencilCompareOp;

	void Apply(GLRenderManager *render, uint8_t stencilRef, uint8_t stencilWriteMask, uint8_t stencilCompareMask) {
		render->SetDepth(depthTestEnabled, depthWriteEnabled, depthComp);
		render->SetStencil(
			stencilEnabled, stencilCompareOp, stencilRef, stencilCompareMask,
			stencilWriteMask, stencilFail, stencilZFail, stencilPass);
	}
};

GLuint ShaderStageToOpenGL(ShaderStage stage) {
	switch (stage) {
	case SHADER_STAGE_VERTEX: return GL_VERTEX_SHADER;
#ifndef USING_GLES2
	case SHADER_STAGE_COMPUTE: return GL_COMPUTE_SHADER;
#endif
	case SHADER_STAGE_FRAGMENT:
	default:
		return GL_FRAGMENT_SHADER;
	}
}

struct OpenGLShaderModule : DrawClass<OpenGLShaderModule, DrawShader> {
	OpenGLShaderModule(GLRenderManager *render, ShaderStage stageIn, const std::string &tag) : render_(render), tag_(tag) {
		stage = stageIn;
		glstage_ = ShaderStageToOpenGL(stage);
	}

	~OpenGLShaderModule() {
		if (shader_)
			render_->DeleteShader(shader_);
	}

	bool Compile(GLRenderManager *render, ShaderLanguage language, const uint8_t *data, size_t dataSize);
	GLRShader *GetShader() const {
		return shader_;
	}



private:
	GLRenderManager *render_;
	ShaderLanguage language_ = GLSL_1xx;
	GLRShader *shader_ = nullptr;
	GLuint glstage_ = 0;
	std::string source_;  // So we can recompile in case of context loss.
	std::string tag_;
};

bool OpenGLShaderModule::Compile(GLRenderManager *render, ShaderLanguage language, const uint8_t *data, size_t dataSize) {
	source_ = std::string((const char *)data, dataSize);
	// Add the prelude on automatically.
	if (glstage_ == GL_FRAGMENT_SHADER || glstage_ == GL_VERTEX_SHADER) {
		if (source_.find("#version") == std::string::npos) {
			char prelude[128];
			gl_glsl_prelude(prelude, sizeof(prelude), glstage_ == GL_FRAGMENT_SHADER);
			source_.insert(0, prelude);
		}
	} else {
		// Unsupported shader type
		return false;
	}

	shader_ = render->CreateShader(glstage_, source_, tag_);
	return true;
}

struct PipelineLocData : GLRProgramLocData {
	GLint samplerLocs_[MAX_TEXTURE_SLOTS]{};
	std::vector<GLint> dynamicUniformLocs_;
};

struct OpenGLInputLayout {
	void Compile(GLRenderManager *render, const InputLayoutDesc &desc);

	GLRInputLayout *inputLayout_ = nullptr;
	int stride = 0;
};

struct OpenGLPipeline : DrawClass<OpenGLPipeline, DrawPipeline> {
	OpenGLPipeline(GLRenderManager *render) : render_(render) {}
	~OpenGLPipeline() {
		draw_drop(vs);
		draw_drop(fs);
		if (inputLayout.inputLayout_)
			render_->DeleteInputLayout(inputLayout.inputLayout_);
		if (program_) {
			render_->DeleteProgram(program_);
		}
		// DO NOT delete locs_ here, it's deleted by the render manager.
	}

	bool LinkShaders();

	GLuint prim = 0;
	OpenGLShaderModule *vs = nullptr;
	OpenGLShaderModule *fs = nullptr;
	OpenGLInputLayout inputLayout;
	OpenGLDepthStencilState depthStencil;
	OpenGLBlendState blend;

	// Not owned!
	PipelineLocData *locs_ = nullptr;

	// TODO: Optimize by getting the locations first and putting in a custom struct
	UniformBufferDesc dynamicUniforms{};
	GLRProgram *program_ = nullptr;

	// Allow using other sampler names than sampler0, sampler1 etc in shaders.
	// If not set, will default to those, though.
	const SamplerDef *samplers_ = nullptr;
	int numSamplers_ = 0;

private:
	GLRenderManager *render_;
};

class OpenGLFramebuffer;
class OpenGLTexture;

class OpenGLContext : public DrawContext {
public:
	OpenGLContext();
	~OpenGLContext();

	uint32_t GetDataFormatSupport(DataFormat fmt) const;

	DrawSampler *CreateSamplerState(const SamplerStateDesc &desc);
	DrawPipeline *CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag);
	DrawShader *CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t dataSize, const char *tag);

	DrawTexture *CreateTexture(const TextureDesc &desc);
	DrawFramebuffer *CreateFramebuffer(const FramebufferDesc &desc);

	void BeginFrame();
	void EndFrame();
	void Present();



	void UpdateTextureLevels(DrawTexture *texture, const uint8_t *const *data, TextureCallback initDataCallback, void *user, int numLevels);

	void CopyFramebufferImage(DrawFramebuffer *src, int x, int y, DrawFramebuffer *dst, int dstX, int dstY, int width, int height, int aspects, const char *tag);
	bool BlitFramebuffer(DrawFramebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dst, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag);
	bool CopyFramebufferToMemory(DrawFramebuffer *src, int channelBits, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag);

	// These functions should be self explanatory.
	void BindFramebufferAsRenderTarget(DrawFramebuffer *fbo, const RenderPassInfo &rp, const char *tag);
	void BindFramebufferAsTexture(DrawFramebuffer *fbo, int binding, int channelBit, int layer);

	void GetFramebufferDimensions(DrawFramebuffer *fbo, int *w, int *h);

	void BindSamplerState(int slot, DrawSampler *sampler) {
		boundSamplers_[slot] = static_cast<OpenGLSamplerState *>(sampler);
	}

	void SetScissorRect(int left, int top, int width, int height) {
		renderManager_.SetScissor({ left, top, width, height });
	}

	void SetViewport(const DrawViewport &viewport) {
		// Same structure, different name.
		renderManager_.SetViewport((GLRViewport &)viewport);
	}



	void SetStencilParams(uint8_t refValue, uint8_t writeMask, uint8_t compareMask) {
		stencilRef_ = refValue;
		stencilWriteMask_ = writeMask;
		stencilCompareMask_ = compareMask;
		// Do we need to update on the fly here?
		renderManager_.SetStencil(
			curPipeline_->depthStencil.stencilEnabled,
			curPipeline_->depthStencil.stencilCompareOp,
			refValue,
			compareMask,
			writeMask,
			curPipeline_->depthStencil.stencilFail,
			curPipeline_->depthStencil.stencilZFail,
			curPipeline_->depthStencil.stencilPass);
	}

	void BindTexture(int slot, DrawTexture *texture, bool array);
	void BindNativeTexture(int sampler, void *nativeTexture);

	void BindPipeline(DrawPipeline *pipeline);



	void UpdateDynamicUniformBuffer(const void *ub, size_t size);

	// TODO: Add more sophisticated draws.
	void DrawUP(const void *vdata, int vertexCount);

	void Clear(int mask, uint32_t colorval, float depthVal, int stencilVal);

	uint64_t GetNativeObject(DrawNative obj, void *srcObject);

	void HandleEvent(DrawEvent ev, int width, int height, void *param1, void *param2) {
		if (ev == DRAW_EVENT_RESIZED)
			renderManager_.Resize(width, height);
	}

	void Invalidate();

	void SetInvalidationCallback(InvalidationCallback callback, void *user) {
		renderManager_.SetInvalidationCallback(callback, user);
	}

private:
	void ApplySamplers();

	GLRenderManager renderManager_;


	// Bound state
	AutoRef<OpenGLSamplerState> boundSamplers_[MAX_TEXTURE_SLOTS];
	// Point to GLRTexture directly because they can point to the textures
	// in framebuffers too (which also can be bound).
	const GLRTexture *boundTextures_[MAX_TEXTURE_SLOTS]{};

	AutoRef<OpenGLPipeline> curPipeline_;
	AutoRef<DrawFramebuffer> curRenderTarget_;

	uint8_t stencilRef_ = 0;
	uint8_t stencilWriteMask_ = 0;
	uint8_t stencilCompareMask_ = 0;

	// Frames in flight is not such a strict concept as with Vulkan until we start using glBufferStorage and fences.
	// But might as well have the structure ready, and can't hurt to rotate buffers.
	struct FrameData {
		GLPushBuffer *push;
	};
	FrameData frameData_[GLRenderManager::MAX_INFLIGHT_FRAMES]{};

};

static draw_ops_t gl_ops;

OpenGLContext::OpenGLContext() : DrawContext(), renderManager_() {
	DrawContextOps<OpenGLContext>::Fill(&gl_ops);
	ops = &gl_ops;
	if (gl_extensions.IsGLES) {
		if (gl_extensions.OES_packed_depth_stencil || gl_extensions.OES_depth24) {
			caps.preferredDepthBufferFormat = DATA_FORMAT_D24_S8;
		} else {
			caps.preferredDepthBufferFormat = DATA_FORMAT_D16;
		}
		if (gl_extensions.GLES3) {
			// 30 is an ok value for the max since it's 2^31-1, which is the max value for a signed int. NVIDIA also reports this.
			caps.samplerLodControl = true;
		}
		caps.texture3DSupported = gl_extensions.GLES3 || gl_extensions.OES_texture_3D;
		caps.textureDepthSupported = gl_extensions.GLES3 || gl_extensions.OES_depth_texture;
	} else {
		caps.fragmentShaderFullPrecisionFloat = true;
		caps.preferredDepthBufferFormat = DATA_FORMAT_D24_S8;
		caps.texture3DSupported = true;
		caps.textureDepthSupported = true;
		caps.samplerLodControl = true;
	}

	if (gl_extensions.precision[1][2] >= 23 && !(gl_extensions.bugs & BUG_PVR_SHADER_PRECISION_TERRIBLE)) {
		caps.fragmentShaderFullPrecisionFloat = true;
	}

	caps.maxTextureSize = gl_extensions.maxTextureSize;
	caps.dualSourceBlend = gl_extensions.ARB_blend_func_extended || gl_extensions.EXT_blend_func_extended;
	caps.anisoSupported = gl_extensions.EXT_texture_filter_anisotropic;
	caps.framebufferCopySupported = gl_extensions.OES_copy_image || gl_extensions.NV_copy_image || gl_extensions.EXT_copy_image || gl_extensions.ARB_copy_image;
	caps.framebufferBlitSupported = gl_extensions.NV_framebuffer_blit || gl_extensions.ARB_framebuffer_object || gl_extensions.GLES3;
	caps.framebufferDepthBlitSupported = caps.framebufferBlitSupported;
	caps.framebufferStencilBlitSupported = caps.framebufferBlitSupported;
	caps.depthClampSupported = gl_extensions.ARB_depth_clamp || gl_extensions.EXT_depth_clamp;
	caps.blendMinMaxSupported = gl_extensions.EXT_blend_minmax;
	caps.multiSampleLevelsMask = 1;  // More could be supported with some work.

	caps.maxClipDistances = gl_extensions.maxClipDistances;
	caps.maxCullDistances = gl_extensions.maxCullDistances;

	if (gl_extensions.IsGLES) {
		caps.fragmentShaderDepthWriteSupported = gl_extensions.GLES3;
		// There's also GL_EXT_frag_depth but it's rare along with 2.0. Most chips that support it are simply 3.0 chips.
	} else {
		caps.fragmentShaderDepthWriteSupported = true;
	}
	caps.fragmentShaderStencilWriteSupported = gl_extensions.ARB_shader_stencil_export;

	// GLES has no support for logic framebuffer operations. There doesn't even seem to exist any such extensions.
	caps.logicOpSupported = !gl_extensions.IsGLES;

	// Always the case in GL (which is what we want for PSP flat shade).
	caps.provokingVertexLast = true;

	// Interesting potential hack for emulating GL_DEPTH_CLAMP (use a separate varying, force depth in fragment shader):
	// This will induce a performance penalty on many architectures though so a blanket enable of this
	// is probably not a good idea.
	// https://stackoverflow.com/questions/5960757/how-to-emulate-gl-depth-clamp-nv

	switch (gl_extensions.gpuVendor) {
	case GPU_VENDOR_AMD: caps.vendor = DRAW_VENDOR_AMD; break;
	case GPU_VENDOR_NVIDIA: caps.vendor = DRAW_VENDOR_NVIDIA; break;
	case GPU_VENDOR_ARM: caps.vendor = DRAW_VENDOR_ARM; break;
	case GPU_VENDOR_QUALCOMM: caps.vendor = DRAW_VENDOR_QUALCOMM; break;
	case GPU_VENDOR_BROADCOM: caps.vendor = DRAW_VENDOR_BROADCOM; break;
	case GPU_VENDOR_INTEL: caps.vendor = DRAW_VENDOR_INTEL; break;
	case GPU_VENDOR_IMGTEC: caps.vendor = DRAW_VENDOR_IMGTEC; break;
	case GPU_VENDOR_VIVANTE: caps.vendor = DRAW_VENDOR_VIVANTE; break;
	case GPU_VENDOR_APPLE: caps.vendor = DRAW_VENDOR_APPLE; break;
	case GPU_VENDOR_MESA: caps.vendor = DRAW_VENDOR_MESA; break;
	case GPU_VENDOR_UNKNOWN:
	default:
		caps.vendor = DRAW_VENDOR_UNKNOWN;
		break;
	}

	// Very rough heuristic!

	for (int i = 0; i < GLRenderManager::MAX_INFLIGHT_FRAMES; i++) {
		frameData_[i].push = renderManager_.CreatePushBuffer(i, GL_ARRAY_BUFFER, 64 * 1024, 32, "thin3d_vbuf");
	}

	if (!gl_version_at_least(3, 0)) {
		// Don't use this extension on sub 3.0 OpenGL versions as it does not seem reliable.
		bugs |= GPU_BUG_DUAL_SOURCE_BLENDING_BROKEN;
	}

#if PPSSPP_ARCH(ARMV7)
	if (caps.vendor == DRAW_VENDOR_BROADCOM) {
		bugs |= GPU_BUG_RASPBERRY_SHADER_COMP_HANG;
	}
#endif

	// Try to detect old Tegra chips by checking for sub 3.0 GL versions. Like Vivante and Broadcom,
	// those can't handle NaN values in conditionals.
	if (caps.vendor == DRAW_VENDOR_VIVANTE ||
		caps.vendor == DRAW_VENDOR_BROADCOM ||
		(caps.vendor == DRAW_VENDOR_NVIDIA && !gl_version_at_least(3, 0))) {
		bugs |= GPU_BUG_BROKEN_NAN_IN_CONDITIONAL;
	}

	// TODO: Make this check more lenient. Disabled for all right now
	// because it murders performance on Mali.
	if (caps.vendor != DRAW_VENDOR_NVIDIA) {
		bugs |= GPU_BUG_ANY_MAP_BUFFER_RANGE_SLOW;
	}

	if (caps.vendor == DRAW_VENDOR_IMGTEC) {
		// See https://github.com/hrydgard/ppsspp/commit/8974cd675e538f4445955e3eac572a9347d84232
		// TODO: Should this workaround be removed for newer devices/drivers?
		bugs |= GPU_BUG_PVR_GENMIPMAP_HEIGHT_GREATER;
	}

	if (caps.vendor == DRAW_VENDOR_QUALCOMM) {
#if PPSSPP_PLATFORM(ANDROID)
		// The bug seems to affect Adreno 3xx and 5xx, and appeared in Android 8.0 Oreo, so API 26.
		// See https://github.com/hrydgard/ppsspp/issues/16015#issuecomment-1328316080.
		if (gl_extensions.modelNumber < 600 && system_android_version() >= 26)
			bugs |= GPU_BUG_ADRENO_RESOURCE_DEADLOCK;
#endif
	}

#if PPSSPP_PLATFORM(IOS)
	// For some reason, this bug does not appear on M1.
	if (caps.vendor == DRAW_VENDOR_APPLE) {
		bugs |= GPU_BUG_BROKEN_FLAT_IN_SHADER;
	}
#endif

	shader_language_init(&shaderLanguageDesc, GLSL_1xx);

	shaderLanguageDesc.glslVersionNumber = gl_glsl_version();

	snprintf(shaderLanguageDesc.driverInfo, sizeof(shaderLanguageDesc.driverInfo),
		"%s - GLSL %d", gl_extensions.model, gl_glsl_version());
	// Detect shader language features.
	if (gl_extensions.IsGLES) {
		shaderLanguageDesc.gles = true;
		if (gl_extensions.GLES3) {
			shaderLanguageDesc.shaderLanguage = ShaderLanguage::GLSL_3xx;
			shaderLanguageDesc.fragColor0 = "fragColor0";
			shaderLanguageDesc.texture = "texture";
			shaderLanguageDesc.texture3D = "texture";
			shaderLanguageDesc.glslES30 = true;
			shaderLanguageDesc.bitwiseOps = true;
			shaderLanguageDesc.texelFetch = "texelFetch";
			shaderLanguageDesc.varying_vs = "out";
			shaderLanguageDesc.varying_fs = "in";
			shaderLanguageDesc.attribute = "in";
		} else {
			shaderLanguageDesc.shaderLanguage = ShaderLanguage::GLSL_1xx;
			if (gl_extensions.EXT_gpu_shader4) {
				shaderLanguageDesc.bitwiseOps = true;
				shaderLanguageDesc.texelFetch = "texelFetch2D";
			}
			if (gl_extensions.EXT_blend_func_extended) {
				// Oldy moldy GLES, so use the fixed output name.
				shaderLanguageDesc.fragColor1 = "gl_SecondaryFragColorEXT";
			}
		}
	} else {
		// I don't know why we were checking for IsCoreContext here before.
		if (gl_version_at_least(3, 3)) {
			shaderLanguageDesc.shaderLanguage = ShaderLanguage::GLSL_3xx;
			shaderLanguageDesc.fragColor0 = "fragColor0";
			shaderLanguageDesc.texture = "texture";
			shaderLanguageDesc.texture3D = "texture";
			shaderLanguageDesc.glslES30 = true;
			shaderLanguageDesc.bitwiseOps = true;
			shaderLanguageDesc.texelFetch = "texelFetch";
			shaderLanguageDesc.varying_vs = "out";
			shaderLanguageDesc.varying_fs = "in";
			shaderLanguageDesc.attribute = "in";
		} else if (gl_version_at_least(3, 0)) {
			shaderLanguageDesc.shaderLanguage = ShaderLanguage::GLSL_1xx;
			shaderLanguageDesc.fragColor0 = "fragColor0";
			shaderLanguageDesc.texture = "texture";
			shaderLanguageDesc.texture3D = "texture";
			shaderLanguageDesc.bitwiseOps = true;
			shaderLanguageDesc.texelFetch = "texelFetch";
			shaderLanguageDesc.varying_vs = "out";
			shaderLanguageDesc.varying_fs = "in";
			shaderLanguageDesc.attribute = "in";
		} else {
			// This too...
			shaderLanguageDesc.shaderLanguage = ShaderLanguage::GLSL_1xx;
			if (gl_extensions.EXT_gpu_shader4) {
				// Older macOS devices seem to have problems defining uint uniforms.
				// Let's just assume OpenGL 3.0+ is required.
				shaderLanguageDesc.bitwiseOps = gl_version_at_least(3, 0);
				shaderLanguageDesc.texelFetch = "texelFetch2D";
			}
		}
	}

	// NOTE: We only support framebuffer fetch on ES3 due to past issues..
	if (gl_extensions.IsGLES && gl_extensions.GLES3) {
		caps.framebufferFetchSupported = (gl_extensions.EXT_shader_framebuffer_fetch || gl_extensions.ARM_shader_framebuffer_fetch);

		if (gl_extensions.EXT_shader_framebuffer_fetch) {
			shaderLanguageDesc.framebufferFetchExtension = "#extension GL_EXT_shader_framebuffer_fetch : require";
			shaderLanguageDesc.lastFragData = "fragColor0";
		} else if (gl_extensions.ARM_shader_framebuffer_fetch) {
			shaderLanguageDesc.framebufferFetchExtension = "#extension GL_ARM_shader_framebuffer_fetch : require";
			shaderLanguageDesc.lastFragData = "gl_LastFragColorARM";
		}
	}

	renderManager_.SetDeviceCaps(caps);
}

OpenGLContext::~OpenGLContext() {
	draw_destroy_presets(this);

	for (int i = 0; i < GLRenderManager::MAX_INFLIGHT_FRAMES; i++) {
		renderManager_.DeletePushBuffer(frameData_[i].push);
	}
}

void OpenGLContext::BeginFrame() {
	renderManager_.BeginFrame();
	FrameData &frameData = frameData_[renderManager_.GetCurFrame()];
	frameData.push->Begin();
}

void OpenGLContext::EndFrame() {
	FrameData &frameData = frameData_[renderManager_.GetCurFrame()];
	frameData.push->End();  // upload the data!
	renderManager_.Finish();
	Invalidate();
}

void OpenGLContext::Present() {
	renderManager_.Present();
	frameCount++;
}

void OpenGLContext::Invalidate() {
	// Unbind stuff.
	for (auto &texture : boundTextures_) {
		texture = nullptr;
	}
	for (auto &sampler : boundSamplers_) {
		sampler = nullptr;
	}
	curPipeline_ = nullptr;
}

static GLuint TypeToTarget(DrawTextureType type) {
	switch (type) {
#ifndef USING_GLES2
	case DRAW_TEX_LINEAR1D: return GL_TEXTURE_1D;
#endif
	case DRAW_TEX_LINEAR2D: return GL_TEXTURE_2D;
	case DRAW_TEX_LINEAR3D: return GL_TEXTURE_3D;
	case DRAW_TEX_CUBE: return GL_TEXTURE_CUBE_MAP;
#ifndef USING_GLES2
	case DRAW_TEX_ARRAY1D: return GL_TEXTURE_1D_ARRAY;
#endif
	case DRAW_TEX_ARRAY2D: return GL_TEXTURE_2D_ARRAY;
	default:
		ERROR_LOG(Log::G3D,  "Bad texture type %d", (int)type);
		return GL_NONE;
	}
}

struct OpenGLTexture : DrawClass<OpenGLTexture, DrawTexture> {
	OpenGLTexture(GLRenderManager *render, const TextureDesc &desc);
	~OpenGLTexture();

	DrawTextureType GetType() const { return type_; }
	void Bind(int stage) {
		render_->BindTexture(stage, tex_);
	}
	GLRTexture *GetTex() const {
		return tex_;
	}

	void UpdateTextureLevels(GLRenderManager *render, const uint8_t *const *data, int numLevels, TextureCallback initDataCallback, void *user);

private:
	void SetImageData(int x, int y, int z, int width, int height, int depth, int level, int stride, const uint8_t *data, TextureCallback initDataCallback, void *user);

	GLRenderManager *render_;
	GLRTexture *tex_;

	DrawTextureType type_;
	int mipLevels_;
	bool generateMips_;  // Generate mips requested
	bool generatedMips_;  // Has generated mips
};

OpenGLTexture::OpenGLTexture(GLRenderManager *render, const TextureDesc &desc) : render_(render) {
	_dbg_assert_(desc.format != DATA_FORMAT_UNDEFINED);
	_dbg_assert_msg_(desc.width > 0 && desc.height > 0 && desc.depth > 0, "w: %d h: %d d: %d fmt: %d", desc.width, desc.height, desc.depth, (int)desc.format);
	_dbg_assert_(desc.width > 0 && desc.height > 0 && desc.depth > 0);
	_dbg_assert_(desc.type != DRAW_TEX_UNKNOWN);

	generatedMips_ = false;
	generateMips_ = desc.generateMips;
	width = desc.width;
	height = desc.height;
	depth = desc.depth;
	format = desc.format;
	type_ = desc.type;

	GLenum target = TypeToTarget(desc.type);
	tex_ = render->CreateTexture(target, desc.width, desc.height, 1, desc.mipLevels);

	mipLevels_ = desc.mipLevels;
	if (!desc.numInitData)
		return;

	UpdateTextureLevels(render, desc.initData, desc.numInitData, desc.initDataCallback, desc.initDataUser);
}

void OpenGLTexture::UpdateTextureLevels(GLRenderManager *render, const uint8_t * const *data, int numLevels, TextureCallback initDataCallback, void *user) {
	int level = 0;
	int width = this->width;
	int height = this->height;
	int depth = this->depth;
	for (int i = 0; i < numLevels; i++) {
		SetImageData(0, 0, 0, width, height, depth, level, 0, data[i], initDataCallback, user);
		width = (width + 1) / 2;
		height = (height + 1) / 2;
		depth = (depth + 1) / 2;
		level++;
	}
	mipLevels_ = generateMips_ ? mipLevels_ : level;

	bool genMips = false;
	if (numLevels < mipLevels_ && generateMips_) {
		// Assumes the texture is bound for editing
		genMips = true;
		generatedMips_ = true;
	}
	render->FinalizeTexture(tex_, mipLevels_, genMips);
}

OpenGLTexture::~OpenGLTexture() {
	if (tex_) {
		render_->DeleteTexture(tex_);
		tex_ = nullptr;
		generatedMips_ = false;
	}
}

struct OpenGLFramebuffer : DrawClass<OpenGLFramebuffer, DrawFramebuffer> {
	OpenGLFramebuffer(GLRenderManager *render, GLRFramebuffer *framebuffer) : render_(render), framebuffer_(framebuffer) {
		width = framebuffer->width;
		height = framebuffer->height;
	}
	~OpenGLFramebuffer() {
		render_->DeleteFramebuffer(framebuffer_);
	}

	GLRenderManager *render_;
	GLRFramebuffer *framebuffer_ = nullptr;
};

void OpenGLTexture::SetImageData(int x, int y, int z, int width, int height, int depth, int level, int stride, const uint8_t *data, TextureCallback initDataCallback, void *user) {
	if ((width != this->width || height != this->height || depth != this->depth) && level == 0) {
		// When switching to texStorage we need to handle this correctly.
		this->width = width;
		this->height = height;
		this->depth = depth;
	}

	if (!stride)
		stride = width;

	size_t alignment = DataFormatSizeInBytes(format);
	// Make a copy of data with stride eliminated.
	const size_t texBytes = (size_t)width * height * depth * alignment;
	GLRAllocType allocType = GLRAllocType::FRAME;
	uint8_t *texData = render_->AllocUploadData(texBytes);
	if (!texData) {
		texData = new uint8_t[texBytes];
		allocType = GLRAllocType::NEW;
	}

	bool texDataPopulated = false;
	if (initDataCallback) {
		texDataPopulated = initDataCallback(user, texData, data, width, height, depth, width * (int)alignment, height * width * (int)alignment);
	}
	if (texDataPopulated) {
		if (format == DATA_FORMAT_A1R5G5B5_UNORM_PACK16) {
			format = DATA_FORMAT_R5G5B5A1_UNORM_PACK16;
			ConvertBGRA5551ToABGR1555((u16 *)texData, (const u16 *)texData, width * height * depth);
		}
	} else {
		// Emulate support for DATA_FORMAT_A1R5G5B5_UNORM_PACK16.
		if (format == DATA_FORMAT_A1R5G5B5_UNORM_PACK16) {
			format = DATA_FORMAT_R5G5B5A1_UNORM_PACK16;
			for (int y = 0; y < height; y++) {
				ConvertBGRA5551ToABGR1555((u16 *)(texData + y * width * alignment), (const u16 *)(data + y * stride * alignment), width);
			}
		} else {
			for (int y = 0; y < height; y++) {
				memcpy(texData + y * width * alignment, data + y * stride * alignment, width * alignment);
			}
		}
	}

	render_->TextureImage(tex_, level, width, height, depth, format, texData, allocType);
}

#ifdef DEBUG_READ_PIXELS
// TODO: Make more generic.
static void LogReadPixelsError(GLenum error) {
	switch (error) {
	case GL_NO_ERROR:
		break;
	case GL_INVALID_ENUM:
		ERROR_LOG(Log::G3D, "glReadPixels: GL_INVALID_ENUM");
		break;
	case GL_INVALID_VALUE:
		ERROR_LOG(Log::G3D, "glReadPixels: GL_INVALID_VALUE");
		break;
	case GL_INVALID_OPERATION:
		ERROR_LOG(Log::G3D, "glReadPixels: GL_INVALID_OPERATION");
		break;
	case GL_INVALID_FRAMEBUFFER_OPERATION:
		ERROR_LOG(Log::G3D, "glReadPixels: GL_INVALID_FRAMEBUFFER_OPERATION");
		break;
	case GL_OUT_OF_MEMORY:
		ERROR_LOG(Log::G3D, "glReadPixels: GL_OUT_OF_MEMORY");
		break;
#ifndef USING_GLES2
	case GL_STACK_UNDERFLOW:
		ERROR_LOG(Log::G3D, "glReadPixels: GL_STACK_UNDERFLOW");
		break;
	case GL_STACK_OVERFLOW:
		ERROR_LOG(Log::G3D, "glReadPixels: GL_STACK_OVERFLOW");
		break;
#endif
	default:
		ERROR_LOG(Log::G3D, "glReadPixels: %08x", error);
		break;
	}
}
#endif

bool OpenGLContext::CopyFramebufferToMemory(DrawFramebuffer *src, int channelBits, int x, int y, int w, int h, DataFormat dataFormat, void *pixels, int pixelStride, DrawReadback mode, const char *tag) {
	if (gl_extensions.IsGLES && (channelBits & DRAW_ASPECT_COLOR) == 0) {
		// Can't readback depth or stencil on GLES.
		return false;
	}
	OpenGLFramebuffer *fb = (OpenGLFramebuffer *)src;
	GLuint aspect = 0;
	if (channelBits & DRAW_ASPECT_COLOR)
		aspect |= GL_COLOR_BUFFER_BIT;
	if (channelBits & DRAW_ASPECT_DEPTH)
		aspect |= GL_DEPTH_BUFFER_BIT;
	if (channelBits & DRAW_ASPECT_STENCIL)
		aspect |= GL_STENCIL_BUFFER_BIT;
	return renderManager_.CopyFramebufferToMemory(fb ? fb->framebuffer_ : nullptr, aspect, x, y, w, h, dataFormat, (uint8_t *)pixels, pixelStride, mode, tag);
}

DrawTexture *OpenGLContext::CreateTexture(const TextureDesc &desc) {
	return new OpenGLTexture(&renderManager_, desc);
}

void OpenGLContext::UpdateTextureLevels(DrawTexture *texture, const uint8_t *const *data, TextureCallback initDataCallback, void *user, int numLevels) {
	OpenGLTexture *tex = (OpenGLTexture *)texture;
	tex->UpdateTextureLevels(&renderManager_, data, numLevels, initDataCallback, user);
}

static void MakeDepthStencilState(OpenGLDepthStencilState *ds, const DepthStencilStateDesc &desc) {
	ds->depthTestEnabled = desc.depthTestEnabled;
	ds->depthWriteEnabled = desc.depthWriteEnabled;
	ds->depthComp = compToGL[(int)desc.depthCompare];
	ds->stencilEnabled = desc.stencilEnabled;
	ds->stencilCompareOp = compToGL[(int)desc.stencil.compareOp];
	ds->stencilPass = stencilOpToGL[(int)desc.stencil.passOp];
	ds->stencilFail = stencilOpToGL[(int)desc.stencil.failOp];
	ds->stencilZFail = stencilOpToGL[(int)desc.stencil.depthFailOp];
}

static void MakeBlendState(OpenGLBlendState *bs, const BlendStateDesc &desc) {
	bs->enabled = desc.enabled;
	bs->eqCol = blendEqToGL[(int)desc.eqCol];
	bs->srcCol = blendFactorToGL[(int)desc.srcCol];
	bs->dstCol = blendFactorToGL[(int)desc.dstCol];
	bs->eqAlpha = blendEqToGL[(int)desc.eqAlpha];
	bs->srcAlpha = blendFactorToGL[(int)desc.srcAlpha];
	bs->dstAlpha = blendFactorToGL[(int)desc.dstAlpha];
	bs->colorMask = desc.colorMask;
}

DrawSampler *OpenGLContext::CreateSamplerState(const SamplerStateDesc &desc) {
	OpenGLSamplerState *samps = new OpenGLSamplerState();
	samps->wrapU = texWrapToGL[(int)desc.wrapU];
	samps->wrapV = texWrapToGL[(int)desc.wrapV];
	samps->wrapW = texWrapToGL[(int)desc.wrapW];
	samps->magFilt = texFilterToGL[(int)desc.magFilter];
	samps->minFilt = texFilterToGL[(int)desc.minFilter];
	samps->mipMinFilt = texMipFilterToGL[(int)desc.minFilter][(int)desc.mipFilter];
	return samps;
}

DrawPipeline *OpenGLContext::CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag) {
	if (!desc.vs || !desc.fs) {
		ERROR_LOG(Log::G3D, "Pipeline %s lacks a shader", tag ? tag : "no tag");
		return nullptr;
	}
	if ((uint32_t)desc.prim >= (uint32_t)DRAW_PRIM_COUNT) {
		ERROR_LOG(Log::G3D, "Invalid primitive type");
		return nullptr;
	}
	OpenGLPipeline *pipeline = new OpenGLPipeline(&renderManager_);
	pipeline->vs = static_cast<OpenGLShaderModule *>(desc.vs);
	pipeline->fs = static_cast<OpenGLShaderModule *>(desc.fs);
	pipeline->vs->AddRef();
	pipeline->fs->AddRef();

	if (desc.uniformDesc) {
		pipeline->dynamicUniforms = *desc.uniformDesc;
	}

	pipeline->samplers_ = desc.samplers;
	pipeline->numSamplers_ = desc.numSamplers;
	if (pipeline->LinkShaders()) {
		// Build the rest of the virtual pipeline object.
		pipeline->prim = primToGL[(int)desc.prim];
		MakeDepthStencilState(&pipeline->depthStencil, desc.depthStencil);
		MakeBlendState(&pipeline->blend, desc.blend);
		pipeline->inputLayout.Compile(&renderManager_, *desc.inputLayout);
		return pipeline;
	} else {
		ERROR_LOG(Log::G3D,  "Failed to create pipeline %s - shaders failed to link", tag ? tag : "no tag");
		delete pipeline;
		return nullptr;
	}
}

void OpenGLContext::BindTexture(int slot, DrawTexture *texture, bool) {
	BindNativeTexture(slot, texture ? static_cast<OpenGLTexture *>(texture)->GetTex() : nullptr);
}

void OpenGLContext::BindNativeTexture(int index, void *nativeTexture) {
	GLRTexture *tex = (GLRTexture *)nativeTexture;
	boundTextures_[index] = tex;
	renderManager_.BindTexture(index, tex);
}

void OpenGLContext::ApplySamplers() {
	for (int i = 0; i < MAX_TEXTURE_SLOTS; i++) {
		const OpenGLSamplerState *samp = boundSamplers_[i];
		const GLRTexture *tex = boundTextures_[i];
		if (tex) {
		} else {
			continue;
		}
		GLenum wrapS = samp->wrapU;
		GLenum wrapT = samp->wrapV;
		GLenum magFilt = samp->magFilt;
		GLenum minFilt = tex->numMips > 1 ? samp->mipMinFilt : samp->minFilt;
		renderManager_.SetTextureSampler(i, wrapS, wrapT, magFilt, minFilt, 0.0f);
		renderManager_.SetTextureLod(i, 0.0, (float)(tex->numMips - 1), 0.0);
	}
}

DrawShader *OpenGLContext::CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t dataSize, const char *tag) {
	OpenGLShaderModule *shader = new OpenGLShaderModule(&renderManager_, stage, tag);
	if (shader->Compile(&renderManager_, language, data, dataSize)) {
		return shader;
	} else {
		shader->Release();
		return nullptr;
	}
}

bool OpenGLPipeline::LinkShaders() {
	if (!vs->GetShader() || !fs->GetShader()) {
		ERROR_LOG(Log::G3D,  "LinkShaders: Bad shader module");
		return false;
	}
	std::vector<GLRShader *> linkShaders{ vs->GetShader(), fs->GetShader() };

	std::vector<GLRProgram::Semantic> semantics;
	semantics.reserve(8);
	// Bind all the common vertex data points. Mismatching ones will be ignored.
	semantics.push_back({ SEM_POSITION, "Position" });
	semantics.push_back({ SEM_COLOR0, "Color0" });
	semantics.push_back({ SEM_COLOR1, "Color1" });
	semantics.push_back({ SEM_TEXCOORD0, "TexCoord0" });
	semantics.push_back({ SEM_NORMAL, "Normal" });
	semantics.push_back({ SEM_TANGENT, "Tangent" });
	semantics.push_back({ SEM_BINORMAL, "Binormal" });
	// For postshaders.
	semantics.push_back({ SEM_POSITION, "a_position" });
	semantics.push_back({ SEM_TEXCOORD0, "a_texcoord0" });

	locs_ = new PipelineLocData();
	locs_->dynamicUniformLocs_.resize(dynamicUniforms.numUniforms);

	std::vector<GLRProgram::UniformLocQuery> queries;
	int samplersToCheck;
	if (numSamplers_) {
		int size = std::min(numSamplers_, MAX_TEXTURE_SLOTS);
		queries.reserve(size);
		for (int i = 0; i < size; i++) {
			queries.push_back({ &locs_->samplerLocs_[i], samplers_[i].name, true });
		}
		samplersToCheck = size;
	} else {
		queries.push_back({ &locs_->samplerLocs_[0], "sampler0" });
		queries.push_back({ &locs_->samplerLocs_[1], "sampler1" });
		queries.push_back({ &locs_->samplerLocs_[2], "sampler2" });
		samplersToCheck = 3;
	}

	queries.reserve(dynamicUniforms.numUniforms);
	for (int i = 0; i < dynamicUniforms.numUniforms; ++i) {
		queries.push_back({ &locs_->dynamicUniformLocs_[i], dynamicUniforms.uniforms[i].name });
	}
	std::vector<GLRProgram::Initializer> initialize;
	for (int i = 0; i < MAX_TEXTURE_SLOTS; ++i) {
		if (i < samplersToCheck) {
			initialize.push_back({ &locs_->samplerLocs_[i], 0, i });
		} else {
			locs_->samplerLocs_[i] = -1;
		}
	}

	GLRProgramFlags flags{};
	program_ = render_->CreateProgram(linkShaders, semantics, queries, initialize, locs_, flags);
	return true;
}

void OpenGLContext::BindPipeline(DrawPipeline *pipeline) {
	curPipeline_ = (OpenGLPipeline *)pipeline;
	if (!curPipeline_) {
		return;
	}
	curPipeline_->blend.Apply(&renderManager_);
	curPipeline_->depthStencil.Apply(&renderManager_, stencilRef_, stencilWriteMask_, stencilCompareMask_);
	renderManager_.SetRaster(GL_FALSE, GL_CCW, GL_BACK, GL_FALSE, GL_FALSE);
	renderManager_.BindProgram(curPipeline_->program_);
}

void OpenGLContext::UpdateDynamicUniformBuffer(const void *ub, size_t size) {
	const auto &dynamicUniforms = curPipeline_->dynamicUniforms;
	if (dynamicUniforms.uniformBufferSize != size) {
		ERROR_LOG(Log::G3D, "UpdateDynamicUniformBuffer: %d bytes given, the pipeline takes %d", (int)size, (int)dynamicUniforms.uniformBufferSize);
		return;
	}

	for (int i = 0; i < dynamicUniforms.numUniforms; ++i) {
		const auto &uniform = dynamicUniforms.uniforms[i];
		const GLint &loc = curPipeline_->locs_->dynamicUniformLocs_[i];
		const float *data = (const float *)((uint8_t *)ub + uniform.offset);
		switch (uniform.type) {
		case UNIFORM_FLOAT1:
		case UNIFORM_FLOAT2:
		case UNIFORM_FLOAT3:
		case UNIFORM_FLOAT4:
			renderManager_.SetUniformF(&loc, 1 + (int)uniform.type - (int)UNIFORM_FLOAT1, data);
			break;
		case UNIFORM_MATRIX4X4:
			renderManager_.SetUniformM4x4(&loc, data);
			break;
		}
	}
}

void OpenGLContext::DrawUP(const void *vdata, int vertexCount) {
	int stride = curPipeline_->inputLayout.stride;
	uint32_t dataSize = stride * vertexCount;

	FrameData &frameData = frameData_[renderManager_.GetCurFrame()];

	GLRBuffer *buf;
	uint32_t offset;
	uint8_t *dest = frameData.push->Allocate(dataSize, 4, &buf, &offset);
	memcpy(dest, vdata, dataSize);

	ApplySamplers();
	renderManager_.Draw(curPipeline_->inputLayout.inputLayout_, buf, offset, curPipeline_->prim, 0, vertexCount);
}

void OpenGLContext::Clear(int aspects, uint32_t colorval, float depthVal, int stencilVal) {
	float col[4];
	Uint8x4ToFloat4(col, colorval);
	GLuint glMask = 0;
	if (aspects & DRAW_ASPECT_COLOR) {
		glMask |= GL_COLOR_BUFFER_BIT;
	}
	if (aspects & DRAW_ASPECT_DEPTH) {
		glMask |= GL_DEPTH_BUFFER_BIT;
	}
	if (aspects & DRAW_ASPECT_STENCIL) {
		glMask |= GL_STENCIL_BUFFER_BIT;
	}
	renderManager_.Clear(colorval, depthVal, stencilVal, glMask, 0xF, 0, 0, targetWidth, targetHeight);
}

DrawContext *T3DCreateGLContext() {
	return new OpenGLContext();
}

void OpenGLInputLayout::Compile(GLRenderManager *render, const InputLayoutDesc &desc) {
	// TODO: This is only accurate if there's only one stream. But whatever, for now we
	// never use multiple streams anyway.
	stride = desc.stride;

	std::vector<GLRInputLayout::Entry> entries;
	for (int i = 0; i < desc.numAttributes; i++) {
		const AttributeDesc &attr = desc.attributes[i];
		GLRInputLayout::Entry entry;
		entry.location = attr.location;
		entry.offset = attr.offset;
		switch (attr.format) {
		case DATA_FORMAT_R32G32_FLOAT:
			entry.count = 2;
			entry.type = GL_FLOAT;
			entry.normalized = GL_FALSE;
			break;
		case DATA_FORMAT_R32G32B32_FLOAT:
			entry.count = 3;
			entry.type = GL_FLOAT;
			entry.normalized = GL_FALSE;
			break;
		case DATA_FORMAT_R32G32B32A32_FLOAT:
			entry.count = 4;
			entry.type = GL_FLOAT;
			entry.normalized = GL_FALSE;
			break;
		case DATA_FORMAT_R8G8B8A8_UNORM:
			entry.count = 4;
			entry.type = GL_UNSIGNED_BYTE;
			entry.normalized = GL_TRUE;
			break;
		case DATA_FORMAT_UNDEFINED:
		default:
			ERROR_LOG(Log::G3D,  "Thin3DGLVertexFormat: Invalid or unknown component type applied.");
			break;
		}

		entries.push_back(entry);
	}
	if (!entries.empty()) {
		inputLayout_ = render->CreateInputLayout(entries, stride);
	} else {
		inputLayout_ = nullptr;
	}
}

DrawFramebuffer *OpenGLContext::CreateFramebuffer(const FramebufferDesc &desc) {
	CheckGLExtensions();

	// TODO: Support multiview later. (It's our only use case for multi layers).
	_dbg_assert_(desc.numLayers == 1);

	GLRFramebuffer *framebuffer = renderManager_.CreateFramebuffer(desc.width, desc.height, desc.z_stencil, desc.tag);
	OpenGLFramebuffer *fbo = new OpenGLFramebuffer(&renderManager_, framebuffer);
	return fbo;
}

void OpenGLContext::BindFramebufferAsRenderTarget(DrawFramebuffer *fbo, const RenderPassInfo &rp, const char *tag) {
	OpenGLFramebuffer *fb = (OpenGLFramebuffer *)fbo;
	GLRRenderPassAction color = (GLRRenderPassAction)rp.color;
	GLRRenderPassAction depth = (GLRRenderPassAction)rp.depth;
	GLRRenderPassAction stencil = (GLRRenderPassAction)rp.stencil;

	renderManager_.BindFramebufferAsRenderTarget(fb ? fb->framebuffer_ : nullptr, color, depth, stencil, rp.clearColor, rp.clearDepth, rp.clearStencil, tag);
	curRenderTarget_ = fb;
}

void OpenGLContext::CopyFramebufferImage(DrawFramebuffer *fbsrc, int srcX, int srcY, DrawFramebuffer *fbdst, int dstX, int dstY, int width, int height, int aspects, const char *tag) {
	OpenGLFramebuffer *src = (OpenGLFramebuffer *)fbsrc;
	OpenGLFramebuffer *dst = (OpenGLFramebuffer *)fbdst;

	int glAspect = 0;
	if (aspects & DRAW_ASPECT_COLOR) {
		glAspect |= GL_COLOR_BUFFER_BIT;
	} else if (aspects & (DRAW_ASPECT_STENCIL | DRAW_ASPECT_DEPTH)) {
		if (aspects & DRAW_ASPECT_DEPTH)
			glAspect |= GL_DEPTH_BUFFER_BIT;
		if (aspects & DRAW_ASPECT_STENCIL)
			glAspect |= GL_STENCIL_BUFFER_BIT;
	}
	renderManager_.CopyFramebuffer(src->framebuffer_, GLRect2D{ srcX, srcY, width, height }, dst->framebuffer_, GLOffset2D{ dstX, dstY }, glAspect, tag);
}

bool OpenGLContext::BlitFramebuffer(DrawFramebuffer *fbsrc, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *fbdst, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter linearFilter, const char *tag) {
	OpenGLFramebuffer *src = (OpenGLFramebuffer *)fbsrc;
	OpenGLFramebuffer *dst = (OpenGLFramebuffer *)fbdst;
	GLuint aspect = 0;
	if (aspects & DRAW_ASPECT_COLOR)
		aspect |= GL_COLOR_BUFFER_BIT;
	if (aspects & DRAW_ASPECT_DEPTH)
		aspect |= GL_DEPTH_BUFFER_BIT;
	if (aspects & DRAW_ASPECT_STENCIL)
		aspect |= GL_STENCIL_BUFFER_BIT;

	renderManager_.BlitFramebuffer(src->framebuffer_, GLRect2D{ srcX1, srcY1, srcX2 - srcX1, srcY2 - srcY1 }, dst->framebuffer_, GLRect2D{ dstX1, dstY1, dstX2 - dstX1, dstY2 - dstY1 }, aspect, linearFilter == FB_BLIT_LINEAR, tag);
	return true;
}

void OpenGLContext::BindFramebufferAsTexture(DrawFramebuffer *fbo, int binding, int aspects, int layer) {
	OpenGLFramebuffer *fb = (OpenGLFramebuffer *)fbo;

	GLuint glAspect = 0;
	if (aspects & DRAW_ASPECT_COLOR) {
		glAspect |= GL_COLOR_BUFFER_BIT;
		boundTextures_[binding] = &fb->framebuffer_->color_texture;
	}
	if (aspects & DRAW_ASPECT_DEPTH) {
		glAspect |= GL_DEPTH_BUFFER_BIT;
		boundTextures_[binding] = &fb->framebuffer_->z_stencil_texture;
	}
	if (aspects & DRAW_ASPECT_STENCIL) {
		glAspect |= GL_STENCIL_BUFFER_BIT;
		boundTextures_[binding] = &fb->framebuffer_->z_stencil_texture;
	}
	renderManager_.BindFramebufferAsTexture(fb->framebuffer_, binding, glAspect);
}

void OpenGLContext::GetFramebufferDimensions(DrawFramebuffer *fbo, int *w, int *h) {
	OpenGLFramebuffer *fb = (OpenGLFramebuffer *)fbo;
	if (fb) {
		*w = fb->width;
		*h = fb->height;
	} else {
		*w = targetWidth;
		*h = targetHeight;
	}
}

uint64_t OpenGLContext::GetNativeObject(DrawNative obj, void *srcObject) {
	switch (obj) {
	case DRAW_NATIVE_RENDER_MANAGER:
		return (uint64_t)(uintptr_t)&renderManager_;
	case DRAW_NATIVE_TEXTURE_VIEW:  // Gets the GLRTexture *
		return (uint64_t)(((OpenGLTexture *)srcObject)->GetTex());
	default:
		return 0;
	}
}

uint32_t OpenGLContext::GetDataFormatSupport(DataFormat fmt) const {
	switch (fmt) {
	case DATA_FORMAT_R4G4B4A4_UNORM_PACK16:
	case DATA_FORMAT_R5G6B5_UNORM_PACK16:
	case DATA_FORMAT_R5G5B5A1_UNORM_PACK16:
		return FMT_RENDERTARGET | FMT_TEXTURE | FMT_AUTOGEN_MIPS;  // native support

	case DATA_FORMAT_R8G8B8A8_UNORM:
		return FMT_RENDERTARGET | FMT_TEXTURE | FMT_INPUTLAYOUT | FMT_AUTOGEN_MIPS;

	case DATA_FORMAT_A1R5G5B5_UNORM_PACK16:
		return FMT_TEXTURE;  // we will emulate this! Very fast to convert from R5G5B5A1_UNORM_PACK16 during upload.

	case DATA_FORMAT_R32_FLOAT:
	case DATA_FORMAT_R32G32_FLOAT:
	case DATA_FORMAT_R32G32B32_FLOAT:
	case DATA_FORMAT_R32G32B32A32_FLOAT:
		return FMT_INPUTLAYOUT;

	case DATA_FORMAT_R8_UNORM:
		return FMT_TEXTURE;
	case DATA_FORMAT_R16_UNORM:
		if (!gl_extensions.IsGLES) {
			return FMT_TEXTURE;
		} else {
			return 0;
		}
		break;

	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
	case DATA_FORMAT_BC2_UNORM_BLOCK:
	case DATA_FORMAT_BC3_UNORM_BLOCK:
		return gl_extensions.supportsBC123 ? FMT_TEXTURE : 0;

	case DATA_FORMAT_BC4_UNORM_BLOCK:
	case DATA_FORMAT_BC5_UNORM_BLOCK:
		return gl_extensions.supportsBC45 ? FMT_TEXTURE : 0;

	case DATA_FORMAT_BC7_UNORM_BLOCK:
		return gl_extensions.supportsBC7 ? FMT_TEXTURE : 0;

	case DATA_FORMAT_ASTC_4x4_UNORM_BLOCK:
		return gl_extensions.supportsASTC ? FMT_TEXTURE : 0;

	case DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
	case DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
	case DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
		return gl_extensions.supportsETC2 ? FMT_TEXTURE : 0;

	default:
		return 0;
	}
}
