#include "ppsspp_config.h"

#include "Common/GPU/thin3d_class.h"
#if PPSSPP_PLATFORM(UWP)
#define ptr_D3DCompile D3DCompile
#else
#include "Common/GPU/D3D9/D3DCompilerLoader.h"
#include <initguid.h>
#include <dxgi.h>
#include <d3d11.h>
#endif

#include "Common/Data/Convert/ColorConv.h"
#include "Common/Data/Convert/SmallDataConvert.h"
#include <encodings/utf.h>
#include "Common/Log.h"
#include "Common/StringUtils.h"

#include <map>

#include <cfloat>
#include <D3Dcommon.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <D3Dcompiler.h>
#include <wrl/client.h>

using namespace Microsoft::WRL;

static constexpr int MAX_BOUND_TEXTURES = 8;

// A problem is that we can't get the D3Dcompiler.dll without using a later SDK than 7.1, which was the last that
// supported XP. A possible solution might be here:
// https://tedwvc.wordpress.com/2014/01/01/how-to-target-xp-with-vc2012-or-vc2013-and-continue-to-use-the-windows-8-x-sdk/

struct D3D11Pipeline;
struct D3D11BlendState;
struct D3D11DepthStencilState;
struct D3D11InputLayout;
struct D3D11SamplerState;
struct D3D11RasterState;

// A state that a pipeline has
struct StateObject {
	DrawObject object;
};

struct D3D11DepthStencilState : DrawClass<D3D11DepthStencilState, StateObject> {
	~D3D11DepthStencilState() = default;
	DepthStencilStateDesc desc;
};

// A D3D11Framebuffer is a D3D11Framebuffer plus all the textures it owns.
struct D3D11Framebuffer : DrawClass<D3D11Framebuffer, DrawFramebuffer> {
	D3D11Framebuffer(int w, int h) {
		width = w;
		height = h;
	}
	~D3D11Framebuffer() {
	}

	struct DelayedColorReadback {
		ComPtr<ID3D11Texture2D> staging[2];
		uint64_t sequence[2]{};
		uint64_t submitted = 0;
		std::vector<uint8_t> pixels;
		int x = 0, y = 0, width = 0, height = 0;
	} delayedColor;

	ComPtr<ID3D11Texture2D> colorTex;
	ComPtr<ID3D11RenderTargetView> colorRTView;
	ComPtr<ID3D11ShaderResourceView> colorSRView;
	ComPtr<ID3D11ShaderResourceView> depthSRView;
	ComPtr<ID3D11ShaderResourceView> stencilSRView;
	DXGI_FORMAT colorFormat = DXGI_FORMAT_UNKNOWN;

	ComPtr<ID3D11Texture2D> depthStencilTex;
	ComPtr<ID3D11DepthStencilView> depthStencilRTView;
	DXGI_FORMAT depthStencilFormat = DXGI_FORMAT_UNKNOWN;
};

class D3D11DrawContext : public DrawContext {
public:
	D3D11DrawContext(ComPtr<ID3D11Device> device, ComPtr<ID3D11DeviceContext> deviceContext, ComPtr<ID3D11Device1> device1, ComPtr<ID3D11DeviceContext1> deviceContext1, ComPtr<IDXGISwapChain> swapChain, D3D_FEATURE_LEVEL featureLevel, HWND hWnd);
	~D3D11DrawContext();

	uint32_t GetDataFormatSupport(DataFormat fmt) const;

	D3D11InputLayout *CreateInputLayout(const InputLayoutDesc &desc);
	D3D11DepthStencilState *CreateDepthStencilState(const DepthStencilStateDesc &desc);
	D3D11BlendState *CreateBlendState(const BlendStateDesc &desc);
	DrawSampler *CreateSamplerState(const SamplerStateDesc &desc);
	D3D11RasterState *CreateRasterState();
	DrawPipeline *CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag);
	DrawTexture *CreateTexture(const TextureDesc &desc);
	DrawShader *CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t dataSize, const char *tag);
	DrawFramebuffer *CreateFramebuffer(const FramebufferDesc &desc);

	void UpdateTextureLevels(DrawTexture *texture, const uint8_t *const *data, TextureCallback initDataCallback, void *user, int numLevels);

	void CopyFramebufferImage(DrawFramebuffer *src, int x, int y, DrawFramebuffer *dst, int dstX, int dstY, int width, int height, int aspects, const char *tag);
	bool BlitFramebuffer(DrawFramebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dst, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag);
	bool CopyFramebufferToMemory(DrawFramebuffer *src, int channelBits, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag);

	// These functions should be self explanatory.
	void BindFramebufferAsRenderTarget(DrawFramebuffer *fbo, const RenderPassInfo &rp, const char *tag);
	void BindFramebufferAsTexture(DrawFramebuffer *fbo, int binding, int channelBit, int layer);

	void GetFramebufferDimensions(DrawFramebuffer *fbo, int *w, int *h);

	void Invalidate();

	void BindTexture(int slot, DrawTexture *texture, bool array);
	void BindNativeTexture(int index, void *nativeTexture);
	void BindSamplerState(int slot, DrawSampler *sampler);
	void BindPipeline(DrawPipeline *pipeline);

	void UpdateDynamicUniformBuffer(const void *ub, size_t size);

	// Raster state
	void SetScissorRect(int left, int top, int width, int height);
	void SetViewport(const DrawViewport &viewport);

	void SetStencilParams(uint8_t refValue, uint8_t writeMask, uint8_t compareMask) {
		stencilRef_ = refValue;
		stencilWriteMask_ = writeMask;
		stencilCompareMask_ = compareMask;
		stencilDirty_ = true;
	}

	void DrawUP(const void *vdata, int vertexCount);

	void Clear(int mask, uint32_t colorval, float depthVal, int stencilVal);

	void BeginFrame();
	void EndFrame();
	void Present();

	uint64_t GetNativeObject(DrawNative obj, void *srcObject);

	void HandleEvent(DrawEvent ev, int width, int height, void *param1, void *param2);
	void CreateBackbufferDepth(int width, int height);

	void SetInvalidationCallback(InvalidationCallback callback, void *user) {
		invalidationCallback_ = callback;
		invalidationUser_ = user;
	}

private:
	void ApplyCurrentState();

	HRESULT GetCachedDepthStencilState(const D3D11DepthStencilState *state, uint8_t stencilWriteMask, uint8_t stencilCompareMask, ID3D11DepthStencilState **);

	HWND hWnd_;
	ComPtr<ID3D11Device> device_;
	ComPtr<ID3D11Device1> device1_;
	ComPtr<ID3D11DeviceContext> context_;
	ComPtr<ID3D11DeviceContext1> context1_;
	ComPtr<IDXGISwapChain> swapChain_;

	ID3D11Texture2D *bbRenderTargetTex_ = nullptr; // NOT OWNED
	ID3D11RenderTargetView *bbRenderTargetView_ = nullptr ; // NOT OWNED
	// Strictly speaking we don't need a depth buffer for the backbuffer.
	ComPtr<ID3D11Texture2D> bbDepthStencilTex_;
	ComPtr<ID3D11DepthStencilView> bbDepthStencilView_;

	AutoRef<DrawFramebuffer> curRenderTarget_;
	ComPtr<ID3D11RenderTargetView> curRenderTargetView_;
	ComPtr<ID3D11DepthStencilView> curDepthStencilView_;
	// Needed to rotate stencil/viewport rectangles properly
	int bbWidth_ = 0;
	int bbHeight_ = 0;
	int curRTWidth_ = 0;
	int curRTHeight_ = 0;

	AutoRef<D3D11Pipeline> curPipeline_;

	AutoRef<D3D11BlendState> curBlend_;
	AutoRef<D3D11DepthStencilState> curDepthStencil_;
	AutoRef<D3D11RasterState> curRaster_;

	std::map<u64, ComPtr<ID3D11DepthStencilState>> depthStencilCache_;

	ComPtr<ID3D11InputLayout> curInputLayout_;
	ComPtr<ID3D11VertexShader> curVS_;
	ComPtr<ID3D11PixelShader> curPS_;
	D3D11_PRIMITIVE_TOPOLOGY curTopology_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

	ComPtr<ID3D11Buffer> nextVertexBuffer_;
	UINT nextVertexBufferOffset_ = 0;

	InvalidationCallback invalidationCallback_ = nullptr;
	void *invalidationUser_ = nullptr;

	// Dynamic state
	float blendFactor_[4]{};
	bool blendFactorDirty_ = false;
	uint8_t stencilRef_ = 0;
	uint8_t stencilWriteMask_ = 0xFF;
	uint8_t stencilCompareMask_ = 0xFF;

	bool stencilDirty_ = true;

	// Temporaries
	bool ReadColorDelayed(D3D11Framebuffer *fb, int x, int y, int w, int h, DataFormat format, void *pixels, int stride);
	ComPtr<ID3D11Texture2D> packTexture_;
	ComPtr<ID3D11Buffer> upBuffer_;

	// System info
	D3D_FEATURE_LEVEL featureLevel_;
	std::string adapterDesc_;

};

static draw_ops_t d3d11_ops;

D3D11DrawContext::D3D11DrawContext(ComPtr<ID3D11Device> device, ComPtr<ID3D11DeviceContext> deviceContext, ComPtr<ID3D11Device1> device1, ComPtr<ID3D11DeviceContext1> deviceContext1, ComPtr<IDXGISwapChain> swapChain, D3D_FEATURE_LEVEL featureLevel, HWND hWnd)
	: DrawContext(), hWnd_(hWnd),
		device_(device),
		context_(deviceContext),
		device1_(device1),
		context1_(deviceContext1),
		featureLevel_(featureLevel),
		swapChain_(swapChain) {
	DrawContextOps<D3D11DrawContext>::Fill(&d3d11_ops);
	ops = &d3d11_ops;

	caps.fragmentShaderFullPrecisionFloat = true;

	switch (featureLevel_) {
	case D3D_FEATURE_LEVEL_11_1:
	case D3D_FEATURE_LEVEL_11_0:
		caps.maxTextureSize = 16384;
		break;
	case D3D_FEATURE_LEVEL_10_1:
	case D3D_FEATURE_LEVEL_10_0:
		caps.maxTextureSize = 8192;
		break;
	case D3D_FEATURE_LEVEL_9_3:
		caps.maxTextureSize = 4096;
		break;
	case D3D_FEATURE_LEVEL_9_2:
	case D3D_FEATURE_LEVEL_9_1:
	default:
		caps.maxTextureSize = 2048;
		break;
	}

	// Seems like a fair approximation...
	caps.dualSourceBlend = featureLevel_ >= D3D_FEATURE_LEVEL_10_0;
	caps.depthClampSupported = featureLevel_ >= D3D_FEATURE_LEVEL_10_0;
	// SV_ClipDistance# seems to be 10+.
	if (featureLevel_ >= D3D_FEATURE_LEVEL_10_0) {
		caps.maxClipDistances = 8;
		caps.maxCullDistances = 8;
	}

	caps.framebufferBlitSupported = false;
	caps.framebufferCopySupported = true;
	caps.framebufferDepthBlitSupported = false;
	caps.framebufferStencilBlitSupported = false;
	caps.framebufferSeparateDepthCopySupported = false;  // Though could be emulated with a draw.
	caps.preferredDepthBufferFormat = DATA_FORMAT_D24_S8;
	caps.textureDepthSupported = true;
	caps.texture3DSupported = true;
	caps.anisoSupported = true;
	caps.fragmentShaderDepthWriteSupported = true;
	caps.fragmentShaderStencilWriteSupported = false;
	caps.blendMinMaxSupported = true;
	caps.multiSampleLevelsMask = 1;   // More could be supported with some work.
	caps.samplerLodControl = true;

	caps.provokingVertexLast = false;  // D3D has it first, unfortunately. (and no way to change it).

	D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
	HRESULT result = device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options));
	if (SUCCEEDED(result)) {
		if (options.OutputMergerLogicOp) {
			// Actually, need to check that the format supports logic ops as well.
			// Which normal UNORM formats don't seem to do in D3D11. So meh. We can't enable logicOp support.
			// caps.logicOpSupported = true;
		}
	}

	ComPtr<IDXGIDevice> dxgiDevice;
	ComPtr<IDXGIAdapter> adapter;
	HRESULT hr = device_.As(&dxgiDevice);
	if (SUCCEEDED(hr)) {
		hr = dxgiDevice->GetAdapter(&adapter);
		if (SUCCEEDED(hr)) {
			DXGI_ADAPTER_DESC desc;
			adapter->GetDesc(&desc);
			char name[sizeof(desc.Description) / sizeof(wchar_t) * 3 + 1];
			char *description = utf16_to_utf8_string_buf_or_alloc(desc.Description, name, sizeof(name));
			adapterDesc_ = description ? description : "";
			if (description != name)
				free(description);
			switch (desc.VendorId) {
			case 0x10DE: caps.vendor = DRAW_VENDOR_NVIDIA; break;
			case 0x1002:
			case 0x1022: caps.vendor = DRAW_VENDOR_AMD; break;
			case 0x163C:
			case 0x8086:
			case 0x8087: caps.vendor = DRAW_VENDOR_INTEL; break;
			// TODO: There are Windows ARM devices that could have Qualcomm here too.
			// Not sure where I'll find the vendor codes for those though...
			default:
				caps.vendor = DRAW_VENDOR_UNKNOWN;
			}
		}
	}

	// Temp texture for read-back of small images. Custom textures are created on demand for larger ones.
	// TODO: Should really benchmark if this extra complexity has any benefit.
	D3D11_TEXTURE2D_DESC packDesc{};
	packDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	packDesc.BindFlags = 0;
	packDesc.Width = 512;
	packDesc.Height = 512;
	packDesc.ArraySize = 1;
	packDesc.MipLevels = 1;
	packDesc.Usage = D3D11_USAGE_STAGING;
	packDesc.SampleDesc.Count = 1;
	packDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	hr = device_->CreateTexture2D(&packDesc, nullptr, &packTexture_);

	shader_language_init(&shaderLanguageDesc, HLSL_D3D11);

	const size_t UP_MAX_BYTES = 65536 * 24;

	D3D11_BUFFER_DESC upDesc{};
	upDesc.ByteWidth = (UINT)UP_MAX_BYTES;
	upDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	upDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	upDesc.Usage = D3D11_USAGE_DYNAMIC;
	device_->CreateBuffer(&upDesc, nullptr, &upBuffer_);
}

D3D11DrawContext::~D3D11DrawContext() {
	draw_destroy_presets(this);


	// Release references.
	ID3D11RenderTargetView *view = nullptr;
	context_->OMSetRenderTargets(1, &view, nullptr);
	ID3D11ShaderResourceView *srv[2]{};
	context_->PSSetShaderResources(0, 2, srv);
}

void D3D11DrawContext::HandleEvent(DrawEvent ev, int width, int height, void *param1, void *param2) {
	switch (ev) {
	case DRAW_EVENT_LOST_BACKBUFFER: {
		if (curRenderTargetView_.Get() == bbRenderTargetView_ || curDepthStencilView_ == bbDepthStencilView_) {
			ID3D11RenderTargetView *view = nullptr;
			context_->OMSetRenderTargets(1, &view, nullptr);
			curRenderTargetView_.Reset();
			curDepthStencilView_.Reset();
		}
		bbDepthStencilView_.Reset();
		bbDepthStencilTex_.Reset();
		bbRenderTargetView_ = nullptr;
		bbRenderTargetTex_ = nullptr;
		curRTWidth_ = 0;
		curRTHeight_ = 0;
		break;
	}
	case DRAW_EVENT_GOT_BACKBUFFER: {
		// Bound only if the one it replaces was: the frame binds the backbuffer when it draws
		// to it, and Present() leaves nothing bound. A backbuffer of the same size keeps the
		// depth buffer, as libretro hands over a new one every frame when it rotates several.
		bool wasBound = bbRenderTargetView_ && curRenderTargetView_.Get() == bbRenderTargetView_;
		bool keepDepth = bbDepthStencilView_ && bbWidth_ == width && bbHeight_ == height;
		bbRenderTargetView_ = (ID3D11RenderTargetView *)param1;
		bbRenderTargetTex_ = (ID3D11Texture2D *)param2;
		bbWidth_ = width;
		bbHeight_ = height;

		if (!keepDepth) {
			CreateBackbufferDepth(width, height);
		}
		if (wasBound) {
			context_->OMSetRenderTargets(1, &bbRenderTargetView_, bbDepthStencilView_.Get());
			curRenderTargetView_ = bbRenderTargetView_;
			curDepthStencilView_ = bbDepthStencilView_;
			curRTWidth_ = width;
			curRTHeight_ = height;
		}
		break;
	}
	case DRAW_EVENT_LOST_DEVICE:
	case DRAW_EVENT_GOT_DEVICE:
	case DRAW_EVENT_RESIZED:
	case DRAW_EVENT_PRESENTED:
		break;
	}
}

void D3D11DrawContext::CreateBackbufferDepth(int width, int height) {
	// Create matching depth stencil texture. This is not really needed for PPSSPP though,
	// and probably not for most other renderers either as you're usually rendering to other render targets and
	// then blitting them with a shader to the screen.
	D3D11_TEXTURE2D_DESC descDepth{};
	descDepth.Width = width;
	descDepth.Height = height;
	descDepth.MipLevels = 1;
	descDepth.ArraySize = 1;
	descDepth.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
	descDepth.SampleDesc.Count = 1;
	descDepth.SampleDesc.Quality = 0;
	descDepth.Usage = D3D11_USAGE_DEFAULT;
	descDepth.BindFlags = D3D11_BIND_DEPTH_STENCIL;
	descDepth.CPUAccessFlags = 0;
	descDepth.MiscFlags = 0;
	HRESULT hr = device_->CreateTexture2D(&descDepth, nullptr, &bbDepthStencilTex_);

	// Create the depth stencil view
	D3D11_DEPTH_STENCIL_VIEW_DESC descDSV{};
	descDSV.Format = descDepth.Format;
	descDSV.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
	descDSV.Texture2D.MipSlice = 0;
	hr = device_->CreateDepthStencilView(bbDepthStencilTex_.Get(), &descDSV, &bbDepthStencilView_);
}

void D3D11DrawContext::EndFrame() {
	// Fake a submit time.
	curPipeline_ = nullptr;
}

void D3D11DrawContext::Present() {
	// The libretro frontend owns its device's presentation and latency policy.
	if (swapChain_)
		swapChain_->Present(0, 0);
	curRenderTargetView_.Reset();
	curDepthStencilView_.Reset();
	frameCount++;
}

void D3D11DrawContext::SetViewport(const DrawViewport &viewport) {
	D3D11_VIEWPORT vp;
	vp.TopLeftX = viewport.TopLeftX;
	vp.TopLeftY = viewport.TopLeftY;
	vp.Width = viewport.Width;
	vp.Height = viewport.Height;
	vp.MinDepth = viewport.MinDepth;
	vp.MaxDepth = viewport.MaxDepth;
	context_->RSSetViewports(1, &vp);
}

void D3D11DrawContext::SetScissorRect(int left, int top, int width, int height) {
	D3D11_RECT rc{ (LONG)left, (LONG)top, (LONG)(left + width), (LONG)(top + height) };
	context_->RSSetScissorRects(1, &rc);
}

static const D3D11_COMPARISON_FUNC compareToD3D11[] = {
	D3D11_COMPARISON_NEVER,
	D3D11_COMPARISON_LESS,
	D3D11_COMPARISON_EQUAL,
	D3D11_COMPARISON_LESS_EQUAL,
	D3D11_COMPARISON_GREATER,
	D3D11_COMPARISON_NOT_EQUAL,
	D3D11_COMPARISON_GREATER_EQUAL,
	D3D11_COMPARISON_ALWAYS
};

static const D3D11_STENCIL_OP stencilOpToD3D11[] = {
	D3D11_STENCIL_OP_KEEP,
	D3D11_STENCIL_OP_ZERO,
	D3D11_STENCIL_OP_REPLACE,
	D3D11_STENCIL_OP_INCR_SAT,
	D3D11_STENCIL_OP_DECR_SAT,
	D3D11_STENCIL_OP_INVERT,
	D3D11_STENCIL_OP_INCR,
	D3D11_STENCIL_OP_DECR,
};

static DXGI_FORMAT dataFormatToD3D11(DataFormat format) {
	switch (format) {
	case DATA_FORMAT_R32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
	case DATA_FORMAT_R32G32_FLOAT: return DXGI_FORMAT_R32G32_FLOAT;
	case DATA_FORMAT_R32G32B32_FLOAT: return DXGI_FORMAT_R32G32B32_FLOAT;
	case DATA_FORMAT_R32G32B32A32_FLOAT: return DXGI_FORMAT_R32G32B32A32_FLOAT;
	case DATA_FORMAT_A4R4G4B4_UNORM_PACK16: return DXGI_FORMAT_B4G4R4A4_UNORM;
	case DATA_FORMAT_A1R5G5B5_UNORM_PACK16: return DXGI_FORMAT_B5G5R5A1_UNORM;
	case DATA_FORMAT_R5G6B5_UNORM_PACK16: return DXGI_FORMAT_B5G6R5_UNORM;
	case DATA_FORMAT_R8G8B8A8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DATA_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	case DATA_FORMAT_B8G8R8A8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DATA_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
	case DATA_FORMAT_R16_UNORM: return DXGI_FORMAT_R16_UNORM;
	case DATA_FORMAT_R16_FLOAT: return DXGI_FORMAT_R16_FLOAT;
	case DATA_FORMAT_R16G16_FLOAT: return DXGI_FORMAT_R16G16_FLOAT;
	case DATA_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
	case DATA_FORMAT_D24_S8: return DXGI_FORMAT_D24_UNORM_S8_UINT;
	case DATA_FORMAT_D16: return DXGI_FORMAT_D16_UNORM;
	case DATA_FORMAT_D32F: return DXGI_FORMAT_D32_FLOAT;
	case DATA_FORMAT_D32F_S8: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK: return DXGI_FORMAT_BC1_UNORM;
	case DATA_FORMAT_BC2_UNORM_BLOCK: return DXGI_FORMAT_BC2_UNORM;
	case DATA_FORMAT_BC3_UNORM_BLOCK: return DXGI_FORMAT_BC3_UNORM;
	case DATA_FORMAT_BC4_UNORM_BLOCK: return DXGI_FORMAT_BC4_UNORM;
	case DATA_FORMAT_BC5_UNORM_BLOCK: return DXGI_FORMAT_BC5_UNORM;
	case DATA_FORMAT_BC7_UNORM_BLOCK: return DXGI_FORMAT_BC7_UNORM;
	default:
		return DXGI_FORMAT_UNKNOWN;
	}
}

static D3D11_PRIMITIVE_TOPOLOGY primToD3D11[] = {
	D3D11_PRIMITIVE_TOPOLOGY_POINTLIST,
	D3D11_PRIMITIVE_TOPOLOGY_LINELIST,
	D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP,
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP,
	D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED,
	// Tesselation shader only
	D3D11_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST,   // ???
	// These are for geometry shaders only.
	D3D11_PRIMITIVE_TOPOLOGY_LINELIST_ADJ,
	D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ,
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ,
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ,
};

inline void CopyStencilSide(D3D11_DEPTH_STENCILOP_DESC &side, const StencilSetup &input) {
	side.StencilFunc = compareToD3D11[(int)input.compareOp];
	side.StencilDepthFailOp = stencilOpToD3D11[(int)input.depthFailOp];
	side.StencilFailOp = stencilOpToD3D11[(int)input.failOp];
	side.StencilPassOp = stencilOpToD3D11[(int)input.passOp];
}

static const D3D11_BLEND_OP blendOpToD3D11[] = {
	D3D11_BLEND_OP_ADD,
	D3D11_BLEND_OP_SUBTRACT,
	D3D11_BLEND_OP_REV_SUBTRACT,
	D3D11_BLEND_OP_MIN,
	D3D11_BLEND_OP_MAX,
};

static const D3D11_BLEND blendToD3D11[] = {
	D3D11_BLEND_ZERO,
	D3D11_BLEND_ONE,
	D3D11_BLEND_SRC_COLOR,
	D3D11_BLEND_INV_SRC_COLOR,
	D3D11_BLEND_DEST_COLOR,
	D3D11_BLEND_INV_DEST_COLOR,
	D3D11_BLEND_SRC_ALPHA,
	D3D11_BLEND_INV_SRC_ALPHA,
	D3D11_BLEND_DEST_ALPHA,
	D3D11_BLEND_INV_DEST_ALPHA,
	D3D11_BLEND_BLEND_FACTOR,
	D3D11_BLEND_INV_BLEND_FACTOR,
	D3D11_BLEND_BLEND_FACTOR,
	D3D11_BLEND_INV_BLEND_FACTOR,
	D3D11_BLEND_SRC1_COLOR,
	D3D11_BLEND_INV_SRC1_COLOR,
	D3D11_BLEND_SRC1_ALPHA,
	D3D11_BLEND_INV_SRC1_ALPHA,
};

struct D3D11BlendState : DrawClass<D3D11BlendState, StateObject> {
	~D3D11BlendState() {
	}
	ComPtr<ID3D11BlendState> bs;
	float blendFactor[4];
};

HRESULT D3D11DrawContext::GetCachedDepthStencilState(const D3D11DepthStencilState *state, uint8_t stencilWriteMask, uint8_t stencilCompareMask,
ID3D11DepthStencilState **ppDepthStencilState) {
	const DepthStencilStateDesc &d = state->desc;
	const u64 key = (u64)d.depthTestEnabled | (u64)d.depthWriteEnabled << 1 | (u64)d.stencilEnabled << 2 | (u64)d.depthCompare << 3
		| (u64)d.stencil.failOp << 6 | (u64)d.stencil.passOp << 9 | (u64)d.stencil.depthFailOp << 12 | (u64)d.stencil.compareOp << 15
		| (u64)stencilWriteMask << 18 | (u64)stencilCompareMask << 26;

	auto findResult = depthStencilCache_.find(key);

	if (findResult != depthStencilCache_.end()) {
		findResult->second->AddRef();
		*ppDepthStencilState = findResult->second.Get();
		return S_OK;
	}

	// OK, create and insert.
	D3D11_DEPTH_STENCIL_DESC d3ddesc{};
	d3ddesc.DepthEnable = state->desc.depthTestEnabled;
	d3ddesc.DepthWriteMask = state->desc.depthWriteEnabled ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
	d3ddesc.DepthFunc = compareToD3D11[(int)state->desc.depthCompare];
	d3ddesc.StencilEnable = state->desc.stencilEnabled;
	d3ddesc.StencilReadMask = stencilCompareMask;
	d3ddesc.StencilWriteMask = stencilWriteMask;
	if (d3ddesc.StencilEnable) {
		CopyStencilSide(d3ddesc.FrontFace, state->desc.stencil);
		CopyStencilSide(d3ddesc.BackFace, state->desc.stencil);
	}

	HRESULT hr = device_->CreateDepthStencilState(&d3ddesc, ppDepthStencilState);
	if (SUCCEEDED(hr)) {
		depthStencilCache_[key] = *ppDepthStencilState;
	}
	return hr;
}

D3D11DepthStencilState *D3D11DrawContext::CreateDepthStencilState(const DepthStencilStateDesc &desc) {
	D3D11DepthStencilState *dss = new D3D11DepthStencilState();
	dss->desc = desc;
	return dss;
}

D3D11BlendState *D3D11DrawContext::CreateBlendState(const BlendStateDesc &desc) {
	D3D11BlendState *bs = new D3D11BlendState();
	D3D11_BLEND_DESC d3ddesc{};
	d3ddesc.AlphaToCoverageEnable = FALSE;
	d3ddesc.IndependentBlendEnable = FALSE;
	d3ddesc.RenderTarget[0].BlendEnable = desc.enabled;
	d3ddesc.RenderTarget[0].RenderTargetWriteMask = desc.colorMask;
	d3ddesc.RenderTarget[0].BlendOp = blendOpToD3D11[(int)desc.eqCol];
	d3ddesc.RenderTarget[0].BlendOpAlpha = blendOpToD3D11[(int)desc.eqAlpha];
	d3ddesc.RenderTarget[0].SrcBlend = blendToD3D11[(int)desc.srcCol];
	d3ddesc.RenderTarget[0].SrcBlendAlpha = blendToD3D11[(int)desc.srcAlpha];
	d3ddesc.RenderTarget[0].DestBlend = blendToD3D11[(int)desc.dstCol];
	d3ddesc.RenderTarget[0].DestBlendAlpha = blendToD3D11[(int)desc.dstAlpha];
	if (SUCCEEDED(device_->CreateBlendState(&d3ddesc, &bs->bs)))
		return bs;
	delete bs;
	return nullptr;
}

struct D3D11RasterState : DrawClass<D3D11RasterState, StateObject> {
	~D3D11RasterState() {
	}
	ComPtr<ID3D11RasterizerState> rs;
};

D3D11RasterState *D3D11DrawContext::CreateRasterState() {
	D3D11RasterState *rs = new D3D11RasterState();
	D3D11_RASTERIZER_DESC d3ddesc{};
	d3ddesc.FillMode = D3D11_FILL_SOLID;
	d3ddesc.CullMode = D3D11_CULL_NONE;
	d3ddesc.FrontCounterClockwise = TRUE;
	d3ddesc.ScissorEnable = true;  // We always run with scissor enabled
	d3ddesc.DepthClipEnable = true;
	if (SUCCEEDED(device_->CreateRasterizerState(&d3ddesc, &rs->rs)))
		return rs;
	delete rs;
	return nullptr;
}

struct D3D11SamplerState : DrawClass<D3D11SamplerState, DrawSampler> {
	~D3D11SamplerState() {
	}
	ComPtr<ID3D11SamplerState> ss;
};

static const D3D11_TEXTURE_ADDRESS_MODE taddrToD3D11[] = {
	D3D11_TEXTURE_ADDRESS_WRAP,
	D3D11_TEXTURE_ADDRESS_MIRROR,
	D3D11_TEXTURE_ADDRESS_CLAMP,
	D3D11_TEXTURE_ADDRESS_BORDER,
};

DrawSampler *D3D11DrawContext::CreateSamplerState(const SamplerStateDesc &desc) {
	D3D11SamplerState *ss = new D3D11SamplerState();
	D3D11_SAMPLER_DESC d3ddesc{};
	d3ddesc.AddressU = taddrToD3D11[(int)desc.wrapU];
	d3ddesc.AddressV = taddrToD3D11[(int)desc.wrapV];
	d3ddesc.AddressW = taddrToD3D11[(int)desc.wrapW];
	// TODO: Needs improvement
	d3ddesc.Filter = desc.magFilter == DRAW_FILTER_LINEAR ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
	d3ddesc.MaxAnisotropy = 1.0f; // (UINT)desc.maxAniso;
	d3ddesc.MinLOD = -FLT_MAX;
	d3ddesc.MaxLOD = FLT_MAX;
	d3ddesc.ComparisonFunc = compareToD3D11[(int)desc.shadowCompareFunc];
	for (int i = 0; i < 4; i++) {
		d3ddesc.BorderColor[i] = 1.0f;
	}
	if (SUCCEEDED(device_->CreateSamplerState(&d3ddesc, &ss->ss)))
		return ss;
	delete ss;
	return nullptr;
}

// Input layout creation is delayed to pipeline creation, as we need the vertex shader bytecode.
struct D3D11InputLayout : DrawClass<D3D11InputLayout, StateObject> {
	D3D11InputLayout() {}
	std::vector<D3D11_INPUT_ELEMENT_DESC> elements;
	UINT stride;  // type to match function parameter
};

const char *semanticToD3D11(int semantic, UINT *index) {
	*index = 0;
	switch (semantic) {
	case SEM_POSITION: return "POSITION";
	case SEM_COLOR0: *index = 0; return "COLOR";
	case SEM_COLOR1: *index = 1; return "COLOR";
	case SEM_TEXCOORD0: *index = 0; return "TEXCOORD";
	case SEM_TEXCOORD1: *index = 1; return "TEXCOORD";
	case SEM_NORMAL: return "NORMAL";
	case SEM_TANGENT: return "TANGENT";
	case SEM_BINORMAL: return "BINORMAL"; // really BITANGENT
	default: return "UNKNOWN";
	}
}

D3D11InputLayout *D3D11DrawContext::CreateInputLayout(const InputLayoutDesc &desc) {
	D3D11InputLayout *inputLayout = new D3D11InputLayout();

	// Translate to D3D11 elements;
	for (int i = 0; i < desc.numAttributes; i++) {
		D3D11_INPUT_ELEMENT_DESC el;
		el.AlignedByteOffset = desc.attributes[i].offset;
		el.Format = dataFormatToD3D11(desc.attributes[i].format);
		el.InstanceDataStepRate = 0;
		el.InputSlot = 0;
		el.SemanticName = semanticToD3D11(desc.attributes[i].location, &el.SemanticIndex);
		el.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
		inputLayout->elements.push_back(el);
	}
	inputLayout->stride = desc.stride;
	return inputLayout;
}

struct D3D11ShaderModule : DrawClass<D3D11ShaderModule, DrawShader> {
	D3D11ShaderModule(std::string_view tag) : tag_(tag) { }
	~D3D11ShaderModule() {
	}

	std::vector<uint8_t> byteCode_;
	std::string tag_;

	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
};

struct D3D11Pipeline : DrawClass<D3D11Pipeline, DrawPipeline> {
	AutoRef<D3D11InputLayout> input;
	ComPtr<ID3D11InputLayout> il;
	AutoRef<D3D11BlendState> blend;
	AutoRef<D3D11RasterState> raster;

	// Combined with dynamic state to key into cached D3D11DepthStencilState, to emulate dynamic parameters.
	AutoRef<D3D11DepthStencilState> depthStencil;

	ComPtr<ID3D11VertexShader> vs;
	ComPtr<ID3D11PixelShader> ps;
	D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

	size_t dynamicUniformsSize = 0;
	ComPtr<ID3D11Buffer> dynamicUniforms;
};

struct D3D11Texture : DrawClass<D3D11Texture, DrawTexture> {
	D3D11Texture(const TextureDesc &desc) {
		width = desc.width;
		height = desc.height;
		depth = desc.depth;
		format = desc.format;
		mipLevels_ = desc.mipLevels;
	}
	~D3D11Texture() {
	}

	bool Create(ID3D11DeviceContext *context, ID3D11Device *device, const TextureDesc &desc, bool generateMips);

	bool CreateStagingTexture(ID3D11Device *device);
	void UpdateTextureLevels(ID3D11DeviceContext *context, ID3D11Device *device, DrawTexture *texture, const uint8_t *const *data, TextureCallback initDataCallback, void *user, int numLevels);

	ID3D11ShaderResourceView *View() { return view_.Get(); }

private:
	bool FillLevel(ID3D11DeviceContext *context, int level, int w, int h, int d, const uint8_t *const *data, TextureCallback initDataCallback, void *user);

	ComPtr<ID3D11Texture2D> tex_;
	ComPtr<ID3D11Texture2D> stagingTex_;
	ComPtr<ID3D11ShaderResourceView> view_;
	int mipLevels_ = 0;
};

bool D3D11Texture::FillLevel(ID3D11DeviceContext *context, int level, int w, int h, int d, const uint8_t *const *data, TextureCallback initDataCallback, void *user) {
	D3D11_MAPPED_SUBRESOURCE mapped;
	HRESULT hr = context->Map(stagingTex_.Get(), level, D3D11_MAP_WRITE, 0, &mapped);
	if (!SUCCEEDED(hr)) {
		tex_.Reset();
		return false;
	}

	if (!initDataCallback || !initDataCallback(user, (uint8_t *)mapped.pData, data[level], w, h, d, mapped.RowPitch, mapped.DepthPitch)) {
		for (int s = 0; s < d; ++s) {
			for (int y = 0; y < h; ++y) {
				void *dest = (uint8_t *)mapped.pData + mapped.DepthPitch * s + mapped.RowPitch * y;
				uint32_t byteStride = w * (uint32_t)DataFormatSizeInBytes(format);
				const void *src = data[level] + byteStride * (y + h * s);
				memcpy(dest, src, byteStride);
			}
		}
	}
	context->Unmap(stagingTex_.Get(), level);
	return true;
}

bool D3D11Texture::CreateStagingTexture(ID3D11Device *device) {
	if (stagingTex_)
		return true;
	D3D11_TEXTURE2D_DESC descColor{};
	descColor.Width = width;
	descColor.Height = height;
	descColor.MipLevels = mipLevels_;
	descColor.ArraySize = 1;
	descColor.Format = dataFormatToD3D11(format);
	descColor.SampleDesc.Count = 1;
	descColor.SampleDesc.Quality = 0;
	descColor.Usage = D3D11_USAGE_STAGING;
	descColor.BindFlags = 0;
	descColor.MiscFlags = 0;
	descColor.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

	return SUCCEEDED(device->CreateTexture2D(&descColor, nullptr, &stagingTex_));
}

bool D3D11Texture::Create(ID3D11DeviceContext *context, ID3D11Device *device, const TextureDesc &desc, bool generateMips) {
	D3D11_TEXTURE2D_DESC descColor{};
	descColor.Width = desc.width;
	descColor.Height = desc.height;
	descColor.MipLevels = desc.mipLevels;
	descColor.ArraySize = 1;
	descColor.Format = dataFormatToD3D11(desc.format);
	descColor.SampleDesc.Count = 1;
	descColor.SampleDesc.Quality = 0;
	descColor.Usage = D3D11_USAGE_DEFAULT;
	descColor.BindFlags = generateMips ? (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET) : D3D11_BIND_SHADER_RESOURCE;
	descColor.MiscFlags = generateMips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
	descColor.CPUAccessFlags = 0;

	D3D11_SUBRESOURCE_DATA *initDataParam = nullptr;
	D3D11_SUBRESOURCE_DATA initData[12]{};
	if (desc.numInitData && !generateMips && !desc.initDataCallback) {
		int w = desc.width;
		int h = desc.height;
		int d = desc.depth;
		for (int i = 0; i < desc.numInitData; i++) {
			uint32_t byteStride = w * (uint32_t)DataFormatSizeInBytes(desc.format);
			initData[i].pSysMem = desc.initData[i];
			initData[i].SysMemPitch = (UINT)byteStride;
			initData[i].SysMemSlicePitch = (UINT)(h * byteStride);
			w = (w + 1) / 2;
			h = (h + 1) / 2;
			d = (d + 1) / 2;
		}
		initDataParam = initData;
	}

	HRESULT hr = device->CreateTexture2D(&descColor, initDataParam, &tex_);
	if (!SUCCEEDED(hr)) {
		tex_ = nullptr;
		return false;
	}
	hr = device->CreateShaderResourceView(tex_.Get(), nullptr, &view_);
	if (!SUCCEEDED(hr)) {
		return false;
	}

	if (desc.initDataCallback)
		UpdateTextureLevels(context, device, this, desc.initData, desc.initDataCallback, desc.initDataUser, desc.numInitData);
	if (generateMips && desc.numInitData >= 1) {
		uint32_t byteStride = desc.width * (uint32_t)DataFormatSizeInBytes(desc.format);
		context->UpdateSubresource(tex_.Get(), 0, nullptr, desc.initData[0], byteStride, 0);
		context->GenerateMips(view_.Get());
	}
	return true;
}

void D3D11Texture::UpdateTextureLevels(ID3D11DeviceContext *context, ID3D11Device *device, DrawTexture *texture, const uint8_t * const*data, TextureCallback initDataCallback, void *user, int numLevels) {
	if (!CreateStagingTexture(device)) {
		return;
	}

	int w = width;
	int h = height;
	int d = depth;
	for (int i = 0; i < numLevels; i++) {
		if (!FillLevel(context, i, w, h, d, data, initDataCallback, user)) {
			break;
		}

		w = (w + 1) / 2;
		h = (h + 1) / 2;
		d = (d + 1) / 2;
	}

	context->CopyResource(tex_.Get(), stagingTex_.Get());
	stagingTex_.Reset();
}

DrawTexture *D3D11DrawContext::CreateTexture(const TextureDesc &desc) {
	if (!(GetDataFormatSupport(desc.format) & FMT_TEXTURE)) {
		// D3D11 does not support this format as a texture format.
		return nullptr;
	}

	D3D11Texture *tex = new D3D11Texture(desc);
	bool generateMips = desc.generateMips;
	if (desc.generateMips && !(GetDataFormatSupport(desc.format) & FMT_AUTOGEN_MIPS)) {
		// D3D11 does not support autogenerating mipmaps for this format.
		generateMips = false;
	}
	if (!tex->Create(context_.Get(), device_.Get(), desc, generateMips)) {
		tex->Release();
		return nullptr;
	}

	return tex;
}

void D3D11DrawContext::UpdateTextureLevels(DrawTexture *texture, const uint8_t *const *data, TextureCallback initDataCallback, void *user, int numLevels) {
	D3D11Texture *tex = (D3D11Texture *)texture;
	tex->UpdateTextureLevels(context_.Get(), device_.Get(), texture, data, initDataCallback, user, numLevels);
}

DrawShader *D3D11DrawContext::CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t dataSize, const char *tag) {
	if (language != ShaderLanguage::HLSL_D3D11) {
		ERROR_LOG(Log::G3D, "Unsupported shader language");
		return nullptr;
	}

	const char *vertexModel = "vs_4_0";
	const char *fragmentModel = "ps_4_0";
	if (featureLevel_ <= D3D_FEATURE_LEVEL_9_3) {
		vertexModel = "vs_4_0_level_9_1";
		fragmentModel = "ps_4_0_level_9_1";
	}

	std::string compiled;
	std::string errors;
	const char *target = nullptr;
	switch (stage) {
	case SHADER_STAGE_FRAGMENT: target = fragmentModel; break;
	case SHADER_STAGE_VERTEX: target = vertexModel; break;
	case SHADER_STAGE_COMPUTE:
	default:
		ERROR_LOG(Log::G3D, "Unsupported shader stage %d", (int)stage);
		return nullptr;
	}
	if (!target) {
		return nullptr;
	}

	ComPtr<ID3DBlob> compiledCode;
	ComPtr<ID3DBlob> errorMsgs;
	int flags = D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY;
	HRESULT result = ptr_D3DCompile(data, dataSize, nullptr, nullptr, nullptr, "main", target, flags, 0, &compiledCode, &errorMsgs);
	if (compiledCode) {
		compiled = std::string((const char *)compiledCode->GetBufferPointer(), compiledCode->GetBufferSize());
	}
	if (errorMsgs) {
		errors = std::string((const char *)errorMsgs->GetBufferPointer(), errorMsgs->GetBufferSize());
		ERROR_LOG(Log::G3D, "Failed compiling %s:", tag);
		ERROR_LOG(Log::G3D, "%s", LineNumberString(std::string((const char *)data, dataSize)).c_str());
		ERROR_LOG(Log::G3D, "%s", errors.c_str());
	}

	if (result != S_OK) {
		return nullptr;
	}

	// OK, we can now proceed
	data = (const uint8_t *)compiled.c_str();
	dataSize = compiled.size();
	D3D11ShaderModule *module = new D3D11ShaderModule(tag);
	module->stage = stage;
	module->byteCode_ = std::vector<uint8_t>(data, data + dataSize);
	switch (stage) {
	case SHADER_STAGE_VERTEX:
		result = device_->CreateVertexShader(data, dataSize, nullptr, &module->vs);
		break;
	case SHADER_STAGE_FRAGMENT:
		result = device_->CreatePixelShader(data, dataSize, nullptr, &module->ps);
		break;
	default:
		ERROR_LOG(Log::G3D, "Unsupported shader stage");
		result = S_FALSE;
		break;
	}
	if (result == S_OK) {
		return module;
	} else {
		delete module;
		return nullptr;
	}
	return nullptr;
}

DrawPipeline *D3D11DrawContext::CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag) {
	D3D11Pipeline *dPipeline = new D3D11Pipeline();
	D3D11BlendState *blend = CreateBlendState(desc.blend);
	D3D11DepthStencilState *depthStencil = CreateDepthStencilState(desc.depthStencil);
	D3D11InputLayout *input = CreateInputLayout(*desc.inputLayout);
	D3D11RasterState *raster = CreateRasterState();
	dPipeline->blend = blend;
	dPipeline->depthStencil = depthStencil;
	dPipeline->input = input;
	dPipeline->raster = raster;
	draw_drop(blend);
	draw_drop(depthStencil);
	draw_drop(input);
	draw_drop(raster);
	if (!desc.vs || !desc.fs || !dPipeline->blend || !dPipeline->raster) {
		dPipeline->Release();
		return nullptr;
	}
	dPipeline->topology = primToD3D11[(int)desc.prim];
	if (desc.uniformDesc) {
		dPipeline->dynamicUniformsSize = desc.uniformDesc->uniformBufferSize;
		D3D11_BUFFER_DESC bufdesc{};
		bufdesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		// We just round up to 16 here. If we get some garbage, that's fine.
		bufdesc.ByteWidth = ((UINT)dPipeline->dynamicUniformsSize + 15) & ~15;
		bufdesc.StructureByteStride = bufdesc.ByteWidth;
		bufdesc.Usage = D3D11_USAGE_DYNAMIC;
		bufdesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		HRESULT hr = device_->CreateBuffer(&bufdesc, nullptr, &dPipeline->dynamicUniforms);
		if (FAILED(hr)) {
			dPipeline->Release();
			return nullptr;
		}
	}

	D3D11ShaderModule *vshader = (D3D11ShaderModule *)desc.vs;
	dPipeline->vs = vshader->vs;
	dPipeline->ps = ((D3D11ShaderModule *)desc.fs)->ps;

	// Can finally create the input layout
	const std::vector<D3D11_INPUT_ELEMENT_DESC> &elements = dPipeline->input->elements;
	HRESULT hr = device_->CreateInputLayout(elements.data(), (UINT)elements.size(), vshader->byteCode_.data(), vshader->byteCode_.size(), &dPipeline->il);
	if (!SUCCEEDED(hr)) {
		ERROR_LOG(Log::G3D, "Failed to create the input layout: %08x", (unsigned)hr);
		dPipeline->Release();
		return nullptr;
	}
	return dPipeline;
}

void D3D11DrawContext::UpdateDynamicUniformBuffer(const void *ub, size_t size) {
	if (curPipeline_->dynamicUniformsSize != size) {
		ERROR_LOG(Log::G3D, "UpdateDynamicUniformBuffer: %d bytes given, the pipeline takes %d", (int)size, (int)curPipeline_->dynamicUniformsSize);
		return;
	}
	D3D11_MAPPED_SUBRESOURCE map{};
	context_->Map(curPipeline_->dynamicUniforms.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &map);
	memcpy(map.pData, ub, size);
	context_->Unmap(curPipeline_->dynamicUniforms.Get(), 0);
}

void D3D11DrawContext::Invalidate() {
	// This is a signal to forget all our state caching.
	curBlend_ = nullptr;
	curDepthStencil_ = nullptr;
	curRaster_ = nullptr;
	curPS_.Reset();
	curVS_.Reset();
	curInputLayout_.Reset();
	curTopology_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	curPipeline_= nullptr;
}

void D3D11DrawContext::BindPipeline(DrawPipeline *pipeline) {
	D3D11Pipeline *dPipeline = (D3D11Pipeline *)pipeline;
	if (curPipeline_ == dPipeline)
		return;
	curPipeline_ = dPipeline;
}

void D3D11DrawContext::ApplyCurrentState() {
	if (curBlend_ != curPipeline_->blend || blendFactorDirty_) {
		context_->OMSetBlendState(curPipeline_->blend->bs.Get(), blendFactor_, 0xFFFFFFFF);
		curBlend_ = curPipeline_->blend;
		blendFactorDirty_ = false;
	}
	if (curDepthStencil_ != curPipeline_->depthStencil || stencilDirty_) {
		ComPtr<ID3D11DepthStencilState> dss;
		GetCachedDepthStencilState(curPipeline_->depthStencil, stencilWriteMask_, stencilCompareMask_, &dss);
		context_->OMSetDepthStencilState(dss.Get(), stencilRef_);
		curDepthStencil_ = curPipeline_->depthStencil;
		stencilDirty_ = false;
	}
	if (curRaster_ != curPipeline_->raster) {
		context_->RSSetState(curPipeline_->raster->rs.Get());
		curRaster_ = curPipeline_->raster;
	}
	if (curInputLayout_ != curPipeline_->il) {
		context_->IASetInputLayout(curPipeline_->il.Get());
		curInputLayout_ = curPipeline_->il;
	}
	if (curVS_ != curPipeline_->vs) {
		context_->VSSetShader(curPipeline_->vs.Get(), nullptr, 0);
		curVS_ = curPipeline_->vs;
	}
	if (curPS_ != curPipeline_->ps) {
		context_->PSSetShader(curPipeline_->ps.Get(), nullptr, 0);
		curPS_ = curPipeline_->ps;
	}
	if (curTopology_ != curPipeline_->topology) {
		context_->IASetPrimitiveTopology(curPipeline_->topology);
		curTopology_ = curPipeline_->topology;
	}

	if (curPipeline_->input != nullptr) {
		context_->IASetVertexBuffers(0, 1, nextVertexBuffer_.GetAddressOf(), &curPipeline_->input->stride, &nextVertexBufferOffset_);
	}
	if (curPipeline_->dynamicUniforms) {
		context_->VSSetConstantBuffers(0, 1, curPipeline_->dynamicUniforms.GetAddressOf());
		context_->PSSetConstantBuffers(0, 1, curPipeline_->dynamicUniforms.GetAddressOf());
	}
}

void D3D11DrawContext::DrawUP(const void *vdata, int vertexCount) {
	int byteSize = vertexCount * curPipeline_->input->stride;

	// The old contents go: that is what a dynamic buffer is for.
	D3D11_MAPPED_SUBRESOURCE map;
	if (FAILED(context_->Map(upBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
		return;
	memcpy(map.pData, vdata, byteSize);
	context_->Unmap(upBuffer_.Get(), 0);
	nextVertexBuffer_ = upBuffer_;
	nextVertexBufferOffset_ = 0;
	ApplyCurrentState();
	context_->Draw(vertexCount, 0);
}

uint32_t D3D11DrawContext::GetDataFormatSupport(DataFormat fmt) const {
	DXGI_FORMAT giFmt = dataFormatToD3D11(fmt);
	if (giFmt == DXGI_FORMAT_UNKNOWN)
		return 0;
	UINT giSupport = 0;
	HRESULT result = device_->CheckFormatSupport(giFmt, &giSupport);
	if (FAILED(result))
		return 0;
	uint32_t support = 0;
	if (giSupport & D3D11_FORMAT_SUPPORT_TEXTURE2D)
		support |= FMT_TEXTURE;
	if (giSupport & D3D11_FORMAT_SUPPORT_RENDER_TARGET)
		support |= FMT_RENDERTARGET;
	if (giSupport & D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER)
		support |= FMT_INPUTLAYOUT;
	if (giSupport & D3D11_FORMAT_SUPPORT_DEPTH_STENCIL)
		support |= FMT_DEPTHSTENCIL;
	if (giSupport & D3D11_FORMAT_SUPPORT_MIP_AUTOGEN)
		support |= FMT_AUTOGEN_MIPS;
	return support;
}

DrawFramebuffer *D3D11DrawContext::CreateFramebuffer(const FramebufferDesc &desc) {
	HRESULT hr;
	D3D11Framebuffer *fb = new D3D11Framebuffer(desc.width, desc.height);

	// We don't (yet?) support multiview for D3D11. Not sure if there's a way to do it.
	// Texture arrays are supported but we don't have any other use cases yet.
	_dbg_assert_(desc.numLayers == 1);

	fb->colorFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
	D3D11_TEXTURE2D_DESC descColor{};
	descColor.Width = desc.width;
	descColor.Height = desc.height;
	descColor.MipLevels = 1;
	descColor.ArraySize = 1;
	descColor.Format = fb->colorFormat;
	descColor.SampleDesc.Count = 1;
	descColor.SampleDesc.Quality = 0;
	descColor.Usage = D3D11_USAGE_DEFAULT;
	descColor.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	descColor.CPUAccessFlags = 0;
	descColor.MiscFlags = 0;
	hr = device_->CreateTexture2D(&descColor, nullptr, &fb->colorTex);
	if (FAILED(hr)) {
		delete fb;
		return nullptr;
	}
	hr = device_->CreateRenderTargetView(fb->colorTex.Get(), nullptr, &fb->colorRTView);
	if (FAILED(hr)) {
		delete fb;
		return nullptr;
	}
	hr = device_->CreateShaderResourceView(fb->colorTex.Get(), nullptr, &fb->colorSRView);
	if (FAILED(hr)) {
		delete fb;
		return nullptr;
	}

	if (desc.z_stencil) {
		fb->depthStencilFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
		D3D11_TEXTURE2D_DESC descDepth{};
		descDepth.Width = desc.width;
		descDepth.Height = desc.height;
		descDepth.MipLevels = 1;
		descDepth.ArraySize = 1;
		descDepth.Format = DXGI_FORMAT_R24G8_TYPELESS;  // so we can create an R24X8 view of it.
		descDepth.SampleDesc.Count = 1;
		descDepth.SampleDesc.Quality = 0;
		descDepth.Usage = D3D11_USAGE_DEFAULT;
		descDepth.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
		descDepth.CPUAccessFlags = 0;
		descDepth.MiscFlags = 0;
		hr = device_->CreateTexture2D(&descDepth, nullptr, &fb->depthStencilTex);
		if (FAILED(hr)) {
			delete fb;
			return nullptr;
		}
		D3D11_DEPTH_STENCIL_VIEW_DESC descDSV{};
		descDSV.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
		descDSV.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
		descDSV.Texture2D.MipSlice = 0;
		hr = device_->CreateDepthStencilView(fb->depthStencilTex.Get(), &descDSV, &fb->depthStencilRTView);
		if (FAILED(hr)) {
			delete fb;
			return nullptr;
		}

		D3D11_SHADER_RESOURCE_VIEW_DESC depthViewDesc{};
		depthViewDesc.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
		depthViewDesc.Texture2D.MostDetailedMip = 0;
		depthViewDesc.Texture2D.MipLevels = 1;
		depthViewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		hr = device_->CreateShaderResourceView(fb->depthStencilTex.Get(), &depthViewDesc, &fb->depthSRView);
		if (FAILED(hr)) {
			WARN_LOG(Log::G3D, "Failed to create SRV for depth buffer.");
			fb->depthSRView = nullptr;
		}

		D3D11_SHADER_RESOURCE_VIEW_DESC depthStencilViewDesc{};
		depthStencilViewDesc.Format = DXGI_FORMAT_R24G8_TYPELESS;
		depthStencilViewDesc.Texture2D.MostDetailedMip = 0;
		depthStencilViewDesc.Texture2D.MipLevels = 1;
		depthStencilViewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		hr = device_->CreateShaderResourceView(fb->depthStencilTex.Get(), &depthViewDesc, &fb->stencilSRView);
		if (FAILED(hr)) {
			WARN_LOG(Log::G3D, "Failed to create SRV for depth+stencil buffer.");
			fb->depthSRView = nullptr;
		}
	}

	return fb;
}

void D3D11DrawContext::BindTexture(int slot, DrawTexture *texture, bool array) {
	BindNativeTexture(slot, texture ? ((D3D11Texture *)texture)->View() : nullptr);
}

void D3D11DrawContext::BindNativeTexture(int index, void *nativeTexture) {
	// Collect the resource views from the textures.
	ID3D11ShaderResourceView *view = (ID3D11ShaderResourceView *)nativeTexture;
	context_->PSSetShaderResources(index, 1, &view);
}

void D3D11DrawContext::BindSamplerState(int slot, DrawSampler *sampler) {
	ID3D11SamplerState *ss = sampler ? ((D3D11SamplerState *)sampler)->ss.Get() : nullptr;
	context_->PSSetSamplers(slot, 1, &ss);
}

void D3D11DrawContext::Clear(int mask, uint32_t colorval, float depthVal, int stencilVal) {
	if ((mask & DRAW_ASPECT_COLOR) && curRenderTargetView_) {
		float colorRGBA[4];
		Uint8x4ToFloat4(colorRGBA, colorval);
		context_->ClearRenderTargetView(curRenderTargetView_.Get(), colorRGBA);
	}
	if ((mask & (DRAW_ASPECT_DEPTH | DRAW_ASPECT_STENCIL)) && curDepthStencilView_) {
		UINT clearFlag = 0;
		if (mask & DRAW_ASPECT_DEPTH)
			clearFlag |= D3D11_CLEAR_DEPTH;
		if (mask & DRAW_ASPECT_STENCIL)
			clearFlag |= D3D11_CLEAR_STENCIL;
		context_->ClearDepthStencilView(curDepthStencilView_.Get(), clearFlag, depthVal, stencilVal);
	}
}

void D3D11DrawContext::BeginFrame() {

	context_->OMSetRenderTargets(1, curRenderTargetView_.GetAddressOf(), curDepthStencilView_.Get());

	if (curBlend_ != nullptr) {
		context_->OMSetBlendState(curBlend_->bs.Get(), blendFactor_, 0xFFFFFFFF);
	}
	if (curDepthStencil_ != nullptr) {
		ComPtr<ID3D11DepthStencilState> dss;
		GetCachedDepthStencilState(curDepthStencil_, stencilWriteMask_, stencilCompareMask_, &dss);
		context_->OMSetDepthStencilState(dss.Get(), stencilRef_);
	}
	if (curRaster_ != nullptr) {
		context_->RSSetState(curRaster_->rs.Get());
	}
	context_->IASetInputLayout(curInputLayout_.Get());
	context_->VSSetShader(curVS_.Get(), nullptr, 0);
	context_->PSSetShader(curPS_.Get(), nullptr, 0);
	if (curTopology_ != D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED) {
		context_->IASetPrimitiveTopology(curTopology_);
	}
	if (curPipeline_ != nullptr) {
		context_->IASetVertexBuffers(0, 1, nextVertexBuffer_.GetAddressOf(), &curPipeline_->input->stride, &nextVertexBufferOffset_);
		if (curPipeline_->dynamicUniforms) {
			context_->VSSetConstantBuffers(0, 1, curPipeline_->dynamicUniforms.GetAddressOf());
			context_->PSSetConstantBuffers(0, 1, curPipeline_->dynamicUniforms.GetAddressOf());
		}
	}
}

void D3D11DrawContext::CopyFramebufferImage(DrawFramebuffer *srcfb, int x, int y, DrawFramebuffer *dstfb, int dstX, int dstY, int width, int height, int aspect, const char *tag) {
	D3D11Framebuffer *src = (D3D11Framebuffer *)srcfb;
	D3D11Framebuffer *dst = (D3D11Framebuffer *)dstfb;

	ComPtr<ID3D11Texture2D> srcTex;
	ComPtr<ID3D11Texture2D> dstTex;
	switch (aspect) {
	case DRAW_ASPECT_COLOR:
		srcTex = src->colorTex;
		dstTex = dst->colorTex;
		break;
	case DRAW_ASPECT_DEPTH:
		srcTex = src->depthStencilTex;
		dstTex = dst->depthStencilTex;
		break;
	default:
		break;
	}

	if (width == src->width && width == dst->width && height == src->height && height == dst->height && x == 0 && y == 0 && dstX == 0 && dstY == 0) {
		// Don't need to specify region. This might be faster, too.
		context_->CopyResource(dstTex.Get(), srcTex.Get());
		return;
	}

	if (aspect != DRAW_ASPECT_DEPTH) {
		// Non-full copies are not supported for the depth channel.
		// Note that we need to clip the source box.
		if (x < 0) {
			width += x;  // note that x is negative
			dstX -= x;
			x = 0;
		}
		if (y < 0) {
			height += y;  // note that y is negative
			dstY -= y;
			y = 0;
		}
		if (x + width > src->width) {
			width = src->width - x;
		}
		if (y + height > src->height) {
			height = src->height - y;
		}
		D3D11_BOX srcBox{ (UINT)x, (UINT)y, 0, (UINT)(x + width), (UINT)(y + height), 1 };
		context_->CopySubresourceRegion(dstTex.Get(), 0, dstX, dstY, 0, srcTex.Get(), 0, &srcBox);
	}
}

bool D3D11DrawContext::BlitFramebuffer(DrawFramebuffer *srcfb, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dstfb, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag) {
	// Unfortunately D3D11 has no equivalent to this, gotta render a quad. Well, in some cases we can issue a copy instead.
	ERROR_LOG(Log::G3D, "BlitFramebuffer is not available on D3D11");
	return false;
}

// Only OLD_DATA_OK callers use this cache. Staging resources belong to the
// framebuffer, so a destroyed/recreated framebuffer cannot inherit old pixels.
bool D3D11DrawContext::ReadColorDelayed(D3D11Framebuffer *fb, int x, int y, int w, int h, DataFormat format, void *pixels, int stride) {
	auto &readback = fb->delayedColor;
	if (readback.width != w || readback.height != h || readback.x != x || readback.y != y) {
		readback = {};
		readback.x = x;
		readback.y = y;
		readback.width = w;
		readback.height = h;
	}
	if (!readback.staging[0]) {
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = w;
		desc.Height = h;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ComPtr<ID3D11Texture2D> staging[2];
		for (auto &texture : staging) {
			if (FAILED(device_->CreateTexture2D(&desc, nullptr, &texture))) {
				return false;
			}
		}
		readback.staging[0] = staging[0];
		readback.staging[1] = staging[1];
	}
	D3D11_BOX box{(UINT)x, (UINT)y, 0, (UINT)(x + w), (UINT)(y + h), 1};
	bool bootstrap = readback.pixels.empty();
	if (bootstrap) {
		context_->CopySubresourceRegion(readback.staging[0].Get(), 0, 0, 0, 0, fb->colorTex.Get(), 0, &box);
	}
	for (int n = 0; n < 2; ++n) {
		int slot = 0;
		if (!bootstrap) {
			if (!readback.sequence[0] && !readback.sequence[1]) {
				break;
			}
			slot = !readback.sequence[0] || (readback.sequence[1] && readback.sequence[1] < readback.sequence[0]) ? 1 : 0;
		}
		D3D11_MAPPED_SUBRESOURCE mapped{};
		HRESULT hr = context_->Map(readback.staging[slot].Get(), 0, D3D11_MAP_READ,
			bootstrap ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
		if (hr == DXGI_ERROR_WAS_STILL_DRAWING) {
			if (bootstrap) {
				return false;
			}
			break;
		}
		if (FAILED(hr)) {
			return false;
		}
		readback.pixels.resize((size_t)w * h * 4);
		for (int row = 0; row < h; ++row) {
			memcpy(readback.pixels.data() + (size_t)row * w * 4, (const uint8_t *)mapped.pData + row * mapped.RowPitch, w * 4);
		}
		context_->Unmap(readback.staging[slot].Get(), 0);
		readback.sequence[slot] = 0;
		if (bootstrap) {
			break;
		}
	}
	if (!bootstrap) {
		for (int slot = 0; slot < 2; ++slot) {
			if (!readback.sequence[slot]) {
				context_->CopySubresourceRegion(readback.staging[slot].Get(), 0, 0, 0, 0, fb->colorTex.Get(), 0, &box);
				readback.sequence[slot] = ++readback.submitted;
				break;
			}
		}
	}
	ConvertFromRGBA8888((uint8_t *)pixels, readback.pixels.data(), stride, w, w, h, format);
	return true;
}

bool D3D11DrawContext::CopyFramebufferToMemory(DrawFramebuffer *src, int channelBits, int bx, int by, int bw, int bh, DataFormat destFormat, void *pixels, int pixelStride, DrawReadback mode, const char *tag) {
	D3D11Framebuffer *fb = (D3D11Framebuffer *)src;

	if (fb) {

		// TODO: Figure out where the badness really comes from.
		if (bx + bw > fb->width) {
			bw -= (bx + bw) - fb->width;
		}
		if (by + bh > fb->height) {
			bh -= (by + bh) - fb->height;
		}
	}

	if (bh <= 0 || bw <= 0)
		return true;

	if (mode == DRAW_READBACK_OLD_DATA_OK && fb && channelBits == DRAW_ASPECT_COLOR &&
		ReadColorDelayed(fb, bx, by, bw, bh, destFormat, pixels, pixelStride)) {
		return true;
	}

	bool useGlobalPacktex = (bx + bw <= 512 && by + bh <= 512) && channelBits == DRAW_ASPECT_COLOR;

	ComPtr<ID3D11Texture2D> packTex;
	if (!useGlobalPacktex) {
		D3D11_TEXTURE2D_DESC packDesc{};
		packDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		packDesc.BindFlags = 0;
		packDesc.Width = channelBits == DRAW_ASPECT_COLOR ? bw : fb ? fb->width : bw;
		packDesc.Height = channelBits == DRAW_ASPECT_COLOR ? bh : fb ? fb->height : bh;
		packDesc.ArraySize = 1;
		packDesc.MipLevels = 1;
		packDesc.Usage = D3D11_USAGE_STAGING;
		packDesc.SampleDesc.Count = 1;
		switch (channelBits) {
		case DRAW_ASPECT_COLOR:
			packDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;  // TODO: fb->colorFormat;
			break;
		case DRAW_ASPECT_DEPTH:
		case DRAW_ASPECT_STENCIL:
			if (!fb) {
				// Not supported.
				return false;
			}
			packDesc.Format = fb->depthStencilFormat;
			break;
		default:
			break;
		}
		device_->CreateTexture2D(&packDesc, nullptr, &packTex);
	} else {
		switch (channelBits) {
		case DRAW_ASPECT_DEPTH:
		case DRAW_ASPECT_STENCIL:
			if (!fb)
				return false;
			break;
		default:
			break;
		}
		packTex = packTexture_;
	}

	if (!packTex)
		return false;

	if (!fb && !bbRenderTargetTex_) {
		return false;
	}

	D3D11_BOX srcBox{ (UINT)bx, (UINT)by, 0, (UINT)(bx + bw), (UINT)(by + bh), 1 };
	DataFormat srcFormat = DATA_FORMAT_UNDEFINED;
	switch (channelBits) {
	case DRAW_ASPECT_COLOR:
		context_->CopySubresourceRegion(packTex.Get(), 0, useGlobalPacktex ? bx : 0, useGlobalPacktex ? by : 0, 0, fb ? fb->colorTex.Get() : bbRenderTargetTex_, 0, &srcBox);
		srcFormat = DATA_FORMAT_R8G8B8A8_UNORM;
		break;
	case DRAW_ASPECT_DEPTH:
	case DRAW_ASPECT_STENCIL:
		// For depth/stencil buffers, we can't reliably copy subrectangles, so just copy the whole resource.
		context_->CopyResource(packTex.Get(), fb->depthStencilTex.Get());
		srcFormat = DATA_FORMAT_D24_S8;
		break;
	default:
		break;
	}

	// Current-data callers must wait for the copy to complete.
	D3D11_MAPPED_SUBRESOURCE map;
	HRESULT result = context_->Map(packTex.Get(), 0, D3D11_MAP_READ, 0, &map);
	if (FAILED(result)) {
		return false;
	}

	const bool offsetInStaging = useGlobalPacktex || channelBits != DRAW_ASPECT_COLOR;
	const size_t srcByteOffset = offsetInStaging ? by * map.RowPitch + bx * DataFormatSizeInBytes(srcFormat) : 0;
	const uint8_t *srcWithOffset = (const uint8_t *)map.pData + srcByteOffset;
	switch ((int)channelBits) {
	case DRAW_ASPECT_COLOR:
		// Pixel size always 4 here because we always request RGBA8888.
		ConvertFromRGBA8888((uint8_t *)pixels, srcWithOffset, pixelStride, map.RowPitch / sizeof(uint32_t), bw, bh, destFormat);
		break;
	case DRAW_ASPECT_DEPTH:
		if (srcFormat == destFormat) {
			// Can just memcpy when it matches no matter the format!
			uint8_t *dst = (uint8_t *)pixels;
			const uint8_t *src = (const uint8_t *)srcWithOffset;
			for (int y = 0; y < bh; ++y) {
				memcpy(dst, src, bw * DataFormatSizeInBytes(srcFormat));
				dst += pixelStride * DataFormatSizeInBytes(srcFormat);
				src += map.RowPitch;
			}
		} else if (destFormat == DATA_FORMAT_D32F) {
			ConvertToD32F((uint8_t *)pixels, srcWithOffset, pixelStride, map.RowPitch / sizeof(uint32_t), bw, bh, srcFormat);
		} else if (destFormat == DATA_FORMAT_D16) {
			ConvertToD16((uint8_t *)pixels, srcWithOffset, pixelStride, map.RowPitch / sizeof(uint32_t), bw, bh, srcFormat);
		} else {
		}
		break;
	case DRAW_ASPECT_STENCIL:
		if (srcFormat == destFormat) {
			// Can just memcpy when it matches no matter the format!
			uint8_t *dst = (uint8_t *)pixels;
			const uint8_t *src = (const uint8_t *)srcWithOffset;
			for (int y = 0; y < bh; ++y) {
				memcpy(dst, src, bw * DataFormatSizeInBytes(srcFormat));
				dst += pixelStride * DataFormatSizeInBytes(srcFormat);
				src += map.RowPitch;
			}
		} else if (destFormat == DATA_FORMAT_S8) {
			for (int y = 0; y < bh; y++) {
				uint8_t *destStencil = (uint8_t *)pixels + y * pixelStride;
				const uint32_t *src = (const uint32_t *)(srcWithOffset + map.RowPitch * y);
				for (int x = 0; x < bw; x++) {
					destStencil[x] = src[x] >> 24;
				}
			}
		} else {
		}
		break;
		break;
	}

	context_->Unmap(packTex.Get(), 0);

	return true;
}

void D3D11DrawContext::BindFramebufferAsRenderTarget(DrawFramebuffer *fbo, const RenderPassInfo &rp, const char *tag) {
	// TODO: deviceContext1 can actually discard.
	if (fbo) {
		D3D11Framebuffer *fb = (D3D11Framebuffer *)fbo;
		if (curRenderTargetView_ == fb->colorRTView && curDepthStencilView_ == fb->depthStencilRTView) {
			// No need to switch, but let's fallthrough to clear!
		} else {
			// It's not uncommon that the first slot happens to have the new render target bound as a texture,
			// so unbind to make the validation layers happy.
			ID3D11ShaderResourceView *empty[1] = {};
			context_->PSSetShaderResources(0, ARRAY_SIZE(empty), empty);
			context_->OMSetRenderTargets(1, fb->colorRTView.GetAddressOf(), fb->depthStencilRTView.Get());
			curRenderTargetView_ = fb->colorRTView;
			curDepthStencilView_ = fb->depthStencilRTView;
			curRTWidth_ = fb->width;
			curRTHeight_ = fb->height;
		}
		curRenderTarget_ = fb;
	} else {
		if (curRenderTargetView_.Get() == bbRenderTargetView_ && curDepthStencilView_ == bbDepthStencilView_) {
			// No need to switch, but let's fallthrough to clear!
		} else {
			context_->OMSetRenderTargets(1, &bbRenderTargetView_, bbDepthStencilView_.Get());
			curRenderTargetView_ = bbRenderTargetView_;
			curDepthStencilView_ = bbDepthStencilView_;
			curRTWidth_ = bbWidth_;
			curRTHeight_ = bbHeight_;
		}
		curRenderTarget_ = nullptr;
	}
	if (rp.color == DRAW_LOAD_CLEAR && curRenderTargetView_) {
		float cv[4]{};
		if (rp.clearColor)
			Uint8x4ToFloat4(cv, rp.clearColor);
		context_->ClearRenderTargetView(curRenderTargetView_.Get(), cv);
	}
	int mask = 0;
	if (rp.depth == DRAW_LOAD_CLEAR) {
		mask |= D3D11_CLEAR_DEPTH;
	}
	if (rp.stencil == DRAW_LOAD_CLEAR) {
		mask |= D3D11_CLEAR_STENCIL;
	}
	if (mask && curDepthStencilView_) {
		context_->ClearDepthStencilView(curDepthStencilView_.Get(), mask, rp.clearDepth, rp.clearStencil);
	}

	if (invalidationCallback_) {
		invalidationCallback_(invalidationUser_, INVALIDATE_RENDER_PASS_STATE);
	}
}

void D3D11DrawContext::BindFramebufferAsTexture(DrawFramebuffer *fbo, int binding, int channelBit, int layer) {
	_dbg_assert_(binding < MAX_BOUND_TEXTURES);
	_dbg_assert_(layer == DRAW_ALL_LAYERS || layer == 0);  // No multiple layer support on D3D
	D3D11Framebuffer *fb = (D3D11Framebuffer *)fbo;
	switch (channelBit) {
	case DRAW_ASPECT_COLOR:
		context_->PSSetShaderResources(binding, 1, fb->colorSRView.GetAddressOf());
		break;
	case DRAW_ASPECT_DEPTH:
		if (fb->depthSRView) {
			context_->PSSetShaderResources(binding, 1, fb->depthSRView.GetAddressOf());
		}
		break;
	default:
		break;
	}
}

uint64_t D3D11DrawContext::GetNativeObject(DrawNative obj, void *srcObject) {
	switch (obj) {
	case DRAW_NATIVE_DEVICE:
		return (uint64_t)(uintptr_t)device_.Get();
	case DRAW_NATIVE_CONTEXT:
		return (uint64_t)(uintptr_t)context_.Get();
	case DRAW_NATIVE_DEVICE_EX:
		return (uint64_t)(uintptr_t)device1_.Get();
	case DRAW_NATIVE_CONTEXT_EX:
		return (uint64_t)(uintptr_t)context1_.Get();
	case DRAW_NATIVE_BACKBUFFER_COLOR_TEX:
		return (uint64_t)(uintptr_t)bbRenderTargetTex_;
	case DRAW_NATIVE_BACKBUFFER_DEPTH_TEX:
		return (uint64_t)(uintptr_t)bbDepthStencilTex_.Get();
	case DRAW_NATIVE_BACKBUFFER_COLOR_VIEW:
		return (uint64_t)(uintptr_t)bbRenderTargetView_;
	case DRAW_NATIVE_BACKBUFFER_DEPTH_VIEW:
		return (uint64_t)(uintptr_t)bbDepthStencilView_.Get();
	case DRAW_NATIVE_FEATURE_LEVEL:
		return (uint64_t)(uintptr_t)featureLevel_;
	case DRAW_NATIVE_TEXTURE_VIEW:
		return (uint64_t)(((D3D11Texture *)srcObject)->View());
	default:
		return 0;
	}
}

void D3D11DrawContext::GetFramebufferDimensions(DrawFramebuffer *fbo, int *w, int *h) {
	D3D11Framebuffer *fb = (D3D11Framebuffer *)fbo;
	if (fb) {
		*w = fb->width;
		*h = fb->height;
	} else {
		*w = bbWidth_;
		*h = bbHeight_;
	}
}

DrawContext *T3DCreateD3D11Context(ComPtr<ID3D11Device> device, ComPtr<ID3D11DeviceContext> context, ComPtr<ID3D11Device1> device1, ComPtr<ID3D11DeviceContext1> context1, ComPtr<IDXGISwapChain> swapChain, D3D_FEATURE_LEVEL featureLevel, HWND hWnd) {
	return new D3D11DrawContext(device, context, device1, context1, swapChain, featureLevel, hWnd);
}
