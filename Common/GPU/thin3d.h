/* What the renderers of all backends share of the graphics APIs: framebuffers, textures and simple draws.
 * How a game itself is drawn is each backend's own.
 * MIT licensed, by Henrik Rydgard 2014. */

#pragma once

#include <stddef.h>
#include <string.h>
#include <boolean.h>
#include <retro_atomic.h>

#include "Common/CommonTypes.h"
#include "Common/GPU/DataFormat.h"
#include "Common/GPU/GPUBugs.h"
#include "Common/GPU/MiscTypes.h"
#include "Common/GPU/PresetShaders.h"
#include "Common/GPU/Shader.h"

struct video_hw_frame;

typedef enum DrawCompare {
	DRAW_CMP_NEVER,
	DRAW_CMP_LESS,
	DRAW_CMP_EQUAL,
	DRAW_CMP_LESS_EQUAL,
	DRAW_CMP_GREATER,
	DRAW_CMP_NOT_EQUAL,
	DRAW_CMP_GREATER_EQUAL,
	DRAW_CMP_ALWAYS
} DrawCompare;

typedef enum DrawLogicOp {
	DRAW_LOGIC_CLEAR,
	DRAW_LOGIC_SET,
	DRAW_LOGIC_COPY,
	DRAW_LOGIC_COPY_INVERTED,
	DRAW_LOGIC_NOOP,
	DRAW_LOGIC_INVERT,
	DRAW_LOGIC_AND,
	DRAW_LOGIC_NAND,
	DRAW_LOGIC_OR,
	DRAW_LOGIC_NOR,
	DRAW_LOGIC_XOR,
	DRAW_LOGIC_EQUIV,
	DRAW_LOGIC_AND_REVERSE,
	DRAW_LOGIC_AND_INVERTED,
	DRAW_LOGIC_OR_REVERSE,
	DRAW_LOGIC_OR_INVERTED
} DrawLogicOp;

typedef enum DrawBlendOp {
	DRAW_BLEND_OP_ADD,
	DRAW_BLEND_OP_SUBTRACT,
	DRAW_BLEND_OP_REV_SUBTRACT,
	DRAW_BLEND_OP_MIN,
	DRAW_BLEND_OP_MAX
} DrawBlendOp;

typedef enum DrawBlendFactor {
	DRAW_BLEND_ZERO,
	DRAW_BLEND_ONE,
	DRAW_BLEND_SRC_COLOR,
	DRAW_BLEND_ONE_MINUS_SRC_COLOR,
	DRAW_BLEND_DST_COLOR,
	DRAW_BLEND_ONE_MINUS_DST_COLOR,
	DRAW_BLEND_SRC_ALPHA,
	DRAW_BLEND_ONE_MINUS_SRC_ALPHA,
	DRAW_BLEND_DST_ALPHA,
	DRAW_BLEND_ONE_MINUS_DST_ALPHA,
	DRAW_BLEND_CONSTANT_COLOR,
	DRAW_BLEND_ONE_MINUS_CONSTANT_COLOR,
	DRAW_BLEND_CONSTANT_ALPHA,
	DRAW_BLEND_ONE_MINUS_CONSTANT_ALPHA,
	DRAW_BLEND_SRC1_COLOR,
	DRAW_BLEND_ONE_MINUS_SRC1_COLOR,
	DRAW_BLEND_SRC1_ALPHA,
	DRAW_BLEND_ONE_MINUS_SRC1_ALPHA
} DrawBlendFactor;

typedef enum DrawStencilOp {
	DRAW_STENCIL_KEEP,
	DRAW_STENCIL_ZERO,
	DRAW_STENCIL_REPLACE,
	DRAW_STENCIL_INCREMENT_AND_CLAMP,
	DRAW_STENCIL_DECREMENT_AND_CLAMP,
	DRAW_STENCIL_INVERT,
	DRAW_STENCIL_INCREMENT_AND_WRAP,
	DRAW_STENCIL_DECREMENT_AND_WRAP
} DrawStencilOp;

typedef enum DrawFilter {
	DRAW_FILTER_NEAREST,
	DRAW_FILTER_LINEAR
} DrawFilter;

typedef enum DrawPrimitive {
	DRAW_PRIM_POINT_LIST,
	DRAW_PRIM_LINE_LIST,
	DRAW_PRIM_LINE_STRIP,
	DRAW_PRIM_TRIANGLE_LIST,
	DRAW_PRIM_TRIANGLE_STRIP,
	DRAW_PRIM_TRIANGLE_FAN,
	DRAW_PRIM_COUNT
} DrawPrimitive;

typedef enum DrawTextureType {
	DRAW_TEX_UNKNOWN,
	DRAW_TEX_LINEAR1D,
	DRAW_TEX_LINEAR2D,
	DRAW_TEX_LINEAR3D,
	DRAW_TEX_CUBE,
	DRAW_TEX_ARRAY1D,
	DRAW_TEX_ARRAY2D
} DrawTextureType;

/* How the channels of a texture are read */
typedef enum DrawSwizzle {
	DRAW_SWIZZLE_DEFAULT,
	DRAW_SWIZZLE_R8_AS_ALPHA,
	DRAW_SWIZZLE_R8_AS_GRAYSCALE,
	DRAW_SWIZZLE_R8_AS_PREMUL_ALPHA
} DrawSwizzle;

typedef enum DrawBorderColor {
	DRAW_BORDER_DONT_CARE,
	DRAW_BORDER_TRANSPARENT_BLACK,
	DRAW_BORDER_OPAQUE_BLACK,
	DRAW_BORDER_OPAQUE_WHITE
} DrawBorderColor;

typedef enum DrawWrap {
	DRAW_WRAP_REPEAT,
	DRAW_WRAP_REPEAT_MIRROR,
	DRAW_WRAP_CLAMP_TO_EDGE,
	DRAW_WRAP_CLAMP_TO_BORDER
} DrawWrap;

enum {
	COLOR_MASK_R = 1,
	COLOR_MASK_G = 2,
	COLOR_MASK_B = 4,
	COLOR_MASK_A = 8
};

/* What a format can be used for: draw_format_support() */
enum {
	FMT_RENDERTARGET = 1,
	FMT_TEXTURE = 2,
	FMT_INPUTLAYOUT = 4,
	FMT_DEPTHSTENCIL = 8,
	FMT_AUTOGEN_MIPS = 16,
	FMT_BLIT = 32,
	FMT_STORAGE_IMAGE = 64
};

typedef enum DrawVendor {
	DRAW_VENDOR_UNKNOWN,
	DRAW_VENDOR_NVIDIA,
	DRAW_VENDOR_INTEL,
	DRAW_VENDOR_AMD,
	DRAW_VENDOR_ARM,       /* Mali */
	DRAW_VENDOR_QUALCOMM,
	DRAW_VENDOR_IMGTEC,    /* PowerVR */
	DRAW_VENDOR_BROADCOM,  /* Raspberry Pi */
	DRAW_VENDOR_VIVANTE,
	DRAW_VENDOR_APPLE,
	DRAW_VENDOR_MESA
} DrawVendor;

/* What of the API draw_native_object() gives */
typedef enum DrawNative {
	DRAW_NATIVE_CONTEXT,
	DRAW_NATIVE_CONTEXT_EX,
	DRAW_NATIVE_DEVICE,
	DRAW_NATIVE_DEVICE_EX,
	DRAW_NATIVE_BACKBUFFER_COLOR_VIEW,
	DRAW_NATIVE_BACKBUFFER_DEPTH_VIEW,
	DRAW_NATIVE_BACKBUFFER_COLOR_TEX,
	DRAW_NATIVE_BACKBUFFER_DEPTH_TEX,
	DRAW_NATIVE_FEATURE_LEVEL,
	DRAW_NATIVE_INIT_COMMANDBUFFER,
	DRAW_NATIVE_BOUND_TEXTURE0_IMAGEVIEW,  /* Layers and the rest are as it was bound. */
	DRAW_NATIVE_BOUND_TEXTURE1_IMAGEVIEW,
	DRAW_NATIVE_BOUND_FRAMEBUFFER_COLOR_IMAGEVIEW_ALL_LAYERS,
	DRAW_NATIVE_BOUND_FRAMEBUFFER_COLOR_IMAGEVIEW_RT,
	DRAW_NATIVE_RENDER_MANAGER,
	DRAW_NATIVE_TEXTURE_VIEW,
	DRAW_NATIVE_NULL_IMAGEVIEW,
	DRAW_NATIVE_NULL_IMAGEVIEW_ARRAY,
	DRAW_NATIVE_THIN3D_PIPELINE_LAYOUT,
	DRAW_NATIVE_PUSH_POOL,
	DRAW_NATIVE_FRAMEBUFFER                /* of the framebuffer that is given */
} DrawNative;

/* Parts of a framebuffer, as bits */
enum {
	DRAW_ASPECT_COLOR = 1,
	DRAW_ASPECT_DEPTH = 2,
	DRAW_ASPECT_STENCIL = 4
};

typedef enum FBInvalidationStage {
	FB_INVALIDATION_LOAD = 1,
	FB_INVALIDATION_STORE = 2
} FBInvalidationStage;

typedef enum FBBlitFilter {
	FB_BLIT_NEAREST,
	FB_BLIT_LINEAR
} FBBlitFilter;

typedef enum DrawEvent {
	/* The backbuffer only */
	DRAW_EVENT_LOST_BACKBUFFER,
	DRAW_EVENT_GOT_BACKBUFFER,
	/* The device */
	DRAW_EVENT_LOST_DEVICE,
	DRAW_EVENT_GOT_DEVICE,
	DRAW_EVENT_RESIZED,
	DRAW_EVENT_PRESENTED
} DrawEvent;

typedef enum DrawReadback {
	DRAW_READBACK_BLOCK,
	DRAW_READBACK_OLD_DATA_OK  /* What is there without a wait will do. */
} DrawReadback;

/* What becomes of a part of a framebuffer when it is bound */
typedef enum DrawLoad {
	DRAW_LOAD_KEEP,
	DRAW_LOAD_CLEAR,
	DRAW_LOAD_DONT_CARE
} DrawLoad;

#define MAX_TEXTURE_SLOTS 3
#define DRAW_ALL_LAYERS   (-1)

/* What a context makes is counted. */
typedef struct DrawObject {
	retro_atomic_int_t refs;
	void (*destroy)(struct DrawObject *object);
} DrawObject;

void draw_object_init(DrawObject *object, void (*destroy)(DrawObject *object));
void draw_object_addref(DrawObject *object);
/* True when that was the last one */
bool draw_object_release(DrawObject *object);

/* For anything below: each begins with its DrawObject. */
#define draw_addref(x)  draw_object_addref(&(x)->object)
#define draw_release(x) draw_object_release(&(x)->object)
/* For one that may not be there, and isn't after this */
#define draw_drop(x)            \
	do                           \
	{                            \
		if (x)                    \
			draw_release(x);       \
		(x) = NULL;               \
	} while (0)

typedef struct DrawFramebuffer {
	DrawObject object;
	int width;
	int height;
	int layers;
	int multiSampleLevel;
} DrawFramebuffer;

typedef struct DrawTexture {
	DrawObject object;
	int width;
	int height;
	int depth;
	DataFormat format;
} DrawTexture;

typedef struct DrawShader {
	DrawObject object;
	ShaderStage stage;
} DrawShader;

typedef struct DrawPipeline {
	DrawObject object;
} DrawPipeline;

typedef struct DrawSampler {
	DrawObject object;
} DrawSampler;

typedef struct FramebufferDesc {
	int width;
	int height;
	int depth;
	int numLayers;
	int multiSampleLevel;  /* 0 is 1x, 1 is 2x, and so on. */
	bool z_stencil;
	const char *tag;
} FramebufferDesc;

/* As Direct3D 11 has it */
typedef struct DrawViewport {
	float TopLeftX;
	float TopLeftY;
	float Width;
	float Height;
	float MinDepth;
	float MaxDepth;
} DrawViewport;

typedef struct AttributeDesc {
	int location;
	DataFormat format;
	int offset;
} AttributeDesc;

typedef struct InputLayoutDesc {
	int stride;
	const AttributeDesc *attributes;
	int numAttributes;
} InputLayoutDesc;

typedef struct StencilSetup {
	DrawStencilOp failOp;
	DrawStencilOp passOp;
	DrawStencilOp depthFailOp;
	DrawCompare compareOp;
} StencilSetup;

typedef struct DepthStencilStateDesc {
	bool depthTestEnabled;
	bool depthWriteEnabled;
	DrawCompare depthCompare;
	bool stencilEnabled;
	StencilSetup stencil;
} DepthStencilStateDesc;

typedef struct BlendStateDesc {
	bool enabled;
	int colorMask;
	DrawBlendFactor srcCol;
	DrawBlendFactor dstCol;
	DrawBlendOp eqCol;
	DrawBlendFactor srcAlpha;
	DrawBlendFactor dstAlpha;
	DrawBlendOp eqAlpha;
	bool logicEnabled;
	DrawLogicOp logicOp;
} BlendStateDesc;

typedef struct SamplerStateDesc {
	DrawFilter magFilter;
	DrawFilter minFilter;
	DrawFilter mipFilter;
	float maxAniso;
	DrawWrap wrapU;
	DrawWrap wrapV;
	DrawWrap wrapW;
	bool shadowCompareEnabled;
	DrawCompare shadowCompareFunc;
	DrawBorderColor borderColor;
} SamplerStateDesc;

/* Nothing is culled. What is pointed at is only read while the pipeline is made, but for the uniforms
 * and the samplers, which live as long as it. */
typedef struct PipelineDesc {
	DrawPrimitive prim;
	DrawShader *vs;
	DrawShader *fs;
	const InputLayoutDesc *inputLayout;
	DepthStencilStateDesc depthStencil;
	BlendStateDesc blend;
	const UniformBufferDesc *uniformDesc;
	const SamplerDef *samplers;
	int numSamplers;
} PipelineDesc;

typedef struct DeviceCaps {
	DrawVendor vendor;
	u32 maxTextureSize;  /* of the longest side */
	/* None if 0 */
	u32 maxClipDistances;
	u32 maxCullDistances;
	DataFormat preferredDepthBufferFormat;
	u32 clipPlanesSupported;    /* the older kind, of older GL and Direct3D 9 */
	u32 multiSampleLevelsMask;  /* Bit n: 1 << n samples work. Bit 0 is always set. */

	bool anisoSupported;
	bool dualSourceBlend;
	bool logicOpSupported;
	bool depthClampSupported;
	bool framebufferCopySupported;
	bool framebufferBlitSupported;
	bool framebufferSeparateDepthCopySupported;
	bool framebufferDepthBlitSupported;
	bool framebufferStencilBlitSupported;
	bool framebufferFetchSupported;
	bool texture3DSupported;
	bool fragmentShaderFullPrecisionFloat;  /* Without it the clip plane workaround fails. */
	bool fragmentShaderDepthWriteSupported;
	bool fragmentShaderStencilWriteSupported;
	bool textureDepthSupported;
	bool blendMinMaxSupported;
	bool requiresHalfPixelOffset;
	bool provokingVertexLast;    /* as GL, and the PSP */
	bool verySlowShaderCompiler;
	bool samplerLodControl;
	bool repeatNeedsPowerOfTwo;  /* Direct3D 9: textures of other sizes can only be clamped. */
} DeviceCaps;

/* Writes a level of a texture where the API wants it, from the data that was given for it.
 * dest is only to be written, never read. */
typedef bool (*TextureCallback)(void *user, u8 *dest, const u8 *data, u32 w, u32 h, u32 d, u32 byteStride, u32 sliceByteStride);

typedef struct TextureDesc {
	DrawTextureType type;
	DataFormat format;
	int width;
	int height;
	int depth;
	int mipLevels;
	bool generateMips;
	DrawSwizzle swizzle;
	const char *tag;
	/* One for each level that there is data for, which stays the caller's */
	const u8 *const *initData;
	int numInitData;
	/* May be NULL: then the data is what the texture gets. */
	TextureCallback initDataCallback;
	void *initDataUser;
} TextureDesc;

typedef struct RenderPassInfo {
	DrawLoad color;
	DrawLoad depth;
	DrawLoad stencil;
	u32 clearColor;
	float clearDepth;
	u8 clearStencil;
} RenderPassInfo;

struct DrawContext;

/* What a backend does. Those that may be NULL say so. */
typedef struct draw_ops {
	void (*destroy)(struct DrawContext *draw);

	DrawSampler *(*create_sampler)(struct DrawContext *draw, const SamplerStateDesc *desc);
	DrawShader *(*create_shader)(struct DrawContext *draw, ShaderStage stage, ShaderLanguage language, const char *code, const char *tag);
	DrawPipeline *(*create_pipeline)(struct DrawContext *draw, const PipelineDesc *desc, const char *tag);
	DrawTexture *(*create_texture)(struct DrawContext *draw, const TextureDesc *desc);
	DrawFramebuffer *(*create_framebuffer)(struct DrawContext *draw, const FramebufferDesc *desc);
	u32 (*format_support)(struct DrawContext *draw, DataFormat format);

	void (*update_texture)(struct DrawContext *draw, DrawTexture *texture, const u8 *const *data, int numLevels, TextureCallback callback, void *user);
	void (*copy_framebuffer)(struct DrawContext *draw, DrawFramebuffer *src, int x, int y, DrawFramebuffer *dst, int dstX, int dstY, int width, int height, int aspects, const char *tag);
	bool (*blit_framebuffer)(struct DrawContext *draw, DrawFramebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dst, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag);
	bool (*read_framebuffer)(struct DrawContext *draw, DrawFramebuffer *src, int aspect, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag);
	void (*framebuffer_size)(struct DrawContext *draw, DrawFramebuffer *fbo, int *w, int *h);

	void (*bind_target)(struct DrawContext *draw, DrawFramebuffer *fbo, const RenderPassInfo *rp, const char *tag);
	void (*bind_framebuffer_texture)(struct DrawContext *draw, DrawFramebuffer *fbo, int binding, int aspect, int layer);
	void (*bind_texture)(struct DrawContext *draw, int slot, DrawTexture *texture, bool vulkanArray);
	void (*bind_native_texture)(struct DrawContext *draw, int slot, void *texture);
	void (*bind_sampler)(struct DrawContext *draw, int slot, DrawSampler *sampler);
	void (*bind_pipeline)(struct DrawContext *draw, DrawPipeline *pipeline);
	void (*set_uniforms)(struct DrawContext *draw, const void *ub, size_t size);
	void (*set_scissor)(struct DrawContext *draw, int left, int top, int width, int height);
	void (*set_viewport)(struct DrawContext *draw, const DrawViewport *viewport);
	void (*set_stencil)(struct DrawContext *draw, u8 refValue, u8 writeMask, u8 compareMask);
	void (*draw)(struct DrawContext *draw, const void *vertices, int count);
	void (*clear)(struct DrawContext *draw, int aspects, u32 color, float depth, int stencil);

	void (*begin_frame)(struct DrawContext *draw);
	void (*end_frame)(struct DrawContext *draw);
	void (*present)(struct DrawContext *draw);
	void (*invalidate)(struct DrawContext *draw);
	void (*set_invalidation_callback)(struct DrawContext *draw, InvalidationCallback callback, void *user);
	u64 (*native_object)(struct DrawContext *draw, DrawNative what, void *object);
	void (*handle_event)(struct DrawContext *draw, DrawEvent event, int width, int height, void *param1, void *param2);

	/* The rest may be NULL. */
	void (*invalidate_framebuffer)(struct DrawContext *draw, FBInvalidationStage stage, int aspects);
	bool (*draws_held)(struct DrawContext *draw);
	bool (*pipelines_pending)(struct DrawContext *draw);
	bool (*queue_behind)(struct DrawContext *draw);
	void (*stop_threads)(struct DrawContext *draw);
	void (*start_threads)(struct DrawContext *draw);

	/* All or none */
	bool (*video_import)(struct DrawContext *draw);
	bool (*video_begin_access)(struct DrawContext *draw);
	void (*video_end_access)(struct DrawContext *draw, bool temporaryFrame);
	DrawTexture *(*video_import_frame)(struct DrawContext *draw, const struct video_hw_frame *frame);
	bool (*video_read)(struct DrawContext *draw, DrawTexture *texture, u8 *pixels, int stride);
	bool (*video_read_planes)(struct DrawContext *draw, DrawTexture *texture, u8 *pixels, int stride);
	bool (*video_defer_close)(struct DrawContext *draw, void (*close)(void *decoder), void *decoder);

	/* All or none */
	int (*start_read)(struct DrawContext *draw, DrawFramebuffer *src, int x, int y, int w, int h, const char *tag);
	bool (*read_done)(struct DrawContext *draw, int read);
	bool (*finish_read)(struct DrawContext *draw, int read, DataFormat format, void *pixels, int pixelStride, bool *interrupted);
} draw_ops_t;

typedef struct DrawContext {
	const draw_ops_t *ops;
	DeviceCaps caps;
	u32 bugs;        /* GPU_BUG_x */
	int frameCount;  /* of those presented */
	ShaderLanguageDesc shaderLanguageDesc;  /* what this backend takes */
	DrawShader *vsPresets[VS_MAX_PRESET];
	DrawShader *fsPresets[FS_MAX_PRESET];
	int targetWidth;
	int targetHeight;
} DrawContext;

/* The presets go with the context. */
bool draw_create_presets(DrawContext *draw);
void draw_destroy_presets(DrawContext *draw);
void draw_destroy(DrawContext *draw);

/* The code is in the language of the context. */
DrawShader *draw_create_shader(DrawContext *draw, ShaderStage stage, const char *code, const char *tag);
/* Clamped to the edges, and with the one filter for all */
DrawSampler *draw_create_simple_sampler(DrawContext *draw, DrawFilter filter);
/* NULL is the backbuffer. If it has two layers, both are drawn to, always. What is cleared gets zeros. */
void draw_bind_target(DrawContext *draw, DrawFramebuffer *fbo, DrawLoad color, DrawLoad depth, DrawLoad stencil, const char *tag);
void draw_set_viewport_rect(DrawContext *draw, float x, float y, float w, float h);

#define draw_create_sampler(d, desc)        ((d)->ops->create_sampler(d, desc))
#define draw_create_pipeline(d, desc, tag)  ((d)->ops->create_pipeline(d, desc, tag))
#define draw_create_texture(d, desc)        ((d)->ops->create_texture(d, desc))
/* You may get 24 bits of depth where you wanted 16. */
#define draw_create_framebuffer(d, desc)    ((d)->ops->create_framebuffer(d, desc))
DrawFramebuffer *draw_new_framebuffer(DrawContext *draw, int width, int height, int layers, int multiSampleLevel, bool z_stencil, const char *tag);
/* FMT_x */
#define draw_format_support(d, format)      ((d)->ops->format_support(d, format))
/* Not for a texture that a frame in flight may use: that stalls in GL and Direct3D, and is wrong in Vulkan.
 * The callback may be NULL. */
#define draw_update_texture(d, tex, data, levels, callback, user) ((d)->ops->update_texture(d, tex, data, levels, callback, user))
#define draw_copy_framebuffer(d, src, x, y, dst, dx, dy, w, h, aspects, tag) \
	((d)->ops->copy_framebuffer(d, src, x, y, dst, dx, dy, w, h, aspects, tag))
#define draw_blit_framebuffer(d, src, x1, y1, x2, y2, dst, dx1, dy1, dx2, dy2, aspects, filter, tag) \
	((d)->ops->blit_framebuffer(d, src, x1, y1, x2, y2, dst, dx1, dy1, dx2, dy2, aspects, filter, tag))
#define draw_read_framebuffer(d, src, aspect, x, y, w, h, format, pixels, stride, mode, tag) \
	((d)->ops->read_framebuffer(d, src, aspect, x, y, w, h, format, pixels, stride, mode, tag))
#define draw_framebuffer_size(d, fbo, w, h) ((d)->ops->framebuffer_size(d, fbo, w, h))
#define draw_bind_target_info(d, fbo, info, tag) ((d)->ops->bind_target(d, fbo, info, tag))
/* The slot is below MAX_TEXTURE_SLOTS. */
#define draw_bind_framebuffer_texture(d, fbo, slot, aspect, layer) ((d)->ops->bind_framebuffer_texture(d, fbo, slot, aspect, layer))
#define draw_bind_texture(d, slot, tex)       ((d)->ops->bind_texture(d, slot, tex, false))
/* For a shader that reads an array in Vulkan */
#define draw_bind_texture_array(d, slot, tex) ((d)->ops->bind_texture(d, slot, tex, true))
/* To a VkImageView, or an ID3D11ShaderResourceView, pd3d12_texture_t, IDirect3DTexture9 or glr_texture_t */
#define draw_bind_native_texture(d, slot, tex) ((d)->ops->bind_native_texture(d, slot, tex))
#define draw_bind_sampler(d, slot, sampler)   ((d)->ops->bind_sampler(d, slot, sampler))
#define draw_bind_pipeline(d, pipeline)       ((d)->ops->bind_pipeline(d, pipeline))
#define draw_set_uniforms(d, ub, size)        ((d)->ops->set_uniforms(d, ub, size))
#define draw_set_scissor(d, x, y, w, h)       ((d)->ops->set_scissor(d, x, y, w, h))
#define draw_set_viewport(d, viewport)        ((d)->ops->set_viewport(d, viewport))
#define draw_set_stencil(d, ref, write, compare) ((d)->ops->set_stencil(d, ref, write, compare))
#define draw_vertices(d, vertices, count)     ((d)->ops->draw(d, vertices, count))
/* Better to clear when binding: that is what tilers and Vulkan want. */
#define draw_clear(d, aspects, color, depth, stencil) ((d)->ops->clear(d, aspects, color, depth, stencil))
#define draw_begin_frame(d)                   ((d)->ops->begin_frame(d))
#define draw_end_frame(d)                     ((d)->ops->end_frame(d))
#define draw_present(d)                       ((d)->ops->present(d))
/* Forgets the state that it has set, for after the API was called directly. Calls nothing itself. */
#define draw_invalidate(d)                    ((d)->ops->invalidate(d))
/* By which the draw engines know that they have to set theirs again. NULL for none. */
#define draw_set_invalidation_callback(d, callback, user) ((d)->ops->set_invalidation_callback(d, callback, user))
#define draw_native(d, what)                  ((d)->ops->native_object(d, what, NULL))
#define draw_native_of(d, what, object)       ((d)->ops->native_object(d, what, object))
#define draw_handle_event(d, event, w, h, param1, param2) ((d)->ops->handle_event(d, event, w, h, param1, param2))

/* That parts of the framebuffer needn't be loaded, or stored */
#define draw_invalidate_framebuffer(d, stage, aspects) \
	do                                                                 \
	{                                                                  \
		if ((d)->ops->invalidate_framebuffer)                           \
			(d)->ops->invalidate_framebuffer(d, stage, aspects);         \
	} while (0)
/* Whether draws are held back for a pipeline state that is still being made. A blocking readback
 * would wait for it: one that can be put off should be. */
#define draw_draws_held(d)        ((d)->ops->draws_held && (d)->ops->draws_held(d))
/* Whether ending the frame now would wait for a pipeline that is still being made: see libretro's
 * EmuFrame(). Ends the render pass. */
#define draw_pipelines_pending(d) ((d)->ops->pipelines_pending && (d)->ops->pipelines_pending(d))
/* Whether a frame begun now would wait for the queue to run what it was sent before */
#define draw_queue_behind(d)      ((d)->ops->queue_behind && (d)->ops->queue_behind(d))
/* Around changes that no draw may be in flight for */
void draw_stop_threads(DrawContext *draw);
void draw_start_threads(DrawContext *draw);

/* The color of a framebuffer as it is now, which the GPU copies while the rest goes on. 0 if it can't.
 * Each one has to be finished. */
#define DRAW_READS_MAX 16
int draw_start_read(DrawContext *draw, DrawFramebuffer *src, int x, int y, int w, int h, const char *tag);
/* Whether finishing it takes no wait */
bool draw_read_done(DrawContext *draw, int read);
/* Without pixels, it is only given up. interrupted: the target has to be bound again. */
bool draw_finish_read(DrawContext *draw, int read, DataFormat format, void *pixels, int pixelStride, bool *interrupted);

/* Video that is decoded on the GPU */
bool draw_video_import_supported(DrawContext *draw);
bool draw_video_begin_access(DrawContext *draw);
void draw_video_end_access(DrawContext *draw, bool temporaryFrame);
/* The frame's lease goes along if that works, and stays the caller's if not. */
DrawTexture *draw_video_import_frame(DrawContext *draw, const struct video_hw_frame *frame);
bool draw_video_read(DrawContext *draw, DrawTexture *texture, u8 *pixels, int stride);
/* The Y, Cb and Cr that were decoded, an RGBA texel for each luma sample */
bool draw_video_read_planes(DrawContext *draw, DrawTexture *texture, u8 *pixels, int stride);
bool draw_video_defer_close(DrawContext *draw, void (*close)(void *decoder), void *decoder);

/* The uniforms of the presets */
typedef struct VsTexColUB {
	float WorldViewProj[16];
	float tint;
	float saturation;
	float pad[2];
} VsTexColUB;

extern const UniformBufferDesc vsTexColBufDesc;
