#include <retro_posix_source.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/strl.h>
#include <string/stdstring.h>

#include "ppsspp_config.h"

#if PPSSPP_API(ANY_GL)
#include "Common/GPU/OpenGL/GLCommon.h"
#endif

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/LogC.h"

#if defined(USING_GLES2) && defined(__ANDROID__)
#include <EGL/egl.h>

PFNGLBLITFRAMEBUFFERNVPROC glBlitFramebufferNV;
PFNGLMAPBUFFERPROC glMapBuffer;
#endif

GLExtensions gl_extensions;

static bool extensions_done;
static bool use_core_context;

bool gl_version_at_least(int major, int minor)
{
	return gl_extensions.ver[0] > major || (gl_extensions.ver[0] == major && gl_extensions.ver[1] >= minor);
}

int gl_glsl_version(void)
{
	/* It is the version of ES, or of GL from 3.3 on. Apple's drivers need an exact match. */
	const int version = gl_extensions.ver[0] * 100 + gl_extensions.ver[1] * 10;

	if (gl_extensions.IsGLES)
		return gl_extensions.GLES3 ? version : 100;
	if (gl_version_at_least(3, 3))
		return version;
	if (gl_version_at_least(3, 2))
		return 150;
	if (gl_version_at_least(3, 1))
		return 140;
	if (gl_version_at_least(3, 0))
		return 130;
	return gl_version_at_least(2, 1) ? 120 : 110;
}

void gl_glsl_prelude(char *out, size_t size, bool fragment)
{
	static const char precision[] = "#ifdef GL_ES\nprecision mediump float;\n#endif\n";
	int len                       = 0;

	out[0] = '\0';
	if (!gl_extensions.IsGLES && gl_extensions.IsCoreContext)
		len = snprintf(out, size, "#version %d\n", gl_glsl_version());
	else if (gl_extensions.IsGLES && gl_extensions.GLES3)
		len = snprintf(out, size, "#version %d es\n", gl_glsl_version());
	if (fragment)
		strlcpy(out + len, precision, size - len);
}

void SetGLCoreContext(bool flag)
{
	if (extensions_done)
		return;
	use_core_context            = flag;
	/* For convenience, it'll get reset later. */
	gl_extensions.IsCoreContext = flag;
}

void ResetGLExtensions(void)
{
	extensions_done             = false;
	memset(&gl_extensions, 0, sizeof(gl_extensions));
	gl_extensions.IsCoreContext = use_core_context;
}

#if PPSSPP_API(ANY_GL)

/* Which GL a name says something in */
enum {
	ON_ANY,
	ON_GLES,
	ON_DESKTOP
};

#define EXTENSION(on, name) { "GL_" #name, on, offsetof(GLExtensions, name) }
#define EXTENSION_FOR(on, name, field) { "GL_" #name, on, offsetof(GLExtensions, field) }

static const struct {
	const char *name;
	int on;
	size_t field;  /* a bool in GLExtensions */
} extensions[] = {
	EXTENSION(ON_ANY, ARB_ES2_compatibility),
	EXTENSION(ON_ANY, ARB_buffer_storage),
	EXTENSION(ON_ANY, ARB_copy_image),
	EXTENSION(ON_ANY, ARB_cull_distance),
	EXTENSION(ON_ANY, ARB_depth_clamp),
	EXTENSION(ON_ANY, ARB_framebuffer_object),
	EXTENSION(ON_ANY, ARB_shader_stencil_export),
	EXTENSION(ON_ANY, ARB_texture_float),
	EXTENSION(ON_ANY, ARB_vertex_array_object),
	EXTENSION(ON_ANY, ARB_parallel_shader_compile),
	EXTENSION(ON_ANY, KHR_parallel_shader_compile),
	EXTENSION(ON_ANY, EXT_copy_image),
	EXTENSION(ON_ANY, EXT_framebuffer_object),
	EXTENSION(ON_ANY, EXT_gpu_shader4),
	EXTENSION(ON_ANY, NV_copy_image),
	EXTENSION(ON_ANY, NV_framebuffer_blit),
	EXTENSION(ON_ANY, OES_copy_image),
	EXTENSION(ON_ANY, EXT_texture_filter_anisotropic),
	EXTENSION_FOR(ON_ANY, ARB_texture_filter_anisotropic, EXT_texture_filter_anisotropic),
	EXTENSION_FOR(ON_ANY, EXT_texture_compression_s3tc, supportsBC123),
	EXTENSION_FOR(ON_ANY, ARB_texture_compression_rgtc, supportsBC45),
	EXTENSION_FOR(ON_ANY, ARB_texture_compression_bptc, supportsBC7),
	EXTENSION_FOR(ON_ANY, KHR_texture_compression_astc_ldr, supportsASTC),
	EXTENSION_FOR(ON_ANY, OES_texture_compression_astc, supportsASTC),
	EXTENSION(ON_DESKTOP, ARB_blend_func_extended),
	EXTENSION(ON_GLES, APPLE_clip_distance),
	EXTENSION(ON_GLES, ARM_shader_framebuffer_fetch),
	EXTENSION(ON_GLES, EXT_blend_func_extended),
	EXTENSION(ON_GLES, EXT_blend_minmax),
	EXTENSION(ON_GLES, EXT_buffer_storage),
	EXTENSION(ON_GLES, EXT_clip_cull_distance),
	EXTENSION(ON_GLES, EXT_depth_clamp),
	EXTENSION(ON_GLES, EXT_shader_framebuffer_fetch),
	EXTENSION(ON_GLES, OES_depth24),
	EXTENSION(ON_GLES, OES_depth_texture),
	EXTENSION(ON_GLES, OES_mapbuffer),
	EXTENSION(ON_GLES, OES_packed_depth_stencil),
	EXTENSION(ON_GLES, OES_texture_3D)
};

static void found_extension(const char *name, size_t len)
{
	const int not_on = gl_extensions.IsGLES ? ON_DESKTOP : ON_GLES;
	size_t i;

	for (i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++)
		if (extensions[i].on != not_on && !strncmp(extensions[i].name, name, len) && extensions[i].name[len] == '\0')
			*(bool *)((char *)&gl_extensions + extensions[i].field) = true;
}

static void find_extensions(void)
{
	/* The new way is for OpenGL 3.x on, and required in the core profile. */
	if (gl_extensions.ver[0] >= 3)
	{
		GLint count = 0;
		GLint i;

		glGetIntegerv(GL_NUM_EXTENSIONS, &count);
		for (i = 0; i < count; i++)
		{
			const char *name = (const char *)glGetStringi(GL_EXTENSIONS, i);

			if (name)
				found_extension(name, strlen(name));
		}
	}
	else
	{
		const char *names = (const char *)glGetString(GL_EXTENSIONS);

		while (names && *names)
		{
			const size_t len = strcspn(names, " ");

			if (len != 0)
				found_extension(names, len);
			names += len + (names[len] == ' ' ? 1 : 0);
		}
	}
}

static void find_vendor(const char *vendor, const char *renderer)
{
	static const struct {
		const char *name;
		int id;
	} vendors[] = {
		{ "NVIDIA Corporation", GPU_VENDOR_NVIDIA },
		{ "Nouveau", GPU_VENDOR_NVIDIA },
		{ "nouveau", GPU_VENDOR_NVIDIA },
		{ "Advanced Micro Devices, Inc.", GPU_VENDOR_AMD },
		{ "ATI Technologies Inc.", GPU_VENDOR_AMD },
		{ "AMD", GPU_VENDOR_AMD },
		{ "Intel", GPU_VENDOR_INTEL },
		{ "Intel Inc.", GPU_VENDOR_INTEL },
		{ "Intel Corporation", GPU_VENDOR_INTEL },
		{ "Tungsten Graphics, Inc", GPU_VENDOR_INTEL },  /* We'll assume this one means Intel. */
		{ "ARM", GPU_VENDOR_ARM },
		{ "Imagination Technologies", GPU_VENDOR_IMGTEC },
		{ "Qualcomm", GPU_VENDOR_QUALCOMM },
		{ "Broadcom", GPU_VENDOR_BROADCOM },  /* Galaxy Y has renderer "VideoCore IV HW". */
		{ "Vivante Corporation", GPU_VENDOR_VIVANTE },
		{ "Apple Inc.", GPU_VENDOR_APPLE },
		{ "Apple", GPU_VENDOR_APPLE },
		{ "Mesa", GPU_VENDOR_MESA }
	};
	char name[64];
	size_t i;

	gl_extensions.gpuVendor = GPU_VENDOR_UNKNOWN;
	if (!vendor)
		return;
	strlcpy(name, vendor, sizeof(name));
	string_trim_whitespace(name);
	for (i = 0; i < sizeof(vendors) / sizeof(vendors[0]); i++)
		if (!strcmp(name, vendors[i].name))
			gl_extensions.gpuVendor = vendors[i].id;

	if (gl_extensions.gpuVendor == GPU_VENDOR_UNKNOWN)
		WARN_LOG(LOG_G3D, "Unknown GL vendor: '%s'", name);
	if (gl_extensions.gpuVendor == GPU_VENDOR_QUALCOMM && sscanf(renderer, "Adreno (TM) %d", &gl_extensions.modelNumber) != 1)
		gl_extensions.modelNumber = 300;  /* or what should we default to? */
}

/* From what stands in the text, 2.0 if there is nothing */
static void parse_version(const char *text, int *version)
{
	bool before_dot = true;
	int digit       = 0;

	version[0] = 2;
	version[1] = 0;
	for (; *text; text++)
	{
		if (*text >= '0' && *text <= '9')
		{
			digit = *text - '0';
			if (!before_dot)
			{
				version[1] = digit;
				return;
			}
		}
		if (before_dot && *text == '.' && digit)
		{
			version[0] = digit;
			before_dot = false;
		}
	}
	if (before_dot && digit)
		version[0] = digit;
}

#ifdef USING_GLES2
/* Loads what there is to GLES 3. */
static void find_gles3(const char *vendor, const char *renderer, const char *version, const char *glsl)
{
	if (gl_extensions.ver[0] >= 3 && gl_extensions.ver[0] <= 5)
	{
		/* Let's trust GL_MAJOR_VERSION. Mali is not banned here on purpose. */
		gl_extensions.GLES3 = gl3stubInit() != 0;
	}
	else
	{
		/* Only if the version says so: older devices can only call eglGetProcAddress a limited number of times. The
		 * shader version is checked too, to avoid false positives, see #5584. 3.1 without the .1 is left out. */
		const bool is_30 = strstr(version, "3.0") && strstr(glsl, "3.0");
		const bool is_31 = strstr(version, "3.1") && strstr(glsl, "3.1");

		if ((is_30 || is_31) && gl3stubInit())
		{
			gl_extensions.ver[0] = 3;
			if (is_31)
				gl_extensions.ver[1] = 1;
			/* ARM's own driver for Mali is banned from the GLES 3 path for now, see #4078. Mesa's (Panfrost) isn't. */
			gl_extensions.GLES3 = !(vendor && !strcmp(vendor, "ARM") && strstr(renderer, "Mali"));
			if (!gl_extensions.GLES3)
				INFO_LOG(LOG_G3D, "Forcing GLES3 off for ARM Mali proprietary driver version: %s", version);
			return;
		}
	}

	/* Without the ES3 entry points none may be used, glGetStringi among them, so nothing may go by the version. */
	if (!gl_extensions.GLES3)
	{
		gl_extensions.ver[0] = 2;
		gl_extensions.ver[1] = 0;
	}
}
#endif

static void find_version(const char *vendor, const char *renderer, const char *version, const char *glsl)
{
	int parsed[2];

	parse_version(version, parsed);
	if (!gl_extensions.IsGLES)
	{
		gl_extensions.ver[0] = parsed[0];
		gl_extensions.ver[1] = parsed[1];

		/* From 4.3 on it's a true superset of OpenGL ES 3.0, so all the same modern paths can be used. Most of it could
		 * be enabled on lower GPUs as well, but let's start this way. */
		if (gl_version_at_least(4, 3))
		{
			gl_extensions.GLES3 = true;
#ifdef USING_GLES2
			/* Desktop GL has the other functions already. */
			gl3stubInit();
#endif
		}
		return;
	}

	gl_extensions.ver[0] = 2;
#ifdef GL_MAJOR_VERSION
	/* An error after this says that it doesn't know these. */
	glGetError();
	glGetIntegerv(GL_MAJOR_VERSION, &gl_extensions.ver[0]);
	glGetIntegerv(GL_MINOR_VERSION, &gl_extensions.ver[1]);
	if (glGetError() != GL_NO_ERROR)
	{
		gl_extensions.ver[0] = 2;
		gl_extensions.ver[1] = 0;
	}
	else if (gl_extensions.ver[0] != parsed[0] || gl_extensions.ver[1] != parsed[1])
	{
		/* Something going wrong. Possible bug in GL ES drivers. See #9688 */
		INFO_LOG(LOG_G3D, "GL ES version mismatch. Version string '%s' parsed as %d.%d but API return %d.%d. Fallback to GL ES 2.0.",
			version, parsed[0], parsed[1], gl_extensions.ver[0], gl_extensions.ver[1]);
		gl_extensions.ver[0] = 2;
		gl_extensions.ver[1] = 0;
	}
#endif

#ifdef USING_GLES2
	find_gles3(vendor, renderer, version, glsl);
#else
	/* Desktop GL has every entry point already. */
	gl_extensions.GLES3 = gl_extensions.ver[0] >= 3;
#endif
	if (gl_extensions.GLES3)
		INFO_LOG(LOG_G3D, "OpenGL ES 3.%d support detected!", gl_extensions.ver[1] >= 1 ? 1 : 0);
}

#if defined(USING_GLES2) && defined(__ANDROID__)
/* The functions of extensions */
static void find_functions(void)
{
	/* These are all the same. */
	if (!gl_extensions.OES_copy_image)
	{
		if (gl_extensions.NV_copy_image)
			*(void **)&glCopyImageSubDataOES = (void *)eglGetProcAddress("glCopyImageSubDataNV");
		else if (gl_extensions.EXT_copy_image)
			*(void **)&glCopyImageSubDataOES = (void *)eglGetProcAddress("glCopyImageSubDataEXT");
	}
	if (gl_extensions.NV_framebuffer_blit)
		glBlitFramebufferNV = (PFNGLBLITFRAMEBUFFERNVPROC)eglGetProcAddress("glBlitFramebufferNV");
	if (gl_extensions.OES_mapbuffer)
		glMapBuffer = (PFNGLMAPBUFFERPROC)eglGetProcAddress("glMapBufferOES");
}
#endif

/* What is in GL itself, which may not be listed */
static void add_core_extensions(void)
{
	/* GLES 3 has much of what were extensions. */
	if (gl_extensions.GLES3 || !gl_extensions.IsGLES)
		gl_extensions.EXT_blend_minmax = true;
	if (gl_extensions.IsGLES)
	{
		gl_extensions.OES_packed_depth_stencil |= gl_extensions.GLES3;
		return;
	}

	/* The core profile has these always, but Apple doesn't say so. */
	gl_extensions.ARB_vertex_array_object        |= gl_extensions.IsCoreContext;
	gl_extensions.ARB_framebuffer_object         |= gl_extensions.IsCoreContext;
	gl_extensions.ARB_texture_float              |= gl_version_at_least(3, 0);
	gl_extensions.ARB_depth_clamp                |= gl_version_at_least(3, 2);
	gl_extensions.ARB_blend_func_extended        |= gl_version_at_least(3, 3);
	gl_extensions.ARB_copy_image                 |= gl_version_at_least(4, 3);
	gl_extensions.ARB_stencil_texturing          |= gl_version_at_least(4, 3);
	gl_extensions.ARB_buffer_storage             |= gl_version_at_least(4, 4);
	gl_extensions.ARB_cull_distance              |= gl_version_at_least(4, 5);
	/* Really ARB's, but they're basically the same. */
	gl_extensions.EXT_texture_filter_anisotropic |= gl_version_at_least(4, 6);
}

static void find_precision(void)
{
#ifdef GL_LOW_FLOAT
	static const GLenum precisions[6] = {
		GL_LOW_FLOAT, GL_MEDIUM_FLOAT, GL_HIGH_FLOAT, GL_LOW_INT, GL_MEDIUM_INT, GL_HIGH_INT
	};
	int i;

	/* This is probably a waste of time, implementations lie. */
	if (!gl_extensions.IsGLES && !gl_extensions.ARB_ES2_compatibility && !gl_version_at_least(4, 1))
		return;
	for (i = 0; i < 6; i++)
	{
		glGetShaderPrecisionFormat(GL_VERTEX_SHADER, precisions[i], gl_extensions.range[0][i], &gl_extensions.precision[0][i]);
		glGetShaderPrecisionFormat(GL_FRAGMENT_SHADER, precisions[i], gl_extensions.range[1][i], &gl_extensions.precision[1][i]);
	}

	/* Old Adreno lies about having integers of full precision, so this overrides it, which makes us avoid
	 * depal-in-shader. 400 or 500 would probably do, but this caused large perf regressions on Adreno 5xx. */
	if (gl_extensions.gpuVendor == GPU_VENDOR_QUALCOMM && gl_extensions.modelNumber < 600)
	{
		WARN_LOG(LOG_G3D, "Detected old Adreno - lowering reported int precision for safety");
		gl_extensions.range[1][5][0] = 15;
		gl_extensions.range[1][5][1] = 15;
	}
#endif
}

static void find_distances(const char *version)
{
	bool clip = gl_version_at_least(3, 0);
	bool cull = gl_extensions.ARB_cull_distance;

	/* A common Samsung version with errors that gl_ClipDistance is undefined */
	if (!strcmp(version, "OpenGL ES 3.2 ANGLE git hash: aa8f94c52952"))
		gl_extensions.EXT_clip_cull_distance = false;

	if (gl_extensions.IsGLES)
	{
		cull = gl_extensions.EXT_clip_cull_distance;
		clip = cull || gl_extensions.APPLE_clip_distance;
	}
#if PPSSPP_PLATFORM(IOS)
	/* Apple doesn't have cull distances. */
	(void)cull;
	if (clip)
		glGetIntegerv(GL_MAX_CLIP_DISTANCES_APPLE, &gl_extensions.maxClipDistances);
#else
	if (clip)
		glGetIntegerv(GL_MAX_CLIP_DISTANCES_EXT, &gl_extensions.maxClipDistances);
	if (cull)
		glGetIntegerv(GL_MAX_CULL_DISTANCES_EXT, &gl_extensions.maxCullDistances);
#endif
}

/* The ones that extensions say there are have been seen to. This can miss some. */
static void find_compressed_formats(void)
{
	GLint count    = 0;
	GLint *formats = NULL;
	GLint i;

	glGetIntegerv(GL_NUM_COMPRESSED_TEXTURE_FORMATS, &count);
	if (count > 0 && (formats = (GLint *)calloc(count, sizeof(*formats))))
		glGetIntegerv(GL_COMPRESSED_TEXTURE_FORMATS, formats);
	for (i = 0; formats && i < count; i++)
	{
		switch (formats[i])
		{
			case GL_COMPRESSED_RGB8_ETC2:
				gl_extensions.supportsETC2 = true;
				break;
#ifdef GL_COMPRESSED_RGBA_ASTC_4x4_KHR
			case GL_COMPRESSED_RGBA_ASTC_4x4_KHR:
				gl_extensions.supportsASTC = true;
				break;
#endif
#ifndef USING_GLES2
			case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:
				gl_extensions.supportsBC123 = true;
				break;
			case GL_COMPRESSED_RGBA_BPTC_UNORM:
				gl_extensions.supportsBC7 = true;
				break;
#endif
		}
	}
	free(formats);

	/* These are known to be emulated. */
	if (gl_extensions.gpuVendor == GPU_VENDOR_NVIDIA && !gl_extensions.IsGLES)
	{
		gl_extensions.supportsETC2 = false;
		gl_extensions.supportsASTC = false;
	}
}

static void find_bugs(void)
{
	static const char *const terrible[] = { "545", "544", "544MP2", "543", "540", "530", "520" };
	size_t i;

	if (gl_extensions.gpuVendor != GPU_VENDOR_IMGTEC)
		return;
	/* TODO: I'm not sure if the Rogue series is affected by this. */
	gl_extensions.bugs = BUG_PVR_SHADER_PRECISION_BAD;
	if (!strncmp(gl_extensions.model, "PowerVR SGX ", 12))
		for (i = 0; i < sizeof(terrible) / sizeof(terrible[0]); i++)
			if (!strcmp(gl_extensions.model + 12, terrible[i]))
				gl_extensions.bugs |= BUG_PVR_SHADER_PRECISION_TERRIBLE;
	WARN_LOG(LOG_G3D, "GL DRIVER BUG: PVR with bad%s precision",
		(gl_extensions.bugs & BUG_PVR_SHADER_PRECISION_TERRIBLE) ? " and terrible" : "");
}

#endif

bool CheckGLExtensions(void)
{
#if PPSSPP_API(ANY_GL)
	const char *renderer, *version, *glsl, *vendor;
	GLenum error;

	if (extensions_done)
		return true;

	memset(&gl_extensions, 0, sizeof(gl_extensions));
	gl_extensions.IsCoreContext = use_core_context;

	renderer                    = (const char *)glGetString(GL_RENDERER);
	version                     = (const char *)glGetString(GL_VERSION);
	glsl                        = (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION);
	vendor                      = (const char *)glGetString(GL_VENDOR);
	/* Something is very wrong! */
	if (!renderer || !version || !glsl)
		return false;
	extensions_done             = true;

#ifdef USING_GLES2
	gl_extensions.IsGLES        = !use_core_context;
#else
	/* Desktops may run GLES. */
	gl_extensions.IsGLES        = !strncmp(version, "OpenGL ES", 9);
#endif
	INFO_LOG(LOG_G3D, "GPU Vendor : %s ; renderer: %s version str: %s ; GLSL version str: %s", vendor ? vendor : "N/A", renderer, version, glsl);
	strlcpy(gl_extensions.model, renderer, sizeof(gl_extensions.model));
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &gl_extensions.maxTextureSize);

	find_vendor(vendor, renderer);
	find_version(vendor, renderer, version, glsl);
	find_extensions();
#if defined(USING_GLES2) && defined(__ANDROID__)
	find_functions();
#endif
	add_core_extensions();
	find_precision();
	find_distances(version);
	find_compressed_formats();
	find_bugs();

	error = glGetError();
	if (error)
		ERROR_LOG(LOG_G3D, "GL error in init: %i", (int)error);
#endif
	return true;
}
