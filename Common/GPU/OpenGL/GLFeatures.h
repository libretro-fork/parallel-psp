/* This file will not pull in the OpenGL headers but will still let you
 * access information about the features of the current GPU, for auto-config
 * and similar purposes. */

#pragma once

#include <stddef.h>
#include <boolean.h>

/* TODO: Replace with thin3d's vendor enum. */
enum {
	GPU_VENDOR_NVIDIA = 1,
	GPU_VENDOR_AMD = 2,
	GPU_VENDOR_INTEL = 3,
	GPU_VENDOR_ARM = 4,  /* Mali */
	GPU_VENDOR_IMGTEC = 5,  /* PowerVR */
	GPU_VENDOR_QUALCOMM = 6,  /* Adreno */
	GPU_VENDOR_BROADCOM = 7,  /* Raspberry PI etc */
	GPU_VENDOR_VIVANTE = 8,
	GPU_VENDOR_APPLE = 9,
	GPU_VENDOR_MESA = 10,
	GPU_VENDOR_UNKNOWN = 0
};

/* TODO: Move to GPUBugs.h */
enum {
	BUG_FBO_UNUSABLE = 1,
	BUG_PVR_SHADER_PRECISION_BAD = 2,
	BUG_PVR_SHADER_PRECISION_TERRIBLE = 4
};

/* Extensions to look at using:
 * GL_NV_map_buffer_range (same as GL_ARB_map_buffer_range ?) */

/* WARNING: This gets memset-d - so no strings or other non-POD types please
 * TODO: Rename this GLFeatures or something. */
typedef struct GLExtensions {
	int ver[3];
	int gpuVendor;
	char model[128];
	int modelNumber;

	bool IsGLES;
	bool IsCoreContext;
	bool GLES3;  /* true if the full OpenGL ES 3.0 is supported */

	int maxTextureSize;
	int maxClipDistances;
	int maxCullDistances;

	/* OES */
	bool OES_depth24;
	bool OES_packed_depth_stencil;
	bool OES_depth_texture;
	bool OES_mapbuffer;
	bool OES_copy_image;
	bool OES_texture_3D;

	/* ARB */
	bool ARB_ES2_compatibility;
	bool ARB_framebuffer_object;
	bool ARB_blend_func_extended;  /* dual source blending */
	bool EXT_blend_func_extended;  /* dual source blending (GLES, new 2015) */
	bool ARB_copy_image;
	bool ARB_vertex_array_object;
	bool ARB_texture_float;
	bool ARB_buffer_storage;
	bool ARB_cull_distance;
	bool ARB_depth_clamp;
	bool ARB_stencil_texturing;
	bool ARB_shader_stencil_export;
	bool ARB_parallel_shader_compile;

	/* KHR */
	bool KHR_parallel_shader_compile;

	/* EXT */
	bool EXT_shader_framebuffer_fetch;
	bool EXT_gpu_shader4;
	bool EXT_blend_minmax;
	bool EXT_framebuffer_object;
	bool EXT_copy_image;
	bool EXT_texture_filter_anisotropic;
	bool EXT_buffer_storage;
	bool EXT_clip_cull_distance;
	bool EXT_depth_clamp;

	/* NV */
	bool NV_copy_image;
	bool NV_framebuffer_blit;

	/* ARM */
	bool ARM_shader_framebuffer_fetch;

	/* APPLE */
	bool APPLE_clip_distance;

	/* Bugs */
	int bugs;

	/* Shader precision. Only fetched on ES for now. */
	int range[2][6][2];  /* [vs,fs][lowf,mediumf,highf,lowi,mediumi,highi][min,max] */
	int precision[2][6];  /* [vs,fs][lowf...] */

	bool supportsETC2;
	bool supportsBC123;
	bool supportsBC45;
	bool supportsBC7;
	bool supportsASTC;
} GLExtensions;

extern GLExtensions gl_extensions;

/* Fills it, once. On the thread that has the GL context. False if we're not gonna be able to use that. */
bool CheckGLExtensions(void);
void SetGLCoreContext(bool flag);
void ResetGLExtensions(void);

bool gl_version_at_least(int major, int minor);
/* What stands after #version */
int gl_glsl_version(void);
/* What a shader without a #version needs before it, no more than 128 characters */
void gl_glsl_prelude(char *out, size_t size, bool fragment);
