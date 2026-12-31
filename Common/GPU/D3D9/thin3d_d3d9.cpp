#include <vector>
#include <cstdio>
#include <cstdint>

#include "ppsspp_config.h"

#ifdef _DEBUG
#define D3D_DEBUG_INFO
#endif

#include <d3d9.h>
#ifdef USE_CRT_DBG
#undef new
#endif

#include "Common/GPU/thin3d_class.h"
#include "Common/GPU/D3D9/D3D9ShaderCode.h"
#include "Common/GPU/D3D9/D3D9StateCache.h"
#include "Common/StringUtils.h"

#include "Common/Log.h"
#include <wrl/client.h>

using namespace Microsoft::WRL;

static constexpr int MAX_BOUND_TEXTURES = 8;

// Could be declared as u8
static const D3DCMPFUNC compareToD3D9[] = {
	D3DCMP_NEVER,
	D3DCMP_LESS,
	D3DCMP_EQUAL,
	D3DCMP_LESSEQUAL,
	D3DCMP_GREATER,
	D3DCMP_NOTEQUAL,
	D3DCMP_GREATEREQUAL,
	D3DCMP_ALWAYS
};

// Could be declared as u8
static const D3DBLENDOP blendEqToD3D9[] = {
	D3DBLENDOP_ADD,
	D3DBLENDOP_SUBTRACT,
	D3DBLENDOP_REVSUBTRACT,
	D3DBLENDOP_MIN,
	D3DBLENDOP_MAX,
};

// Could be declared as u8
static const D3DBLEND blendFactorToD3D9[] = {
	D3DBLEND_ZERO,
	D3DBLEND_ONE,
	D3DBLEND_SRCCOLOR,
	D3DBLEND_INVSRCCOLOR,
	D3DBLEND_DESTCOLOR,
	D3DBLEND_INVDESTCOLOR,
	D3DBLEND_SRCALPHA,
	D3DBLEND_INVSRCALPHA,
	D3DBLEND_DESTALPHA,
	D3DBLEND_INVDESTALPHA,
	D3DBLEND_BLENDFACTOR,
	D3DBLEND_INVBLENDFACTOR,
	D3DBLEND_BLENDFACTOR,
	D3DBLEND_INVBLENDFACTOR,
	D3DBLEND_ZERO,
	D3DBLEND_ZERO,
	D3DBLEND_ZERO,
	D3DBLEND_ZERO,
};

static const D3DTEXTUREADDRESS texWrapToD3D9[] = {
	D3DTADDRESS_WRAP,
	D3DTADDRESS_MIRROR,
	D3DTADDRESS_CLAMP,
	D3DTADDRESS_BORDER,
};

static const D3DTEXTUREFILTERTYPE texFilterToD3D9[] = {
	D3DTEXF_POINT,
	D3DTEXF_LINEAR,
};

static const D3DPRIMITIVETYPE primToD3D9[] = {
	D3DPT_POINTLIST,
	D3DPT_LINELIST,
	D3DPT_LINESTRIP,
	D3DPT_TRIANGLELIST,
	D3DPT_TRIANGLESTRIP,
	D3DPT_TRIANGLEFAN,
	// These aren't available.
	D3DPT_POINTLIST,  // tess
	D3DPT_POINTLIST,  // geom ...
	D3DPT_POINTLIST,
	D3DPT_POINTLIST,
	D3DPT_POINTLIST,
};

static const D3DSTENCILOP stencilOpToD3D9[] = {
	D3DSTENCILOP_KEEP,
	D3DSTENCILOP_ZERO,
	D3DSTENCILOP_REPLACE,
	D3DSTENCILOP_INCRSAT,
	D3DSTENCILOP_DECRSAT,
	D3DSTENCILOP_INVERT,
	D3DSTENCILOP_INCR,
	D3DSTENCILOP_DECR,
};

static D3DFORMAT FormatToD3DFMT(DataFormat fmt) {
	switch (fmt) {
	case DATA_FORMAT_R16_UNORM: return D3DFMT_L16;  // closest match, should be a fine substitution if we ignore channels except R.
	case DATA_FORMAT_R8G8B8A8_UNORM: return D3DFMT_A8R8G8B8;
	case DATA_FORMAT_B8G8R8A8_UNORM: return D3DFMT_A8R8G8B8;
	case DATA_FORMAT_R4G4B4A4_UNORM_PACK16: return D3DFMT_A4R4G4B4;  // emulated
	case DATA_FORMAT_B4G4R4A4_UNORM_PACK16: return D3DFMT_A4R4G4B4;  // native
	case DATA_FORMAT_A4R4G4B4_UNORM_PACK16: return D3DFMT_A4R4G4B4;  // emulated
	case DATA_FORMAT_R5G6B5_UNORM_PACK16: return D3DFMT_R5G6B5;
	case DATA_FORMAT_A1R5G5B5_UNORM_PACK16: return D3DFMT_A1R5G5B5;
	case DATA_FORMAT_D24_S8: return D3DFMT_D24S8;
	case DATA_FORMAT_D16: return D3DFMT_D16;
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK: return D3DFMT_DXT1;
	case DATA_FORMAT_BC2_UNORM_BLOCK: return D3DFMT_DXT3;  // DXT3 is indeed BC2.
	case DATA_FORMAT_BC3_UNORM_BLOCK: return D3DFMT_DXT5;  // DXT5 is indeed BC3
	default: return D3DFMT_UNKNOWN;
	}
}

static int FormatToD3DDeclType(DataFormat type, bool bgraColors) {
	switch (type) {
	case DATA_FORMAT_R32_FLOAT: return D3DDECLTYPE_FLOAT1;
	case DATA_FORMAT_R32G32_FLOAT: return D3DDECLTYPE_FLOAT2;
	case DATA_FORMAT_R32G32B32_FLOAT: return D3DDECLTYPE_FLOAT3;
	case DATA_FORMAT_R32G32B32A32_FLOAT: return D3DDECLTYPE_FLOAT4;
	case DATA_FORMAT_R8G8B8A8_UNORM: return bgraColors ? D3DDECLTYPE_D3DCOLOR : D3DDECLTYPE_UBYTE4N;  // D3DCOLOR has a different byte ordering, which the shader sees to.
	default: return D3DDECLTYPE_UNUSED;
	}
}

class D3D9Buffer;

// A state that a pipeline has
struct StateObject {
	DrawObject object;
};

struct D3D9DepthStencilState : DrawClass<D3D9DepthStencilState, StateObject> {
	BOOL depthTestEnabled;
	BOOL depthWriteEnabled;
	D3DCMPFUNC depthCompare;
	BOOL stencilEnabled;
	D3DSTENCILOP stencilFail;
	D3DSTENCILOP stencilZFail;
	D3DSTENCILOP stencilPass;
	D3DCMPFUNC stencilCompareOp;

	void Apply(LPDIRECT3DDEVICE9 device, uint8_t stencilRef, uint8_t stencilWriteMask, uint8_t stencilCompareMask) {
		dxstate_render(D3DRS_ZENABLE, depthTestEnabled);
		if (depthTestEnabled) {
			dxstate_render(D3DRS_ZWRITEENABLE, depthWriteEnabled);
			dxstate_render(D3DRS_ZFUNC, depthCompare);
		}
		dxstate_render(D3DRS_STENCILENABLE, stencilEnabled);
		if (stencilEnabled) {
			dxstate_stencil_op(stencilFail, stencilZFail, stencilPass);
			dxstate_render(D3DRS_STENCILFUNC, stencilCompareOp);
			dxstate_render(D3DRS_STENCILREF, stencilRef);
			dxstate_render(D3DRS_STENCILMASK, stencilCompareMask);
			dxstate_render(D3DRS_STENCILWRITEMASK, stencilWriteMask);
		}
	}
};

struct D3D9BlendState : DrawClass<D3D9BlendState, StateObject> {
	bool enabled;
	D3DBLENDOP eqCol, eqAlpha;
	D3DBLEND srcCol, srcAlpha, dstCol, dstAlpha;
	uint32_t colorMask;

	void Apply(LPDIRECT3DDEVICE9 device) {
		dxstate_render(D3DRS_ALPHABLENDENABLE, enabled);
		dxstate_blend_func(srcCol, dstCol, srcAlpha, dstAlpha);
		dxstate_blend_op(eqCol, eqAlpha);
		dxstate_render(D3DRS_COLORWRITEENABLE, colorMask);
	}
};

struct D3D9SamplerState : DrawClass<D3D9SamplerState, DrawSampler> {
	D3DTEXTUREADDRESS wrapS, wrapT;
	D3DTEXTUREFILTERTYPE magFilt, minFilt, mipFilt;

	void Apply(LPDIRECT3DDEVICE9 device, int index) {
		if (index == 0) {
			dxstate_sampler(D3DSAMP_ADDRESSU, wrapS);
			dxstate_sampler(D3DSAMP_ADDRESSV, wrapT);
			dxstate_sampler(D3DSAMP_MAGFILTER, magFilt);
			dxstate_sampler(D3DSAMP_MINFILTER, minFilt);
			dxstate_sampler(D3DSAMP_MIPFILTER, mipFilt);
		} else {
			device->SetSamplerState(index, D3DSAMP_ADDRESSU, wrapS);
			device->SetSamplerState(index, D3DSAMP_ADDRESSV, wrapT);
			device->SetSamplerState(index, D3DSAMP_MAGFILTER, magFilt);
			device->SetSamplerState(index, D3DSAMP_MINFILTER, minFilt);
			device->SetSamplerState(index, D3DSAMP_MIPFILTER, mipFilt);
		}
	}
};

struct D3D9InputLayout : DrawClass<D3D9InputLayout, StateObject> {
	D3D9InputLayout(LPDIRECT3DDEVICE9 device, const InputLayoutDesc &desc, bool bgraColors);
	~D3D9InputLayout() {
	}
	int GetStride() const { return stride_; }
	void Apply(LPDIRECT3DDEVICE9 device) {
		device->SetVertexDeclaration(decl_.Get());
	}

private:
	ComPtr<IDirect3DVertexDeclaration9> decl_;
	int stride_;
};

struct D3D9ShaderModule : DrawClass<D3D9ShaderModule, DrawShader> {
	D3D9ShaderModule(ShaderStage stageIn, const std::string &tag) : tag_(tag) { stage = stageIn; }
	~D3D9ShaderModule() {
	}
	bool Create(LPDIRECT3DDEVICE9 device, enum d3d9sc_model model, bool bgraColors, const char *line);
	void Apply(LPDIRECT3DDEVICE9 device) {
		if (stage == SHADER_STAGE_FRAGMENT) {
			device->SetPixelShader(pshader_.Get());
		} else {
			device->SetVertexShader(vshader_.Get());
		}
	}

private:
	ComPtr<IDirect3DVertexShader9> vshader_;
	ComPtr<IDirect3DPixelShader9> pshader_;
	std::string tag_;
};

struct D3D9Pipeline : DrawClass<D3D9Pipeline, DrawPipeline> {
	D3D9Pipeline() {}
	~D3D9Pipeline() {
		draw_drop(vshader);
		draw_drop(pshader);
	}

	D3D9ShaderModule *vshader = nullptr;
	D3D9ShaderModule *pshader = nullptr;

	D3DPRIMITIVETYPE prim{};
	AutoRef<D3D9InputLayout> inputLayout;
	AutoRef<D3D9DepthStencilState> depthStencil;
	AutoRef<D3D9BlendState> blend;
	UniformBufferDesc dynamicUniforms{};

	void Apply(LPDIRECT3DDEVICE9 device, uint8_t stencilRef, uint8_t stencilWriteMask, uint8_t stencilCompareMask);
};

struct D3D9Texture : DrawClass<D3D9Texture, DrawTexture> {
	D3D9Texture(LPDIRECT3DDEVICE9 device, LPDIRECT3DDEVICE9EX deviceEx, const TextureDesc &desc);
	~D3D9Texture();
	void SetToSampler(LPDIRECT3DDEVICE9 device, int sampler);
	LPDIRECT3DBASETEXTURE9 TexturePtr() const {
		// TODO: Cleanup
		if (tex_) {
			return tex_.Get();
		} else if (volTex_) {
			return volTex_.Get();
		} else if (cubeTex_) {
			return cubeTex_.Get();
		} else {
			return nullptr;
		}
	}
	void UpdateTextureLevels(const uint8_t * const *data, int numLevels, TextureCallback initDataCallback, void *user);

public:
	void SetImageData(int x, int y, int z, int width, int height, int depth, int level, int stride, const uint8_t *data, TextureCallback initDataCallback, void *user);
	bool Create(const TextureDesc &desc);
	ComPtr<IDirect3DDevice9> device_;
	ComPtr<IDirect3DDevice9Ex> deviceEx_;
	DrawTextureType type_;
	D3DFORMAT d3dfmt_;
	ComPtr<IDirect3DTexture9> tex_;
	ComPtr<IDirect3DVolumeTexture9> volTex_;
	ComPtr<IDirect3DCubeTexture9> cubeTex_;
};

D3D9Texture::D3D9Texture(LPDIRECT3DDEVICE9 device, LPDIRECT3DDEVICE9EX deviceEx, const TextureDesc &desc)
	: device_(device), deviceEx_(deviceEx), tex_(nullptr), volTex_(nullptr), cubeTex_(nullptr) {
	Create(desc);
}

D3D9Texture::~D3D9Texture() {
}

bool D3D9Texture::Create(const TextureDesc &desc) {
	this->width = desc.width;
	this->height = desc.height;
	this->depth = desc.depth;
	type_ = desc.type;
	this->format = desc.format;
	tex_ = nullptr;
	d3dfmt_ = FormatToD3DFMT(desc.format);

	if (d3dfmt_ == D3DFMT_UNKNOWN) {
		return false;
	}
	HRESULT hr = E_FAIL;

	D3DPOOL pool = D3DPOOL_MANAGED;
	int usage = 0;
	if (deviceEx_ != nullptr) {
		pool = D3DPOOL_DEFAULT;
		usage = D3DUSAGE_DYNAMIC;
	}
	if (desc.generateMips)
		usage |= D3DUSAGE_AUTOGENMIPMAP;
	switch (type_) {
	case DRAW_TEX_LINEAR1D:
	case DRAW_TEX_LINEAR2D:
		hr = device_->CreateTexture(desc.width, desc.height, desc.generateMips ? 0 : desc.mipLevels, usage, d3dfmt_, pool, &tex_, NULL);
		break;
	case DRAW_TEX_LINEAR3D:
		hr = device_->CreateVolumeTexture(desc.width, desc.height, desc.depth, desc.mipLevels, usage, d3dfmt_, pool, &volTex_, NULL);
		break;
	case DRAW_TEX_CUBE:
		hr = device_->CreateCubeTexture(desc.width, desc.mipLevels, usage, d3dfmt_, pool, &cubeTex_, NULL);
		break;
	case DRAW_TEX_ARRAY1D:
	case DRAW_TEX_ARRAY2D:
	case DRAW_TEX_UNKNOWN:
		break;
	}
	if (FAILED(hr)) {
		ERROR_LOG(Log::G3D, "D3D9 Texture creation failed");
		return false;
	}

	if (desc.numInitData) {
		// In D3D9, after setting D3DUSAGE_AUTOGENMIPS, we can only access the top layer. The rest will be
		// automatically generated.
		int numLevels = desc.generateMips ? 1 : desc.numInitData;
		UpdateTextureLevels(desc.initData, numLevels, desc.initDataCallback, desc.initDataUser);
	}
	return true;
}

void D3D9Texture::UpdateTextureLevels(const uint8_t * const *data, int numLevels, TextureCallback initDataCallback, void *user) {
	int w = this->width;
	int h = this->height;
	int d = this->depth;
	for (int i = 0; i < numLevels; i++) {
		SetImageData(0, 0, 0, w, h, d, i, 0, data[i], initDataCallback, user);
		w = (w + 1) / 2;
		h = (h + 1) / 2;
		d = (d + 1) / 2;
	}
}

// Just switches R and G.
inline uint32_t Shuffle8888(uint32_t x) {
	return (x & 0xFF00FF00) | ((x >> 16) & 0xFF) | ((x << 16) & 0xFF0000);
}

void D3D9Texture::SetImageData(int x, int y, int z, int width, int height, int depth, int level, int stride, const uint8_t *data, TextureCallback callback, void *user) {
	if (!tex_)
		return;

	if (!stride) {
		stride = width * (int)DataFormatSizeInBytes(this->format);
	}

	switch (type_) {
	case DRAW_TEX_LINEAR2D:
	{
		D3DLOCKED_RECT rect;
		{
			RECT area = { x, y, x + width, y + height };
			if (FAILED(tex_->LockRect(level, &rect, &area, 0))) {
				ERROR_LOG(Log::G3D, "Failed to lock D3D9 texture region");
				return;
			}

			if (callback) {
				if (callback(user, (uint8_t *)rect.pBits, data, width, height, depth, rect.Pitch, height * rect.Pitch)) {
					// Now this is the source.  All conversions below support in-place.
					data = (const uint8_t *)rect.pBits;
					stride = rect.Pitch;
				}
			}

			for (int i = 0; i < height; i++) {
				uint8_t *dest = (uint8_t *)rect.pBits + rect.Pitch * i;
				const uint8_t *source = data + stride * i;
				int j;
				switch (this->format) {
				case DATA_FORMAT_B4G4R4A4_UNORM_PACK16:  // We emulate support for this format.
					for (j = 0; j < width; j++) {
						uint16_t color = ((const uint16_t *)source)[j];
						((uint16_t *)dest)[j] = (color << 12) | (color >> 4);
					}
					break;
				case DATA_FORMAT_A4R4G4B4_UNORM_PACK16:
				case DATA_FORMAT_A1R5G5B5_UNORM_PACK16:
				case DATA_FORMAT_R5G6B5_UNORM_PACK16:
					// Native
					if (data != rect.pBits)
						memcpy(dest, source, width * sizeof(uint16_t));
					break;

				case DATA_FORMAT_R8G8B8A8_UNORM:
					for (j = 0; j < width; j++) {
						((uint32_t *)dest)[j] = Shuffle8888(((uint32_t *)source)[j]);
					}
					break;

				case DATA_FORMAT_B8G8R8A8_UNORM:
					if (data != rect.pBits)
						memcpy(dest, source, sizeof(uint32_t) * width);
					break;

				case DATA_FORMAT_R8_UNORM:
					if (data != rect.pBits)
						memcpy(dest, source, width);
					break;

				case DATA_FORMAT_R16_UNORM:
					if (data != rect.pBits)
						memcpy(dest, source, sizeof(uint16_t) * width);
					break;

				default:
					ERROR_LOG(Log::G3D, "Unhandled data format %d in a texture copy", (int)this->format);
					break;
				}
			}
			tex_->UnlockRect(level);
		}
		break;
	}

	default:
		ERROR_LOG(Log::G3D,  "Non-LINEAR2D textures not yet supported");
		break;
	}
}

void D3D9Texture::SetToSampler(LPDIRECT3DDEVICE9 device, int sampler) {
	switch (type_) {
	case DRAW_TEX_LINEAR1D:
	case DRAW_TEX_LINEAR2D:
		device->SetTexture(sampler, tex_.Get());
		break;

	case DRAW_TEX_LINEAR3D:
		device->SetTexture(sampler, volTex_.Get());
		break;

	case DRAW_TEX_CUBE:
		device->SetTexture(sampler, cubeTex_.Get());
		break;
	case DRAW_TEX_ARRAY1D:
	case DRAW_TEX_ARRAY2D:
	case DRAW_TEX_UNKNOWN:
		break;
	}
}

class D3D9Context : public DrawContext {
public:
	D3D9Context(IDirect3D9 *d3d, IDirect3D9Ex *d3dEx, int adapterId, IDirect3DDevice9 *device, IDirect3DDevice9Ex *deviceEx);
	~D3D9Context();

	uint32_t GetDataFormatSupport(DataFormat fmt) const;

	DrawShader *CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t dataSize, const char *tag);
	D3D9DepthStencilState *CreateDepthStencilState(const DepthStencilStateDesc &desc);
	D3D9BlendState *CreateBlendState(const BlendStateDesc &desc);
	DrawSampler *CreateSamplerState(const SamplerStateDesc &desc);
	DrawPipeline *CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag);
	D3D9InputLayout *CreateInputLayout(const InputLayoutDesc &desc);
	DrawTexture *CreateTexture(const TextureDesc &desc);

	DrawFramebuffer *CreateFramebuffer(const FramebufferDesc &desc);

	void UpdateTextureLevels(DrawTexture *texture, const uint8_t *const *data, TextureCallback initDataCallback, void *user, int numLevels);

	void CopyFramebufferImage(DrawFramebuffer *src, int x, int y, DrawFramebuffer *dst, int dstX, int dstY, int width, int height, int aspects, const char *tag) {
		// Not implemented
	}
	bool BlitFramebuffer(DrawFramebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dst, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag);
	bool CopyFramebufferToMemory(DrawFramebuffer *src, int channelBits, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag);

	// These functions should be self explanatory.
	void BindFramebufferAsRenderTarget(DrawFramebuffer *fbo, const RenderPassInfo &rp, const char *tag);
	void BindFramebufferAsTexture(DrawFramebuffer *fbo, int binding, int channelBit, int layer);

	void GetFramebufferDimensions(DrawFramebuffer *fbo, int *w, int *h);

	void BindTexture(int slot, DrawTexture *texture, bool array);
	void BindNativeTexture(int index, void *nativeTexture);

	void BindSamplerState(int slot, DrawSampler *sampler) {
		if (sampler)
			static_cast<D3D9SamplerState *>(sampler)->Apply(device_, slot);
	}

	void BindPipeline(DrawPipeline *pipeline) {
		curPipeline_ = (D3D9Pipeline *)pipeline;
	}

	void BeginFrame();
	void EndFrame();
	void Present();

	void UpdateDynamicUniformBuffer(const void *ub, size_t size);

	// Raster state
	void SetScissorRect(int left, int top, int width, int height);
	void SetViewport(const DrawViewport &viewport);
	void SetStencilParams(uint8_t refValue, uint8_t writeMask, uint8_t compareMask);

	void ApplyDynamicState();
	void DrawUP(const void *vdata, int vertexCount);

	void Clear(int aspects, uint32_t colorval, float depthVal, int stencilVal);

	uint64_t GetNativeObject(DrawNative obj, void *srcObject) {
		switch (obj) {
		case DRAW_NATIVE_CONTEXT:
			return (uint64_t)(uintptr_t)d3d_;
		case DRAW_NATIVE_DEVICE:
			return (uint64_t)(uintptr_t)device_;
		case DRAW_NATIVE_DEVICE_EX:
			return (uint64_t)(uintptr_t)deviceEx_;
		case DRAW_NATIVE_TEXTURE_VIEW:
			return (uint64_t)(((D3D9Texture *)srcObject)->TexturePtr());
		default:
			return 0;
		}
	}

	void HandleEvent(DrawEvent ev, int width, int height, void *param1, void *param2);

	void Invalidate();

	void SetInvalidationCallback(InvalidationCallback callback, void *user) {
		invalidationCallback_ = callback;
		invalidationUser_ = user;
	}

private:
	LPDIRECT3D9 d3d_;
	LPDIRECT3D9EX d3dEx_;
	LPDIRECT3DDEVICE9 device_;
	LPDIRECT3DDEVICE9EX deviceEx_;
	int adapterId_ = -1;
	D3DADAPTER_IDENTIFIER9 identifier_{};
	D3DCAPS9 d3dCaps_{};
	char shadeLangVersion_[64]{};

	// Bound state
	AutoRef<D3D9Pipeline> curPipeline_;
	AutoRef<DrawFramebuffer> curRenderTarget_;

	u8 stencilRefValue_ = 0;
	u8 stencilCompareMask_ = 0xFF;
	u8 stencilWriteMask_ = 0xFF;

	// Framebuffer state
	ComPtr<IDirect3DSurface9> deviceRTsurf;
	ComPtr<IDirect3DSurface9> deviceDSsurf;
	ComPtr<IDirect3DSurface9> readbackCrop_;
	ComPtr<IDirect3DSurface9> readbackCropStaging_;
	D3DSURFACE_DESC readbackCropDesc_{};
	ComPtr<IDirect3DSurface9> readbackSurface_;
	D3DSURFACE_DESC readbackDesc_{};
	bool supportsINTZ = false;
	enum d3d9sc_model model_ = D3D9SC_MODEL_NONE;
	bool bgraColors_ = false;  // no D3DDECLTYPE_UBYTE4N

	// Dynamic state
	uint8_t stencilRef_ = 0;

	InvalidationCallback invalidationCallback_ = nullptr;
	void *invalidationUser_ = nullptr;
};

void D3D9Context::Invalidate() {
	curPipeline_ = nullptr;
}

// TODO: Move this detection elsewhere when it's needed elsewhere, not before. It's ugly.
// Source: https://envytools.readthedocs.io/en/latest/hw/pciid.html#gf100
enum NVIDIAGeneration {
	NV_PRE_KEPLER,
	NV_KEPLER,
	NV_MAXWELL,
	NV_PASCAL,
	NV_VOLTA,
	NV_TURING,  // or later
};

static NVIDIAGeneration NVIDIAGetDeviceGeneration(int deviceID) {
	if (deviceID >= 0x1180 && deviceID <= 0x11bf)
		return NV_KEPLER;  // GK104
	if (deviceID >= 0x11c0 && deviceID <= 0x11fa)
		return NV_KEPLER;  // GK106
	if (deviceID >= 0x0fc0 && deviceID <= 0x0fff)
		return NV_KEPLER;  // GK107
	if (deviceID >= 0x1003 && deviceID <= 0x1028)
		return NV_KEPLER;  // GK110(B)
	if (deviceID >= 0x1280 && deviceID <= 0x12ba)
		return NV_KEPLER;  // GK208
	if (deviceID >= 0x1381 && deviceID <= 0x13b0)
		return NV_MAXWELL;  // GM107
	if (deviceID >= 0x1340 && deviceID <= 0x134d)
		return NV_MAXWELL;  // GM108
	if (deviceID >= 0x13c0 && deviceID <= 0x13d9)
		return NV_MAXWELL;  // GM204
	if (deviceID >= 0x1401 && deviceID <= 0x1427)
		return NV_MAXWELL;  // GM206
	if (deviceID >= 0x15f7 && deviceID <= 0x15f9)
		return NV_PASCAL;  // GP100
	if (deviceID >= 0x15f7 && deviceID <= 0x15f9)
		return NV_PASCAL;  // GP100
	if (deviceID >= 0x1b00 && deviceID <= 0x1b38)
		return NV_PASCAL;  // GP102
	if (deviceID >= 0x1b80 && deviceID <= 0x1be1)
		return NV_PASCAL;  // GP104
	if (deviceID >= 0x1c02 && deviceID <= 0x1c62)
		return NV_PASCAL;  // GP106
	if (deviceID >= 0x1c81 && deviceID <= 0x1c92)
		return NV_PASCAL;  // GP107
	if (deviceID >= 0x1d01 && deviceID <= 0x1d12)
		return NV_PASCAL;  // GP108
	if (deviceID >= 0x1d81 && deviceID <= 0x1dba)
		return NV_VOLTA;   // GV100
	if (deviceID >= 0x1e02 && deviceID <= 0x1e3c)
		return NV_TURING;  // TU102
	if (deviceID >= 0x1e82 && deviceID <= 0x1ed0)
		return NV_TURING;  // TU104
	if (deviceID >= 0x1f02 && deviceID <= 0x1f51)
		return NV_TURING;  // TU104
	if (deviceID >= 0x1e02)
		return NV_TURING;  // More TU models or later, probably.
	return NV_PRE_KEPLER;
}

#define FB_DIV 1
#define FOURCC_INTZ ((D3DFORMAT)(MAKEFOURCC('I', 'N', 'T', 'Z')))

static draw_ops_t d3d9_ops;

D3D9Context::D3D9Context(IDirect3D9 *d3d, IDirect3D9Ex *d3dEx, int adapterId, IDirect3DDevice9 *device, IDirect3DDevice9Ex *deviceEx)
	: DrawContext(), d3d_(d3d), d3dEx_(d3dEx), device_(device), deviceEx_(deviceEx), adapterId_(adapterId) {
	DrawContextOps<D3D9Context>::Fill(&d3d9_ops);
	ops = &d3d9_ops;
	if (FAILED(d3d->GetAdapterIdentifier(adapterId, 0, &identifier_))) {
		ERROR_LOG(Log::G3D,  "Failed to get adapter identifier: %d", adapterId);
	}

	switch (identifier_.VendorId) {
	case 0x10DE: caps.vendor = DRAW_VENDOR_NVIDIA; break;
	case 0x1002:
	case 0x1022: caps.vendor = DRAW_VENDOR_AMD; break;
	case 0x163C:
	case 0x8086:
	case 0x8087: caps.vendor = DRAW_VENDOR_INTEL; break;
	default:
		caps.vendor = DRAW_VENDOR_UNKNOWN;
	}

	D3DCAPS9 d3dcaps;
	ZeroMemory(&d3dcaps, sizeof(d3dcaps));
	HRESULT result = 0;
	if (deviceEx_) {
		result = deviceEx_->GetDeviceCaps(&d3dcaps);
	} else {
		result = device_->GetDeviceCaps(&d3dcaps);
	}

	if (SUCCEEDED(result)) {
		snprintf(shadeLangVersion_, sizeof(shadeLangVersion_), "PS: %04lx VS: %04lx", d3dcaps.PixelShaderVersion & 0xFFFF, d3dcaps.VertexShaderVersion & 0xFFFF);
	} else {
		WARN_LOG(Log::G3D, "Direct3D9: Failed to get the device caps!");
		truncate_cpy(shadeLangVersion_, "N/A");
	}

	caps.preferredDepthBufferFormat = DATA_FORMAT_D24_S8;
	caps.dualSourceBlend = false;
	// (StretchRect from a render target that is a texture)
	caps.framebufferBlitSupported = (d3dcaps.DevCaps2 & D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES) != 0;
	caps.framebufferCopySupported = false;
	caps.framebufferDepthBlitSupported = false;
	caps.framebufferStencilBlitSupported = false;
	caps.framebufferSeparateDepthCopySupported = false;
	caps.texture3DSupported = (d3dcaps.TextureCaps & D3DPTEXTURECAPS_VOLUMEMAP) != 0;
	caps.repeatNeedsPowerOfTwo = (d3dcaps.TextureCaps & D3DPTEXTURECAPS_POW2) != 0;
	caps.fragmentShaderDepthWriteSupported = true;
	caps.fragmentShaderFullPrecisionFloat = true;
	caps.requiresHalfPixelOffset = true;
	caps.fragmentShaderStencilWriteSupported = false;
	caps.blendMinMaxSupported = (d3dcaps.PrimitiveMiscCaps & D3DPMISCCAPS_BLENDOP) != 0;
	caps.multiSampleLevelsMask = 1;  // More could be supported with some work.

	caps.clipPlanesSupported = 0;
	caps.maxTextureSize = std::min(d3dcaps.MaxTextureWidth, d3dcaps.MaxTextureHeight);
	d3dCaps_ = d3dcaps;
	model_ = d3d9sc_pick_model(d3dcaps.VertexShaderVersion, d3dcaps.PixelShaderVersion);
	bgraColors_ = !(d3dcaps.DeclTypes & D3DDTCAPS_UBYTE4N);
	INFO_LOG(Log::G3D, "Direct3D 9 (%s): shader model %d", shadeLangVersion_, (int)model_);

	caps.provokingVertexLast = false;  // D3D has it first, unfortunately (and no way to change it).

	if ((d3dcaps.RasterCaps & D3DPRASTERCAPS_ANISOTROPY) != 0 && d3dcaps.MaxAnisotropy > 1) {
		caps.anisoSupported = true;
	}

	// VS range culling (killing triangles in the vertex shader using NaN) causes problems on Intel.
	// Also causes problems on old NVIDIA. Shader model 2 promises no NaN, nor a branch to write one in.
	if (model_ != D3D9SC_MODEL_3) {
		bugs |= GPU_BUG_BROKEN_NAN_IN_CONDITIONAL;
	}
	switch (caps.vendor) {
	case DRAW_VENDOR_INTEL:
		bugs |= GPU_BUG_BROKEN_NAN_IN_CONDITIONAL;
		break;
	case DRAW_VENDOR_NVIDIA:
		// Older NVIDIAs don't seem to like NaNs in their DX9 vertex shaders.
		// No idea if KEPLER is the right cutoff, but let's go with it.
		if (NVIDIAGetDeviceGeneration(identifier_.DeviceId) < NV_KEPLER) {
			bugs |= GPU_BUG_BROKEN_NAN_IN_CONDITIONAL;
		}
		break;
	case DRAW_VENDOR_AMD:
	case DRAW_VENDOR_APPLE:
	case DRAW_VENDOR_ARM:
	case DRAW_VENDOR_BROADCOM:
	case DRAW_VENDOR_IMGTEC:
	case DRAW_VENDOR_MESA:
	case DRAW_VENDOR_QUALCOMM:
	case DRAW_VENDOR_UNKNOWN:
	case DRAW_VENDOR_VIVANTE:
		break;
	}

	if (d3d) {
		D3DDISPLAYMODE displayMode;
		d3d->GetAdapterDisplayMode(D3DADAPTER_DEFAULT, &displayMode);

		// To be safe, make sure both the display format and the FBO format support INTZ.
		HRESULT displayINTZ = d3d->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, displayMode.Format, D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_TEXTURE, FOURCC_INTZ);
		HRESULT displayINTY = d3d->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, displayMode.Format, D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_TEXTURE, ((D3DFORMAT)(MAKEFOURCC('I', 'N', 'T', 'Y'))));
		// Try to prevent INTZ on older Intel drivers that claim support.
		OSVERSIONINFOEXA windows7{ sizeof(windows7), 6, 1 };
		const DWORDLONG notOlder = VerSetConditionMask(VerSetConditionMask(0, VER_MAJORVERSION, VER_GREATER_EQUAL), VER_MINORVERSION, VER_GREATER_EQUAL);
		supportsINTZ = SUCCEEDED(displayINTZ) && !SUCCEEDED(displayINTY) && VerifyVersionInfoA(&windows7, VER_MAJORVERSION | VER_MINORVERSION, notOlder);
	}
	caps.textureDepthSupported = supportsINTZ;

	shader_language_init(&shaderLanguageDesc, D3D9_TOKENS);

	dxstate_restore();
}

D3D9Context::~D3D9Context() {
	draw_destroy_presets(this);
}

DrawShader *D3D9Context::CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t size, const char *tag) {
	D3D9ShaderModule *shader = new D3D9ShaderModule(stage, tag);
	if (shader->Create(device_, model_, bgraColors_, (const char *)data)) {
		return shader;
	} else {
		delete shader;
		return NULL;
	}
}

DrawPipeline *D3D9Context::CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag) {
	if (!desc.vs || !desc.fs) {
		ERROR_LOG(Log::G3D, "Pipeline %s lacks a shader", tag);
		return nullptr;
	}
	D3D9Pipeline *pipeline = new D3D9Pipeline();
	pipeline->vshader = static_cast<D3D9ShaderModule *>(desc.vs);
	pipeline->vshader->AddRef();
	pipeline->pshader = static_cast<D3D9ShaderModule *>(desc.fs);
	pipeline->pshader->AddRef();
	pipeline->prim = primToD3D9[(int)desc.prim];
	D3D9DepthStencilState *depthStencil = CreateDepthStencilState(desc.depthStencil);
	D3D9BlendState *blend = CreateBlendState(desc.blend);
	D3D9InputLayout *inputLayout = CreateInputLayout(*desc.inputLayout);
	pipeline->depthStencil = depthStencil;
	pipeline->blend = blend;
	pipeline->inputLayout = inputLayout;
	draw_drop(depthStencil);
	draw_drop(blend);
	draw_drop(inputLayout);
	if (desc.uniformDesc)
		pipeline->dynamicUniforms = *desc.uniformDesc;
	return pipeline;
}

D3D9DepthStencilState *D3D9Context::CreateDepthStencilState(const DepthStencilStateDesc &desc) {
	D3D9DepthStencilState *ds = new D3D9DepthStencilState();
	ds->depthTestEnabled = desc.depthTestEnabled;
	ds->depthWriteEnabled = desc.depthWriteEnabled;
	ds->depthCompare = compareToD3D9[(int)desc.depthCompare];
	ds->stencilEnabled = desc.stencilEnabled;
	ds->stencilCompareOp = compareToD3D9[(int)desc.stencil.compareOp];
	ds->stencilPass = stencilOpToD3D9[(int)desc.stencil.passOp];
	ds->stencilFail = stencilOpToD3D9[(int)desc.stencil.failOp];
	ds->stencilZFail = stencilOpToD3D9[(int)desc.stencil.depthFailOp];
	return ds;
}

D3D9InputLayout *D3D9Context::CreateInputLayout(const InputLayoutDesc &desc) {
	D3D9InputLayout *fmt = new D3D9InputLayout(device_, desc, bgraColors_);
	return fmt;
}

D3D9BlendState *D3D9Context::CreateBlendState(const BlendStateDesc &desc) {
	D3D9BlendState *bs = new D3D9BlendState();
	bs->enabled = desc.enabled;
	bs->eqCol = blendEqToD3D9[(int)desc.eqCol];
	bs->srcCol = blendFactorToD3D9[(int)desc.srcCol];
	bs->dstCol = blendFactorToD3D9[(int)desc.dstCol];
	bs->eqAlpha = blendEqToD3D9[(int)desc.eqAlpha];
	bs->srcAlpha = blendFactorToD3D9[(int)desc.srcAlpha];
	bs->dstAlpha = blendFactorToD3D9[(int)desc.dstAlpha];
	bs->colorMask = desc.colorMask;
	// Ignore logic ops, we don't support them in D3D9
	return bs;
}

DrawSampler *D3D9Context::CreateSamplerState(const SamplerStateDesc &desc) {
	D3D9SamplerState *samps = new D3D9SamplerState();
	samps->wrapS = texWrapToD3D9[(int)desc.wrapU];
	samps->wrapT = texWrapToD3D9[(int)desc.wrapV];
	samps->magFilt = texFilterToD3D9[(int)desc.magFilter];
	samps->minFilt = texFilterToD3D9[(int)desc.minFilter];
	samps->mipFilt = texFilterToD3D9[(int)desc.mipFilter];
	return samps;
}

DrawTexture *D3D9Context::CreateTexture(const TextureDesc &desc) {
	D3D9Texture *tex = new D3D9Texture(device_, deviceEx_, desc);
	return tex;
}

void D3D9Context::UpdateTextureLevels(DrawTexture *texture, const uint8_t *const *data, TextureCallback initDataCallback, void *user, int numLevels) {
	D3D9Texture *tex = (D3D9Texture *)texture;
	tex->UpdateTextureLevels(data, numLevels, initDataCallback, user);
}

void D3D9Context::BindTexture(int slot, DrawTexture *texture, bool array) {
	if (texture)
		static_cast<D3D9Texture *>(texture)->SetToSampler(device_, slot);
	else
		device_->SetTexture(slot, nullptr);
}

void D3D9Context::BindNativeTexture(int index, void *nativeTexture) {
	LPDIRECT3DTEXTURE9 texture = (LPDIRECT3DTEXTURE9)nativeTexture;
	device_->SetTexture(index, texture);
}

void D3D9Context::BeginFrame() {
}

void D3D9Context::EndFrame() {
	curPipeline_ = nullptr;
}

void D3D9Context::Present() {
	frameCount++;
}

static void SemanticToD3D9UsageAndIndex(int semantic, BYTE *usage, BYTE *index) {
	*index = 0;
	switch (semantic) {
	case SEM_POSITION:
		*usage = D3DDECLUSAGE_POSITION;
		break;
	case SEM_NORMAL:
		*usage = D3DDECLUSAGE_NORMAL;
		break;
	case SEM_TANGENT:
		*usage = D3DDECLUSAGE_TANGENT;
		break;
	case SEM_BINORMAL:
		*usage = D3DDECLUSAGE_BINORMAL;
		break;
	case SEM_COLOR0:
		*usage = D3DDECLUSAGE_COLOR;
		break;
	case SEM_COLOR1:
		*usage = D3DDECLUSAGE_COLOR;
		*index = 1;
		break;
	case SEM_TEXCOORD0:
		*usage = D3DDECLUSAGE_TEXCOORD;
		break;
	case SEM_TEXCOORD1:
		*usage = D3DDECLUSAGE_TEXCOORD;
		*index = 1;
		break;
	}
}

struct D3D9Framebuffer : DrawClass<D3D9Framebuffer, DrawFramebuffer> {
	D3D9Framebuffer(int width, int height) {
		this->width = width;
		this->height = height;
	}
	~D3D9Framebuffer();

	uint32_t id = 0;
	ComPtr<IDirect3DSurface9> surf;
	ComPtr<IDirect3DSurface9> depthstencil;
	ComPtr<IDirect3DTexture9> tex;
	ComPtr<IDirect3DTexture9> depthstenciltex;
};

D3D9InputLayout::D3D9InputLayout(LPDIRECT3DDEVICE9 device, const InputLayoutDesc &desc, bool bgraColors) : decl_(NULL) {
	D3DVERTEXELEMENT9 *elements = new D3DVERTEXELEMENT9[desc.numAttributes + 1];
	int i;
	for (i = 0; i < desc.numAttributes; i++) {
		elements[i].Stream = 0;
		elements[i].Offset = desc.attributes[i].offset;
		elements[i].Method = D3DDECLMETHOD_DEFAULT;
		SemanticToD3D9UsageAndIndex(desc.attributes[i].location, &elements[i].Usage, &elements[i].UsageIndex);
		elements[i].Type = FormatToD3DDeclType(desc.attributes[i].format, bgraColors);
	}
	D3DVERTEXELEMENT9 end = D3DDECL_END();
	// Zero the last one.
	memcpy(&elements[i], &end, sizeof(elements[i]));

	stride_ = desc.stride;

	HRESULT hr = device->CreateVertexDeclaration(elements, &decl_);
	if (FAILED(hr)) {
		ERROR_LOG(Log::G3D,  "Error creating vertex decl");
	}
	delete[] elements;
}

// Simulate a simple buffer type like the other backends have, use the usage flags to create the right internal type.
inline void Transpose4x4(float out[16], const float in[16]) {
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 4; j++) {
			out[i * 4 + j] = in[j * 4 + i];
		}
	}
}

void D3D9Context::UpdateDynamicUniformBuffer(const void *ub, size_t size) {
	if (invalidationCallback_) {
		invalidationCallback_(invalidationUser_, INVALIDATE_COMMAND_BUFFER_STATE);
	}
	for (int i = 0; i < curPipeline_->dynamicUniforms.numUniforms; i++) {
		const UniformDesc &uniform = curPipeline_->dynamicUniforms.uniforms[i];
		int count = 0;
		switch (uniform.type) {
		case UNIFORM_FLOAT1:
		case UNIFORM_FLOAT2:
		case UNIFORM_FLOAT3:
		case UNIFORM_FLOAT4:
			count = 1;
			break;
		case UNIFORM_MATRIX4X4:
			count = 4;
			break;
		}
		float value[16]{};
		const int components = uniform.type == UNIFORM_FLOAT1 ? 1 : uniform.type == UNIFORM_FLOAT2 ? 2 : uniform.type == UNIFORM_FLOAT3 ? 3 : count * 4;
		_dbg_assert_(uniform.offset + components * sizeof(float) <= size);
		memcpy(value, (const uint8_t *)ub + uniform.offset, components * sizeof(float));
		const float *srcPtr = value;
		if (uniform.vertexReg != -1) {
			float transp[16];
			if (count == 4) {
				Transpose4x4(transp, srcPtr);
				srcPtr = transp;
			}
			device_->SetVertexShaderConstantF(uniform.vertexReg, srcPtr, count);
		}
		if (uniform.fragmentReg != -1) {
			device_->SetPixelShaderConstantF(uniform.fragmentReg, srcPtr, count);
		}
	}
}

void D3D9Pipeline::Apply(LPDIRECT3DDEVICE9 device, uint8_t stencilRef, uint8_t stencilWriteMask, uint8_t stencilCompareMask) {
	vshader->Apply(device);
	pshader->Apply(device);
	blend->Apply(device);
	depthStencil->Apply(device, stencilRef, stencilWriteMask, stencilCompareMask);
	dxstate_render(D3DRS_CULLMODE, D3DCULL_NONE);
	dxstate_render(D3DRS_SCISSORTESTENABLE, TRUE);
	// Force user clipping off.
	dxstate_render(D3DRS_CLIPPLANEENABLE, 0);
}

void D3D9Context::ApplyDynamicState() {
	// Apply dynamic state.
	if (curPipeline_->depthStencil->stencilEnabled) {
		device_->SetRenderState(D3DRS_STENCILREF, (DWORD)stencilRefValue_);
		device_->SetRenderState(D3DRS_STENCILWRITEMASK, (DWORD)stencilWriteMask_);
		device_->SetRenderState(D3DRS_STENCILMASK, (DWORD)stencilCompareMask_);
	}
}

static const int D3DPRIMITIVEVERTEXCOUNT[8][2] = {
	{0, 0}, // invalid
	{1, 0}, // 1 = D3DPT_POINTLIST,
	{2, 0}, // 2 = D3DPT_LINELIST,
	{2, 1}, // 3 = D3DPT_LINESTRIP,
	{3, 0}, // 4 = D3DPT_TRIANGLELIST,
	{1, 2}, // 5 = D3DPT_TRIANGLESTRIP,
	{1, 2}, // 6 = D3DPT_TRIANGLEFAN,
};

inline int D3DPrimCount(D3DPRIMITIVETYPE prim, int size) {
	return (size / D3DPRIMITIVEVERTEXCOUNT[prim][0]) - D3DPRIMITIVEVERTEXCOUNT[prim][1];
}

void D3D9Context::DrawUP(const void *vdata, int vertexCount) {
	if (invalidationCallback_) {
		invalidationCallback_(invalidationUser_, INVALIDATE_COMMAND_BUFFER_STATE);
	}
	curPipeline_->inputLayout->Apply(device_);
	curPipeline_->Apply(device_, stencilRef_, stencilWriteMask_, stencilCompareMask_);
	ApplyDynamicState();

	device_->DrawPrimitiveUP(curPipeline_->prim, D3DPrimCount(curPipeline_->prim, vertexCount), vdata, curPipeline_->inputLayout->GetStride());
}

static uint32_t SwapRB(uint32_t c) {
	return (c & 0xFF00FF00) | ((c >> 16) & 0xFF) | ((c << 16) & 0xFF0000);
}

void D3D9Context::Clear(int aspects, uint32_t colorval, float depthVal, int stencilVal) {
	UINT d3dMask = 0;
	if (aspects & DRAW_ASPECT_COLOR) d3dMask |= D3DCLEAR_TARGET;
	if (aspects & DRAW_ASPECT_DEPTH) d3dMask |= D3DCLEAR_ZBUFFER;
	if (aspects & DRAW_ASPECT_STENCIL) d3dMask |= D3DCLEAR_STENCIL;
	if (d3dMask) {
		device_->Clear(0, NULL, d3dMask, (D3DCOLOR)SwapRB(colorval), depthVal, stencilVal);
	}
}

void D3D9Context::SetScissorRect(int left, int top, int width, int height) {
	dxstate_scissor(left, top, left + width, top + height);
	dxstate_render(D3DRS_SCISSORTESTENABLE, true);
}

void D3D9Context::SetViewport(const DrawViewport &viewport) {
	int x = (int)viewport.TopLeftX;
	int y = (int)viewport.TopLeftY;
	int w = (int)viewport.Width;
	int h = (int)viewport.Height;
	dxstate_viewport(x, y, w, h, viewport.MinDepth, viewport.MaxDepth);
	const float screen[4] = { -1.0f - 1.0f / (float)w, -1.0f - 1.0f / (float)h, 0.0f, 0.0f };
	device_->SetVertexShaderConstantF(D3D9SC_VS_SCREEN, screen, 1);
}

void D3D9Context::SetStencilParams(uint8_t refValue, uint8_t writeMask, uint8_t compareMask) {
	stencilRefValue_ = refValue;
	stencilWriteMask_ = writeMask;
	stencilCompareMask_ = compareMask;
}

// The "source" is a line that names the shader: see D3D9ShaderCode.h.
bool D3D9ShaderModule::Create(LPDIRECT3DDEVICE9 device, enum d3d9sc_model model, bool bgraColors, const char *line) {
	d3d9sc_code_t code;
	const bool pixel = stage == SHADER_STAGE_FRAGMENT;
	HRESULT hr = E_FAIL;
	if (d3d9sc_utility(&code, model, pixel, bgraColors, line)) {
		hr = pixel ? device->CreatePixelShader((const DWORD *)code.words, &pshader_) : device->CreateVertexShader((const DWORD *)code.words, &vshader_);
	}
	if (FAILED(hr)) {
		ERROR_LOG(Log::G3D, "D3D9 shader '%s' failed: %s", tag_.c_str(), line);
		return false;
	}
	return true;
}

DrawFramebuffer *D3D9Context::CreateFramebuffer(const FramebufferDesc &desc) {
	// Don't think D3D9 does array layers.
	_dbg_assert_(desc.numLayers == 1);

	static uint32_t id = 0;

	D3D9Framebuffer *fbo = new D3D9Framebuffer(desc.width, desc.height);
	fbo->depthstenciltex = nullptr;

	HRESULT rtResult = device_->CreateTexture(desc.width, desc.height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &fbo->tex, nullptr);
	if (FAILED(rtResult)) {
		ERROR_LOG(Log::G3D,  "Failed to create render target");
		fbo->Release();
		return NULL;
	}
	fbo->tex->GetSurfaceLevel(0, &fbo->surf);

	HRESULT dsResult;
	if (supportsINTZ) {
		dsResult = device_->CreateTexture(desc.width, desc.height, 1, D3DUSAGE_DEPTHSTENCIL, FOURCC_INTZ, D3DPOOL_DEFAULT, &fbo->depthstenciltex, NULL);
		if (SUCCEEDED(dsResult)) {
			dsResult = fbo->depthstenciltex->GetSurfaceLevel(0, &fbo->depthstencil);
		}
	} else {
		dsResult = device_->CreateDepthStencilSurface(desc.width, desc.height, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, FALSE, &fbo->depthstencil, NULL);
	}
	if (FAILED(dsResult)) {
		ERROR_LOG(Log::G3D,  "Failed to create depth buffer");
		fbo->surf = nullptr;
		fbo->tex = nullptr;
		fbo->depthstenciltex = nullptr;
		delete fbo;
		return NULL;
	}
	fbo->id = id++;
	return fbo;
}

D3D9Framebuffer::~D3D9Framebuffer() {
}

void D3D9Context::BindFramebufferAsRenderTarget(DrawFramebuffer *fbo, const RenderPassInfo &rp, const char *tag) {
	if (fbo) {
		D3D9Framebuffer *fb = (D3D9Framebuffer *)fbo;
		device_->SetRenderTarget(0, fb->surf.Get());
		device_->SetDepthStencilSurface(fb->depthstencil.Get());
		curRenderTarget_ = fb;
	} else {
		device_->SetRenderTarget(0, deviceRTsurf.Get());
		device_->SetDepthStencilSurface(deviceDSsurf.Get());
		curRenderTarget_ = nullptr;
	}

	int clearFlags = 0;
	if (rp.color == DRAW_LOAD_CLEAR) {
		clearFlags |= D3DCLEAR_TARGET;
	}
	if (rp.depth == DRAW_LOAD_CLEAR) {
		clearFlags |= D3DCLEAR_ZBUFFER;
	}
	if (rp.stencil == DRAW_LOAD_CLEAR) {
		clearFlags |= D3DCLEAR_STENCIL;
	}
	if (clearFlags) {
		dxstate_no_scissor();
		device_->Clear(0, nullptr, clearFlags, (D3DCOLOR)SwapRB(rp.clearColor), rp.clearDepth, rp.clearStencil);
	}

	dxstate_restore_target();

	if (invalidationCallback_) {
		invalidationCallback_(invalidationUser_, INVALIDATE_RENDER_PASS_STATE);
	}
}

void D3D9Context::BindFramebufferAsTexture(DrawFramebuffer *fbo, int binding, int channelBit, int layer) {
	_dbg_assert_(binding < MAX_BOUND_TEXTURES);
	_dbg_assert_(layer == DRAW_ALL_LAYERS || layer == 0);  // No stereo support
	D3D9Framebuffer *fb = (D3D9Framebuffer *)fbo;
	switch (channelBit) {
	case DRAW_ASPECT_DEPTH:
		// (none where it is no texture, rather than what was there before)
		device_->SetTexture(binding, fb->depthstenciltex.Get());
		break;
	case DRAW_ASPECT_COLOR:
	default:
		if (fb->tex) {
			device_->SetTexture(binding, fb->tex.Get());
		}
		break;
	}
}

void D3D9Context::GetFramebufferDimensions(DrawFramebuffer *fbo, int *w, int *h) {
	D3D9Framebuffer *fb = (D3D9Framebuffer *)fbo;
	if (fb) {
		*w = fb->width;
		*h = fb->height;
	} else {
		*w = targetWidth;
		*h = targetHeight;
	}
}

bool D3D9Context::BlitFramebuffer(DrawFramebuffer *srcfb, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dstfb, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag) {
	D3D9Framebuffer *src = (D3D9Framebuffer *)srcfb;
	D3D9Framebuffer *dst = (D3D9Framebuffer *)dstfb;

	ComPtr<IDirect3DSurface9> srcSurf;
	ComPtr<IDirect3DSurface9> dstSurf;
	RECT srcRect{ (LONG)srcX1, (LONG)srcY1, (LONG)srcX2, (LONG)srcY2 };
	RECT dstRect{ (LONG)dstX1, (LONG)dstY1, (LONG)dstX2, (LONG)dstY2 };
	if (aspects == DRAW_ASPECT_COLOR) {
		srcSurf = src ? src->surf : deviceRTsurf;
		dstSurf = dst ? dst->surf : deviceRTsurf;
	} else if (aspects & DRAW_ASPECT_DEPTH) {
		if (!src || !dst) {
			// Might have implications for non-buffered rendering.
			return false;
		}
		srcSurf = src->depthstencil;
		dstSurf = dst->depthstencil;
	} else {
		return false;
	}
	return SUCCEEDED(device_->StretchRect(srcSurf.Get(), &srcRect, dstSurf.Get(), &dstRect, (filter == FB_BLIT_LINEAR && aspects == DRAW_ASPECT_COLOR) ? D3DTEXF_LINEAR : D3DTEXF_POINT));
}

bool D3D9Context::CopyFramebufferToMemory(DrawFramebuffer *src, int aspects, int bx, int by, int bw, int bh, DataFormat destFormat, void *pixels, int pixelStride, DrawReadback mode, const char *tag) {
	D3D9Framebuffer *fb = (D3D9Framebuffer *)src;

	if (fb) {
		if (bx + bw > fb->width) {
			bw -= (bx + bw) - fb->width;
		}
		if (by + bh > fb->height) {
			bh -= (by + bh) - fb->height;
		}
	}

	if (bh <= 0 || bw <= 0)
		return true;

	DataFormat srcFormat = DATA_FORMAT_R8G8B8A8_UNORM;
	if (aspects != DRAW_ASPECT_COLOR) {
		srcFormat = DATA_FORMAT_D24_S8;
		if (!supportsINTZ)
			return false;
	}

	D3DSURFACE_DESC desc;
	D3DLOCKED_RECT locked;
	RECT rect = { (LONG)bx, (LONG)by, (LONG)(bx + bw), (LONG)(by + bh) };

	ComPtr<IDirect3DSurface9> offscreen;
	HRESULT hr = E_UNEXPECTED;
	if (aspects == DRAW_ASPECT_COLOR) {
		if (fb)
			fb->tex->GetLevelDesc(0, &desc);
		else
			deviceRTsurf->GetDesc(&desc);

		IDirect3DSurface9 *downloadSource = fb ? fb->surf.Get() : deviceRTsurf.Get();
		// Crop on the GPU when the requested area is less than half the target.
		// GetRenderTargetData itself has no rectangular-copy API.
		if ((uint64_t)bw * bh * 2 < (uint64_t)desc.Width * desc.Height && desc.MultiSampleType == D3DMULTISAMPLE_NONE) {
			D3DSURFACE_DESC cropDesc{};
			if (readbackCrop_) readbackCrop_->GetDesc(&cropDesc);
			if (!readbackCrop_ || cropDesc.Width != (UINT)bw || cropDesc.Height != (UINT)bh || cropDesc.Format != desc.Format) {
				readbackCrop_ = nullptr;
				device_->CreateRenderTarget(bw, bh, desc.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &readbackCrop_, nullptr);
			}
			if (readbackCrop_ && SUCCEEDED(device_->StretchRect(downloadSource, &rect, readbackCrop_.Get(), nullptr, D3DTEXF_NONE))) {
				downloadSource = readbackCrop_.Get();
				desc.Width = bw;
				desc.Height = bh;
				rect = {0, 0, (LONG)bw, (LONG)bh};
			}
		}
		for (int attempt = 0; attempt < 2; ++attempt) {
			const bool cropped = downloadSource == readbackCrop_.Get();
			auto &staging = cropped ? readbackCropStaging_ : readbackSurface_;
			auto &stagingDesc = cropped ? readbackCropDesc_ : readbackDesc_;
			if (!staging || stagingDesc.Width != desc.Width || stagingDesc.Height != desc.Height || stagingDesc.Format != desc.Format) {
				staging = nullptr;
				hr = device_->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &staging, nullptr);
				if (SUCCEEDED(hr)) {
					stagingDesc = desc;
				}
			} else {
				hr = D3D_OK;
			}
			offscreen = staging;
			if (SUCCEEDED(hr)) {
				hr = device_->GetRenderTargetData(downloadSource, offscreen.Get());
				if (SUCCEEDED(hr)) {
					hr = offscreen->LockRect(&locked, &rect, D3DLOCK_READONLY);
				}
			}
			IDirect3DSurface9 *original = fb ? fb->surf.Get() : deviceRTsurf.Get();
			if (SUCCEEDED(hr) || downloadSource == original) {
				break;
			}
			downloadSource = original;
			original->GetDesc(&desc);
			rect = {(LONG)bx, (LONG)by, (LONG)(bx + bw), (LONG)(by + bh)};
		}

	} else {
		fb->depthstenciltex->GetLevelDesc(0, &desc);
		hr = fb->depthstenciltex->LockRect(0, &locked, &rect, D3DLOCK_READONLY);
	}

	if (SUCCEEDED(hr)) {
		switch (aspects) {
		case DRAW_ASPECT_COLOR:
			// Pixel size always 4 here because we always request BGRA8888.
			ConvertFromBGRA8888((uint8_t *)pixels, (const uint8_t *)locked.pBits, pixelStride, locked.Pitch / sizeof(uint32_t), bw, bh, destFormat);
			break;
		case DRAW_ASPECT_DEPTH:
			if (srcFormat == destFormat) {
				// Can just memcpy when it matches no matter the format!
				uint8_t *dst = (uint8_t *)pixels;
				const uint8_t *src = (const uint8_t *)locked.pBits;
				for (int y = 0; y < bh; ++y) {
					memcpy(dst, src, bw * DataFormatSizeInBytes(srcFormat));
					dst += pixelStride * DataFormatSizeInBytes(srcFormat);
					src += locked.Pitch;
				}
			} else if (destFormat == DATA_FORMAT_D32F) {
				ConvertToD32F((uint8_t *)pixels, (const uint8_t *)locked.pBits, pixelStride, locked.Pitch / sizeof(uint32_t), bw, bh, srcFormat);
			} else if (destFormat == DATA_FORMAT_D16) {
				ConvertToD16((uint8_t *)pixels, (const uint8_t *)locked.pBits, pixelStride, locked.Pitch / sizeof(uint32_t), bw, bh, srcFormat);
			} else {
			}
			break;
		case DRAW_ASPECT_STENCIL:
			if (srcFormat == destFormat) {
				uint8_t *dst = (uint8_t *)pixels;
				const uint8_t *src = (const uint8_t *)locked.pBits;
				for (int y = 0; y < bh; ++y) {
					memcpy(dst, src, bw * DataFormatSizeInBytes(srcFormat));
					dst += pixelStride * DataFormatSizeInBytes(srcFormat);
					src += locked.Pitch;
				}
			} else if (destFormat == DATA_FORMAT_S8) {
				for (int y = 0; y < bh; y++) {
					uint8_t *destStencil = (uint8_t *)pixels + y * pixelStride;
					const uint32_t *src = (const uint32_t *)((const uint8_t *)locked.pBits + locked.Pitch * y);
					for (int x = 0; x < bw; x++) {
						destStencil[x] = src[x] >> 24;
					}
				}
			} else {
			}
			break;
				break;
			}
	}

	if (aspects != DRAW_ASPECT_COLOR) {
		fb->depthstenciltex->UnlockRect(0);
	}
	if (offscreen) {
		offscreen->UnlockRect();
	}

	return SUCCEEDED(hr);
}

void D3D9Context::HandleEvent(DrawEvent ev, int width, int height, void *param1, void *param2) {
	switch (ev) {
	case DRAW_EVENT_LOST_BACKBUFFER:
		readbackSurface_ = nullptr;
		readbackCrop_ = nullptr;
		readbackCropStaging_ = nullptr;
		deviceRTsurf = nullptr;
		deviceDSsurf = nullptr;
		break;
	case DRAW_EVENT_GOT_BACKBUFFER:
		targetWidth = width;
		targetHeight = height;
		deviceRTsurf = static_cast<IDirect3DSurface9 *>(param1);
		deviceDSsurf = static_cast<IDirect3DSurface9 *>(param2);
		break;
	case DRAW_EVENT_PRESENTED:
	case DRAW_EVENT_GOT_DEVICE:
	case DRAW_EVENT_LOST_DEVICE:
		readbackSurface_ = nullptr;
		readbackCrop_ = nullptr;
		readbackCropStaging_ = nullptr;
		break;
	case DRAW_EVENT_RESIZED:
		break;
	}
}

DrawContext *T3DCreateDX9Context(IDirect3D9 *d3d, IDirect3D9Ex *d3dEx, int adapterId, IDirect3DDevice9 *device, IDirect3DDevice9Ex *deviceEx) {
	D3DCAPS9 caps{};
	if (FAILED(device->GetDeviceCaps(&caps)) || d3d9sc_pick_model(caps.VertexShaderVersion, caps.PixelShaderVersion) == D3D9SC_MODEL_NONE) {
		ERROR_LOG(Log::G3D, "Direct3D 9: the device has vertex shaders %04x and pixel shaders %04x, and 2.0 is the least of both",
			(unsigned)(caps.VertexShaderVersion & 0xFFFF), (unsigned)(caps.PixelShaderVersion & 0xFFFF));
		return nullptr;
	}
	if ((caps.TextureCaps & (D3DPTEXTURECAPS_POW2 | D3DPTEXTURECAPS_NONPOW2CONDITIONAL)) == D3DPTEXTURECAPS_POW2) {
		ERROR_LOG(Log::G3D, "Direct3D 9: the device has only textures whose sizes are powers of two");
		return nullptr;
	}
	return new D3D9Context(d3d, d3dEx, adapterId, device, deviceEx);
}

// Only partial implementation!
uint32_t D3D9Context::GetDataFormatSupport(DataFormat fmt) const {
	switch (fmt) {
	case DATA_FORMAT_B8G8R8A8_UNORM:
		return FMT_RENDERTARGET | FMT_TEXTURE | FMT_AUTOGEN_MIPS;

	case DATA_FORMAT_R4G4B4A4_UNORM_PACK16:
		return 0;
	case DATA_FORMAT_B4G4R4A4_UNORM_PACK16:
		return FMT_TEXTURE;  // emulated support
	case DATA_FORMAT_R5G6B5_UNORM_PACK16:
	case DATA_FORMAT_A1R5G5B5_UNORM_PACK16:
	case DATA_FORMAT_A4R4G4B4_UNORM_PACK16:
		return FMT_RENDERTARGET | FMT_TEXTURE | FMT_AUTOGEN_MIPS;  // native support

	case DATA_FORMAT_R8G8B8A8_UNORM:
		return FMT_RENDERTARGET | FMT_TEXTURE | FMT_INPUTLAYOUT | FMT_AUTOGEN_MIPS;

	case DATA_FORMAT_R32_FLOAT:
	case DATA_FORMAT_R32G32_FLOAT:
	case DATA_FORMAT_R32G32B32_FLOAT:
	case DATA_FORMAT_R32G32B32A32_FLOAT:
		return FMT_INPUTLAYOUT;

	case DATA_FORMAT_R8_UNORM:
		return 0;
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
	case DATA_FORMAT_BC2_UNORM_BLOCK:
	case DATA_FORMAT_BC3_UNORM_BLOCK:
		// DXT1, DXT3, DXT5.
		return FMT_TEXTURE;
	default:
		return 0;
	}
}
