/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef COMMON_GPU_D3D9_SHADER_CODE_H
#define COMMON_GPU_D3D9_SHADER_CODE_H

/* The Direct3D 9 renderer's shaders, written straight as the tokens a device takes:
 * no HLSL, and no compiler at run time. Each comes for shader model 3.0 (vs_3_0,
 * ps_3_0) and for plain 2.0 (vs_2_0, ps_2_0: 64 arithmetic and 32 texture
 * instructions, 12 registers, no pixel position, no more than an input and a constant
 * an instruction). A device draws with one of the two, never with both.
 *
 * A shader takes some microseconds to write and no memory but the caller's.
 * libretro/test/d3d9shadertest.c holds every one of them to its model's rules and
 * runs them. C89, and nothing of Direct3D's own headers. */

#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Tokens a shader may have. The longest written is well under it, and one
 * past it is refused. */
#define D3D9SC_MAX_WORDS 1536

typedef struct d3d9sc_code
{
	uint32_t words[D3D9SC_MAX_WORDS];
	unsigned count;
	unsigned arithmetic;      /* instruction slots, as shader model 2 counts them */
	unsigned texture;
} d3d9sc_code_t;

enum d3d9sc_model
{
	D3D9SC_MODEL_NONE = 0,    /* the device has less than shader model 2 */
	D3D9SC_MODEL_2    = 2,
	D3D9SC_MODEL_3    = 3
};

/* What to write for a device of these versions (D3DCAPS9's VertexShaderVersion and
 * PixelShaderVersion). */
enum d3d9sc_model d3d9sc_pick_model(uint32_t vertex_version, uint32_t pixel_version);

/* ---- constants ---- */

/* Vertex shaders of the game: UB_VS_FS_Base at 0, UB_VS_Lights at 32, and in what those
 * leave free what the comments say. No exponent is under 0. */
#define D3D9SC_VS_PROJ             0
#define D3D9SC_VS_VIEW             4
#define D3D9SC_VS_WORLD            7
#define D3D9SC_VS_TEXMTX           10
#define D3D9SC_VS_XYWH             13
#define D3D9SC_VS_VPSCALE_NAN      14
#define D3D9SC_VS_VPOFFSET         15
#define D3D9SC_VS_UVSCALEOFFSET    17
#define D3D9SC_VS_MATAMBIENT       18
#define D3D9SC_VS_FOGCOEF          21   /* z: the middle of the depth range, 0 to 1 */
#define D3D9SC_VS_HALFPIXEL        27   /* zw: xywh.xy less the drawing's offset */
#define D3D9SC_VS_SCREEN           31   /* xy: where "screen" puts the top left, -1 less half a pixel */
#define D3D9SC_VS_AMBIENT          32
#define D3D9SC_VS_MATDIFFUSE       33   /* w: 1 where the specular exponent is 0, else 0 */
#define D3D9SC_VS_MATSPECULAR      34
#define D3D9SC_VS_MATEMISSIVE      35
#define D3D9SC_VS_LIGHTPOS         36
#define D3D9SC_VS_LIGHTDIR         40
#define D3D9SC_VS_LIGHTATT         44
#define D3D9SC_VS_LIGHTANGLE       48   /* z: 1 where the exponent, y, is 0, else 0 */
#define D3D9SC_VS_LIGHTAMBIENT     52
#define D3D9SC_VS_LIGHTDIFFUSE     56
#define D3D9SC_VS_LIGHTSPECULAR    60

/* Pixel shaders of the game. */
#define D3D9SC_PS_TEXENV           0
#define D3D9SC_PS_ALPHACOLORREF    1    /* 0 to 255 */
#define D3D9SC_PS_FOGCOLOR         3
#define D3D9SC_PS_STENCILREPLACE   4
#define D3D9SC_PS_BLENDFIXA        5
#define D3D9SC_PS_BLENDFIXB        6
#define D3D9SC_PS_FBOTEXSIZE       7    /* 1/w, 1/h, 0.5/w, 0.5/h */
#define D3D9SC_PS_TEXSIZEOFF       8    /* where the texture is in the larger one: size x, y, offset y, x */
#define D3D9SC_PS_TEXCLAMP         9    /* half a texel x, y, 1/size y, x */
#define D3D9SC_PS_MIPBIAS          10   /* x: the mipmap to read, zw: size less half a texel, y, x */
#define D3D9SC_PS_TEXNOALPHAMUL    11
#define D3D9SC_PS_DEPTHRANGE       12   /* d3d9sc_depth_range() */
#define D3D9SC_PS_ALPHAMASK        13   /* and 14 to 22: d3d9sc_color_mask() */
#define D3D9SC_PS_ALPHAMASK_COUNT  10

/* The bits of the alpha and the color test's masks (red in the lowest byte, alpha in
 * the highest) as the weights the test takes them by. The low k bits of a whole
 * number n are 2^k * frac(n / 2^k), so n & mask is a sum of eight such, each times
 * what the mask's bits k - 1 and k differ by. */
void d3d9sc_color_mask(float constants[D3D9SC_PS_ALPHAMASK_COUNT][4], uint32_t mask);

/* The depth range as the pixel shader tests it, for the rule in
 * GPU/Common/VertexShaderGenerator.cpp: depth in steps of two, rounded up against
 * the least and down against the most. */
void d3d9sc_depth_range(float constant[4], int least, int most);

/* ---- the game's shaders ---- */

/* The enumerations are GPU/ge_constants.h's and GPU/Common/GPUStateUtils.h's. */
typedef struct d3d9sc_light
{
	uint8_t enabled;
	uint8_t computation;      /* GELightComputation */
	uint8_t type;             /* GELightType */
} d3d9sc_light_t;

typedef struct d3d9sc_vertex_desc
{
	uint8_t through;
	uint8_t transform;        /* transforms and lights: else the vertices are so already */
	uint8_t normal;
	uint8_t texcoord;
	uint8_t color;
	uint8_t secondary;        /* a second color, added after texturing */
	uint8_t flip_normal;
	uint8_t material_update;
	uint8_t uv_mode;          /* GETexMapMode */
	uint8_t uv_source;        /* GETexProjMapMode */
	uint8_t shade_light[2];
	uint8_t lighting;
	d3d9sc_light_t light[4];
	uint8_t range_cull;       /* what is outside the PSP's screen space to NaN: model 3 only */
	uint8_t depth_varying;    /* z and w for the pixel shader */
	uint8_t depth_clamp;
	uint8_t round_depth;
	uint8_t screen_varying;   /* model 2 has no pixel position: where to read the target */
	uint8_t bgra;             /* D3DDECLTYPE_D3DCOLOR colors */
	uint8_t short_normal;     /* D3DDECLTYPE_SHORT4 normals */
} d3d9sc_vertex_desc_t;

typedef struct d3d9sc_pixel_desc
{
	uint8_t clear;
	uint8_t texture;          /* 0, 2 (2D) or 3 (3D) */
	uint8_t project;
	uint8_t function;         /* GETexFunc */
	uint8_t wrap;             /* the texture's repeat and clamp are done here */
	uint8_t clamp_s, clamp_t;
	uint8_t secondary;
	uint8_t fog;
	uint8_t alpha_test, alpha_func, alpha_zero;    /* GEComparison */
	uint8_t color_test, color_func, color_zero;
	uint8_t fail_to_zero;     /* what fails a test has alpha 0 instead of being killed */
	uint8_t blend;            /* ReplaceBlendType */
	uint8_t blend_eq, blend_a, blend_b;
	uint8_t replace_alpha;
	uint8_t stencil_value;    /* StencilValueType */
	uint8_t logic;            /* SimulateLogicOpType */
	uint8_t depth_test;       /* against the depth range */
	uint8_t depth_clamp;
	uint8_t round_depth;
} d3d9sc_pixel_desc_t;

/* False only for a shader longer than the model allows, which no description
 * makes (d3d9shadertest.c goes through them). */
bool d3d9sc_vertex(d3d9sc_code_t *code, enum d3d9sc_model model, const d3d9sc_vertex_desc_t *desc);
bool d3d9sc_pixel(d3d9sc_code_t *code, enum d3d9sc_model model, const d3d9sc_pixel_desc_t *desc);

/* ---- everything else's ---- */

/* thin3d and what draws with it name a shader by a line of text, where another API's
 * device gets its source: a word, and the numbers the shader depends on.
 *   vertex: quad, screen, preset <textured> <tinted>
 *   pixel:  color, texture, texture_swizzled, texture_alpha (presets),
 *           copy, rect_to_line, copy_depth, 565_to_depth, 565_to_depth_deswizzle,
 *           reinterpret <GEBufferFormat from> <to>, stencil, depth_encode,
 *           depal <channel> <scale> <modulus or 0> <multiplier> <offset>,
 *           depal_5551_clut8 <multiplier> <offset>, depal_depth_565
 * @bgra: the vertices' colors are D3DDECLTYPE_D3DCOLOR. False for another line. */
bool d3d9sc_utility(d3d9sc_code_t *code, enum d3d9sc_model model, bool pixel, bool bgra, const char *line);

RETRO_END_DECLS

#endif
