/* Copyright (c) 2012- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <retro_posix_source.h>

#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Vulkan/SpecializedShaders.h"

void WriteSoftwareVulkanVertexShader(shader_writer_t *p,
	bool texture3, bool secondaryColor, bool flat, bool clipMinMax, uint32_t flags)
{
	shader_writef(p, "layout(constant_id = 200) const uint psp_spec_200 = %uu;\n", flags);
	shader_write(p, "layout(std140, set = 0, binding = 3) uniform baseVars {\n");
	shader_write_base_uniforms(p);
	shader_write(p, "};\n");
	shader_write(p, "layout(location = 0) in vec4 position;\n");
	shader_write(p, "layout(location = 2) in float fog;\n");
	shader_writef(p, "layout(location = 1) in %s texcoord;\n", texture3 ? "vec3" : "vec2");
	shader_write(p, "layout(location = 5) in vec4 color0;\n");
	if (secondaryColor)
		shader_write(p, "layout(location = 6) in vec3 color1;\n");
	shader_writef(p, "layout(location = 2) %sout highp vec3 v_color1;\n", flat ? "flat " : "");
	shader_writef(p, "layout(location = 1) %sout highp vec4 v_color0;\n", flat ? "flat " : "");
	shader_write(p, "layout(location = 0) out highp vec3 v_texcoord;\n");
	shader_write(p, "layout(location = 3) out highp float v_fogdepth;\n");
	shader_write(p, "layout(location = 4) out highp vec2 v_zw;\n");
	shader_write(p, "invariant gl_Position;\nvoid main() {\n");
	shader_writef(p, "  v_texcoord = %s;\n", texture3 ? "texcoord" : "vec3(texcoord, 1.0)");
	shader_write(p, "  v_color0 = color0;\n");
	if (secondaryColor)
		shader_write(p, "  v_color1 = color1;\n");
	else
		shader_write(p, "  v_color1 = vec3(0.0);\n");
	shader_write(p, "  v_fogdepth = fog;\n"
					"  vec4 outPos = position;\n"
					"  v_zw = vec2(outPos.z * outPos.w, outPos.w);\n"
					"  if ((psp_spec_200 & 1u) == 0u) {\n"
					"    if ((psp_spec_200 & 2u) != 0u &&\n"
					"        (outPos.x < 0.0 || outPos.y < 0.0 || outPos.x >= 4096.0 || outPos.y >= 4096.0 || outPos.w < -1.0)) {\n"
					"      outPos = vec4(u_NaN);\n"
					"    }\n"
					"    outPos.xy -= u_rasterOffset.xy;\n"
					"  }\n");
	if (clipMinMax)
		shader_write(p, "  float clipZNear = floor(outPos.z * 0.5 + 0.5) * 2.0;\n"
						"  float clipZFar = floor(outPos.z * 0.5) * 2.0;\n"
						"  gl_ClipDistance[0] = u_minZmaxZ.x > 0.0 ? (clipZNear - u_minZmaxZ.x) * outPos.w : 1.0;\n"
						"  gl_ClipDistance[1] = u_minZmaxZ.y < 65535.0 ? (u_minZmaxZ.y - clipZFar) * outPos.w : 1.0;\n");
	shader_write(p, "  outPos.xy = (((outPos.xy + u_xywh.xy) * u_xywh.zw) - vec2(1.0)) * outPos.w;\n"
		"  if ((psp_spec_200 & 4u) != 0u) {\n"
		"    outPos.z = floor(outPos.z * 0.5) * 2.0;\n"
		"  }\n"
		"  outPos.z *= outPos.w * (1.0 / 65536.0);\n"
		"  if ((psp_spec_200 & 8u) != 0u) {\n"
		"    mat2 displayRotation = mat2(\n");
	shader_write(p, "      u_rotation == 0.0 ? 1.0 : (u_rotation == 2.0 ? -1.0 : 0.0), u_rotation == 1.0 ? 1.0 : (u_rotation == 3.0 ? -1.0 : 0.0),\n" "      u_rotation == 3.0 ? 1.0 : (u_rotation == 1.0 ? -1.0 : 0.0), u_rotation == 0.0 ? 1.0 : (u_rotation == 2.0 ? -1.0 : 0.0));\n"
		"    outPos.xy = displayRotation * outPos.xy;\n"
		"  }\n"
		"  if ((psp_spec_200 & 16u) != 0u) {\n"
		"    outPos.y *= -1.0;\n"
		"  }\n"
		"  gl_Position = outPos;\n"
		"  if ((psp_spec_200 & 32u) != 0u) {\n");
	shader_write(p, "    gl_Position.z = (u_minZmaxZ.x + u_minZmaxZ.y) * (0.5 / 65536.0) * outPos.w;\n"
		"  }\n"
		"}\n");
}

void WriteHardwareVulkanVertexShader(shader_writer_t *p,
	bool flat, bool clip, bool cull, bool stereo, uint32_t id, uint32_t features, uint32_t lights, uint32_t eyeOffset)
{
	uint32_t light;

	shader_writef(p, "layout(constant_id = 210) const uint psp_spec_210 = %uu;\n", id);
	shader_writef(p, "layout(constant_id = 211) const uint psp_spec_211 = %uu;\n", features);
	shader_writef(p, "layout(constant_id = 212) const uint psp_spec_212 = %uu;\n", lights);
	shader_writef(p, "layout(constant_id = 213) const uint psp_spec_213 = %uu;\n", eyeOffset);
	shader_write(p, "layout(std140, set = 0, binding = 3) uniform baseVars {\n");
	shader_write_base_uniforms(p);
	shader_write(p, "};\n");
	shader_write(p, "layout(std140, set = 0, binding = 4) uniform lightVars {\n");
	shader_write_light_uniforms(p);
	shader_write(p, "};\n");
	shader_write(p, "layout(location = 0) in vec3 position;\n");
	shader_write(p, "layout(location = 1) in vec2 texcoord;\n");
	shader_write(p, "layout(location = 2) in vec3 normal;\n");
	shader_write(p, "layout(location = 5) in vec4 color0;\n");
	shader_writef(p, "layout(location = 1) %sout highp vec4 v_color0;\n", flat ? "flat " : "");
	shader_writef(p, "layout(location = 2) %sout highp vec3 v_color1;\n", flat ? "flat " : "");
	shader_write(p, "layout(location = 0) out highp vec3 v_texcoord;\n");
	shader_write(p, "layout(location = 3) out highp float v_fogdepth;\n");
	shader_write(p, "layout(location = 4) out highp vec2 v_zw;\n");
	shader_write(p, "invariant gl_Position;\n"
		"#define THROUGH ((psp_spec_210 & 1u) != 0u)\n"
		"#define HAS_NORMAL ((psp_spec_210 & 4u) != 0u)\n"
		"#define HAS_UV ((psp_spec_210 & 8u) != 0u)\n"
		"#define HAS_COLOR ((psp_spec_210 & 16u) != 0u)\n"
		"#define LMODE ((psp_spec_210 & 32u) != 0u)\n"
		"#define REVERSE_NORMAL ((psp_spec_210 & 64u) != 0u)\n"
		"#define LIGHTING ((psp_spec_210 & 16777216u) != 0u)\n"
		"#define UBER ((psp_spec_210 & 536870912u) != 0u)\n"
		"vec3 normalizeOr001(vec3 v) {\n"
		"  float len2 = dot(v, v);\n");
	shader_write(p, "  return len2 == 0.0 ? vec3(0.0, 0.0, 1.0) : (v * inversesqrt(len2));\n"
		"}\n"
		"vec3 normalizeOr000(vec3 v) {\n"
		"  float len2 = dot(v, v);\n"
		"  return len2 == 0.0 ? vec3(0.0) : (v * inversesqrt(len2));\n"
		"}\n"
		"float pspPow(float x, float e) {\n"
		"  float t = max(e, 0.0) * float(floatBitsToInt(max(x, 1e-30)) - 1065353216) + 1065353216.0;\n"
		"  return x > 0.0 || e <= 0.0 ? intBitsToFloat(int(max(t, 0.0))) : 0.0;\n"
		"}\n"
		"vec3 shadeLight(uint index, vec3 worldpos, vec3 worldnormal, vec3 viewDir, uint control) {\n");
	shader_write(p, "  uint comp = (control >> (4u + 4u * index)) & 3u;\n"
		"  uint type = (control >> (6u + 4u * index)) & 3u;\n"
		"  vec3 light = u_lightpos[index];\n"
		"  if (type != 0u) light -= worldpos;\n"
		"  if (UBER || type != 0u) light = normalizeOr000(light);\n"
		"  if (comp == 1u) light = normalizeOr000(light + viewDir);\n"
		"  return light;\n"
		"}\n"
		"void main() {\n"
		"  uint uvMode = (psp_spec_210 >> 12u) & 3u;\n"
		"  uint projection = (psp_spec_210 >> 14u) & 3u;\n"
		"  uint control = UBER ? u_lightControl : psp_spec_212;\n");
	shader_write(p, "  vec3 modelNormal = HAS_NORMAL ? normal : vec3(0.0, 0.0, 1.0);\n"
		"  if (REVERSE_NORMAL) modelNormal = -modelNormal;\n"
		"  vec3 worldpos = (vec4(position, 1.0) * u_world).xyz;\n"
		"  highp vec3 worldnormal = normalizeOr001((vec4(modelNormal, 0.0) * u_world).xyz);\n"
		"  highp vec3 viewDir = normalizeOr001(u_view[2].xyz);\n"
		"  vec4 viewPos = vec4((vec4(worldpos, 1.0) * u_view).xyz, 1.0);\n");
	if (stereo)
		shader_write(p, "  viewPos.x += uintBitsToFloat(psp_spec_213) * float(gl_ViewIndex * 2 - 1);\n");
	shader_write(p, "  vec4 outPos = u_proj * viewPos;\n  bool zClipped = outPos.z < -outPos.w;\n");
	if (clip)
		shader_write(p, "  gl_ClipDistance[0] = 1.0;\n  gl_ClipDistance[1] = 1.0;\n  gl_ClipDistance[2] = outPos.z + outPos.w;\n");
	if (cull)
		shader_write(p, "  gl_CullDistance[0] = 1.0;\n"
						"  gl_CullDistance[1] = 1.0;\n"
						"  if (!THROUGH) {\n"
						"    gl_CullDistance[0] = outPos.z + outPos.w + 0.0000304 / outPos.w;\n"
						"    gl_CullDistance[1] = outPos.w - outPos.z + 0.0000304 / outPos.w;\n"
						"  }\n");
	shader_write(p, "  float recip = 1.0 / outPos.w;\n"
		"  outPos.xyz = (outPos.xyz * u_vpScale.xyz) * recip + u_vpOffset.xyz;\n"
		"  v_zw = vec2(outPos.z * outPos.w, outPos.w);\n"
		"  v_color1 = vec3(0.0);\n"
		"  if (LIGHTING) {\n"
		"    vec4 ambientColor = HAS_COLOR && ((control & (1u << 20u)) != 0u) ? color0 : u_matambientalpha;\n"
		"    vec3 diffuseColor = HAS_COLOR && ((control & (1u << 21u)) != 0u) ? color0.rgb : u_matdiffuse;\n"
		"    vec3 specularColor = HAS_COLOR && ((control & (1u << 22u)) != 0u) ? color0.rgb : u_matspecular.rgb;\n");
	shader_write(p, "    highp vec4 lightSum0 = u_ambient * ambientColor + vec4(u_matemissive, 0.0);\n"
		"    highp vec3 lightSum1 = vec3(0.0);\n"
		" ");
	/* Constant UBO indices avoid relying on driver loop unrolling or dynamic
	 * uniform indexing, including devices with UNIFORM_INDEXING_BROKEN. */
	for (light = 0; light < 4; ++light)
	{
		shader_writef(p, "    { const uint i = %uu;\n", light);
		shader_write(p, "      if ((control & (1u << i)) != 0u) {\n"
			"      uint comp = (control >> (4u + 4u * i)) & 3u;\n"
			"      uint type = (control >> (6u + 4u * i)) & 3u;\n"
			"      vec3 toLight = u_lightpos[i];\n"
			"      highp float lightScale = 1.0;\n"
			"      if (type != 0u) {\n"
			"        toLight -= worldpos;\n"
			"        float distSq = dot(toLight, toLight);\n"
			"        float invDist = inversesqrt(distSq);\n"
			"        float distance = distSq * invDist;\n"
			"        toLight *= invDist;\n");
		shader_write(p, "        float attenuation = clamp(1.0 / dot(u_lightatt[i], vec3(1.0, distance, distSq)), 0.0, 1.0);\n"
			"        if (type == 1u) {\n"
			"          lightScale = attenuation;\n"
			"        } else {\n"
			"          highp float angle = dot(u_lightdir[i], toLight);\n"
			"          if (angle >= u_lightangle_spotCoef[i].x) {\n"
			"            lightScale = attenuation * pspPow(angle, u_lightangle_spotCoef[i].y);\n"
			"          } else {\n"
			"            lightScale = 0.0;\n"
			"          }\n"
			"        }\n"
			"      }\n");
		shader_write(p, "      highp float ldot = dot(toLight, worldnormal);\n"
			"      if (comp == 2u) ldot = pspPow(ldot, u_matspecular.a);\n"
			"      highp vec3 diffuse = (u_lightdiffuse[i] * diffuseColor) * max(ldot, 0.0);\n"
			"      if (comp == 1u && ldot >= 0.0) {\n"
			"        vec3 halfVec = toLight + viewDir;\n"
			"        float halfInvLen = inversesqrt(dot(halfVec, halfVec));\n"
			"        ldot = pspPow(dot(halfVec, worldnormal) * halfInvLen, u_matspecular.a);\n"
			"        if (UBER || ldot > 0.0) {\n"
			"          if (type == 0u && !UBER) {\n");
		shader_write(p, "            lightSum1 += u_lightspecular[i] * specularColor * ldot;\n"
			"          } else {\n"
			"            lightSum1 += u_lightspecular[i] * specularColor * ldot * lightScale;\n"
			"          }\n"
			"        }\n"
			"      }\n"
			"      if (type == 0u && !UBER) {\n"
			"        lightSum0.rgb += (u_lightambient[i] * ambientColor.rgb + diffuse);\n"
			"      } else {\n"
			"        lightSum0.rgb += (u_lightambient[i] * ambientColor.rgb + diffuse) * lightScale;\n"
			"      }\n"
			"      }\n"
			"    }\n");
	}
	shader_write(p, "    if (LMODE) {\n"
		"      v_color0 = clamp(lightSum0, 0.0, 1.0);\n"
		"      v_color1 = clamp(lightSum1, 0.0, 1.0);\n"
		"    } else {\n"
		"      v_color0 = clamp(vec4(lightSum0.rgb + lightSum1, lightSum0.a), 0.0, 1.0);\n"
		"    }\n"
		"  } else {\n"
		"    v_color0 = HAS_COLOR ? color0 : u_matambientalpha;\n"
		"    if (!HAS_COLOR && (psp_spec_211 & 64u) != 0u) v_color0.r += 0.000001;\n"
		"  }\n"
		"  vec2 uv = HAS_UV ? texcoord : vec2(0.0);\n"
		"  if (uvMode == 0u || uvMode == 3u) {\n"
		"    v_texcoord = vec3(uv * u_uvscaleoffset.xy, 0.0);\n");
	shader_write(p, "    if (THROUGH) v_texcoord.xy += u_uvscaleoffset.zw;\n"
		"  } else if (uvMode == 1u) {\n"
		"    vec4 source;\n"
		"    if (projection == 0u) source = vec4(position, 1.0);\n"
		"    else if (projection == 1u) source = vec4(uv, 0.0, 1.0);\n"
		"    else if (!HAS_NORMAL) source = vec4(0.0, 0.0, 1.0, 1.0);\n"
		"    else if (projection == 2u) source = length(normal) == 0.0 ? vec4(0.0, 0.0, 0.0, 1.0) : vec4(normalize(modelNormal), 1.0);\n"
		"    else source = vec4(modelNormal, 1.0);\n");
	shader_write(p, "    v_texcoord = (source * u_texmtx).xyz * vec3(u_uvscaleoffset.xy, 1.0);\n"
		"  } else {\n"
		"    vec3 shadeL0 = shadeLight((psp_spec_210 >> 25u) & 3u, worldpos, worldnormal, viewDir, control);\n"
		"    vec3 shadeL1 = shadeLight((psp_spec_210 >> 27u) & 3u, worldpos, worldnormal, viewDir, control);\n"
		"    v_texcoord = vec3(u_uvscaleoffset.xy * vec2(1.0 + dot(shadeL0, worldnormal), 1.0 + dot(shadeL1, worldnormal)) * 0.5, 1.0);\n"
		"  }\n"
		"  v_fogdepth = (viewPos.z + u_fogcoef.x) * u_fogcoef.y;\n"
		"  if (!THROUGH) {\n");
	shader_write(p, "    if ((psp_spec_211 & 1u) != 0u && !zClipped &&\n"
		"        (outPos.x < 0.0 || outPos.y < 0.0 || outPos.x >= 4096.0 || outPos.y >= 4096.0 || outPos.w < -1.0)) {\n"
		"      outPos = vec4(u_NaN);\n"
		"    }\n"
		"    outPos.xy -= u_rasterOffset.xy;\n"
		"  }\n");
	if (clip)
		shader_write(p, "  if (!THROUGH) {\n"
						"    float clipZNear = floor(outPos.z * 0.5 + 0.5) * 2.0;\n"
						"    float clipZFar = floor(outPos.z * 0.5) * 2.0;\n"
						"    gl_ClipDistance[0] = u_minZmaxZ.x > 0.0 ? (clipZNear - u_minZmaxZ.x) * outPos.w : 1.0;\n"
						"    gl_ClipDistance[1] = u_minZmaxZ.y < 65535.0 ? (u_minZmaxZ.y - clipZFar) * outPos.w : 1.0;\n"
						"  }\n");
	shader_write(p, "  outPos.xy = (((outPos.xy + u_xywh.xy) * u_xywh.zw) - vec2(1.0)) * outPos.w;\n"
		"  if ((psp_spec_211 & 2u) != 0u) outPos.z = floor(outPos.z * 0.5) * 2.0;\n"
		"  outPos.z *= outPos.w * (1.0 / 65536.0);\n"
		"  if ((psp_spec_211 & 4u) != 0u) {\n"
		"    mat2 displayRotation = mat2(\n");
	shader_write(p, "      u_rotation == 0.0 ? 1.0 : (u_rotation == 2.0 ? -1.0 : 0.0), u_rotation == 1.0 ? 1.0 : (u_rotation == 3.0 ? -1.0 : 0.0),\n" "      u_rotation == 3.0 ? 1.0 : (u_rotation == 1.0 ? -1.0 : 0.0), u_rotation == 0.0 ? 1.0 : (u_rotation == 2.0 ? -1.0 : 0.0));\n"
		"    outPos.xy = displayRotation * outPos.xy;\n"
		"  }\n"
		"  if ((psp_spec_211 & 8u) != 0u) outPos.y *= -1.0;\n"
		"  gl_Position = outPos;\n"
		"  if ((psp_spec_211 & 16u) != 0u) {\n"
		"    gl_Position.z = (u_minZmaxZ.x + u_minZmaxZ.y) * (0.5 / 65536.0) * outPos.w;\n"
		"  }\n"
		"}\n");
}

void WriteGameVulkanFragmentShader(shader_writer_t *p,
	int textureKind, bool palette, bool framebuffer, bool flat, bool stereo, bool dualSource, int depth,
	uint32_t idLow, uint32_t idHigh, uint32_t features)
{
	shader_writef(p, "layout(constant_id = 220) const uint psp_spec_220 = %uu;\n", idLow);
	shader_writef(p, "layout(constant_id = 221) const uint psp_spec_221 = %uu;\n", idHigh);
	shader_writef(p, "layout(constant_id = 222) const uint psp_spec_222 = %uu;\n", features);
	shader_write(p, "layout(std140, set = 0, binding = 3) uniform baseVars {\n");
	shader_write_base_uniforms(p);
	shader_write(p, "};\n");
	if (textureKind)
		shader_writef(p, "layout(set = 0, binding = 0) uniform %s tex;\n", textureKind == 2 ? "sampler3D" : textureKind == 3 ? "sampler2DArray" :
																															   "sampler2D");
	if (palette)
		shader_write(p, "layout(set = 0, binding = 2) uniform sampler2D pal;\n");
	if (framebuffer)
		shader_write(p, "layout(set = 0, binding = 1) uniform sampler2DArray fbotex;\n");
	shader_writef(p, "layout(location = 1) %sin highp vec4 v_color0;\n", flat ? "flat " : "");
	shader_writef(p, "layout(location = 2) %sin highp vec3 v_color1;\n", flat ? "flat " : "");
	shader_write(p, "layout(location = 0) in highp vec3 v_texcoord;\n");
	shader_write(p, "layout(location = 3) in highp float v_fogdepth;\n");
	shader_write(p, "layout(location = 4) in highp vec2 v_zw;\n");
	shader_write(p, "layout(location = 0, index = 0) out vec4 fragColor0;\n");
	if (dualSource)
		shader_write(p, "layout(location = 0, index = 1) out vec4 fragColor1;\n");
	if (depth == 2)
		shader_write(p, "layout(depth_unchanged) out float gl_FragDepth;\n");
	shader_write(p, "\n"
		"#define CLEAR ((psp_spec_220 & 1u) != 0u)\n"
		"#define PROJECTION ((psp_spec_220 & 8u) != 0u)\n"
		"#define TEXFUNC ((psp_spec_220 >> 4u) & 7u)\n"
		"#define LMODE ((psp_spec_220 & 128u) != 0u)\n"
		"#define FOG ((psp_spec_220 & 256u) != 0u)\n"
		"#define DEPTH_CLAMP ((psp_spec_220 & 1024u) != 0u)\n"
		"#define MINMAX ((psp_spec_220 & 2048u) != 0u)\n"
		"#define ALPHA_TEST ((psp_spec_220 & 4096u) != 0u)\n"
		"#define ALPHA_FUNC ((psp_spec_220 >> 13u) & 7u)\n"
		"#define ALPHA_ZERO ((psp_spec_220 & 65536u) != 0u)\n");
	shader_write(p, "#define COLOR_TEST ((psp_spec_220 & 131072u) != 0u)\n"
		"#define COLOR_FUNC ((psp_spec_220 >> 18u) & 3u)\n"
		"#define COLOR_ZERO ((psp_spec_220 & 1048576u) != 0u)\n"
		"#define CLAMP_S ((psp_spec_220 & 4194304u) != 0u)\n"
		"#define CLAMP_T ((psp_spec_220 & 8388608u) != 0u)\n"
		"#define STENCIL ((psp_spec_220 >> 24u) & 3u)\n"
		"#define STENCIL_VALUE ((psp_spec_220 >> 26u) & 15u)\n"
		"#define SIMULATE_LOGIC (psp_spec_220 >> 30u)\n"
		"#define BLEND (psp_spec_221 & 7u)\n"
		"#define BLEND_EQ ((psp_spec_221 >> 3u) & 7u)\n");
	shader_write(p, "#define SRC_FACTOR ((psp_spec_221 >> 6u) & 15u)\n"
		"#define DST_FACTOR ((psp_spec_221 >> 10u) & 15u)\n"
		"#define TEST_ZERO ((psp_spec_221 & 16384u) != 0u)\n"
		"#define COLOR_MASK ((psp_spec_221 & 65536u) != 0u)\n"
		"#define LOGIC (CLEAR ? 3u : ((psp_spec_221 >> 17u) & 15u))\n"
		"#define DEPAL ((psp_spec_221 >> 21u) & 3u)\n"
		"#define DEPAL_FORMAT ((psp_spec_221 >> 23u) & 7u)\n"
		"vec3 blendFactor(uint factor, vec4 v, vec4 d, bool source) {\n"
		"  switch (factor) {\n"
		"  case 0u: return source ? d.rgb : v.rgb;\n");
	shader_write(p, "  case 1u: return vec3(1.0) - (source ? d.rgb : v.rgb);\n"
		"  case 2u: return v.aaa;\n"
		"  case 3u: return vec3(1.0 - v.a);\n"
		"  case 4u: return d.aaa;\n"
		"  case 5u: return vec3(1.0) - d.aaa;\n"
		"  case 6u: return v.aaa * 2.0;\n"
		"  case 7u: return vec3(1.0) - v.aaa * 2.0;\n"
		"  case 8u: return d.aaa * 2.0;\n"
		"  case 9u: return vec3(1.0) - d.aaa * 2.0;\n"
		"  default: return source ? u_blendFixA : u_blendFixB;\n"
		"  }\n"
		"}\n"
		"bool alphaFail(float a) {\n"
		"  if (ALPHA_ZERO) {\n"
		"    if (ALPHA_FUNC == 3u || ALPHA_FUNC == 6u) return a < 0.002;\n");
	shader_write(p, "    if (ALPHA_FUNC != 0u) return a > 0.002;\n"
		"    return true;\n"
		"  }\n"
		"  int value = int(floor(a * 255.0 + 0.5)) & int(u_alphacolormask >> 24u);\n"
		"  int ref = int(u_alphacolorref >> 24u);\n"
		"  switch (ALPHA_FUNC) {\n"
		"  case 2u: return value != ref;\n"
		"  case 3u: return value == ref;\n"
		"  case 4u: return value >= ref;\n"
		"  case 5u: return value > ref;\n"
		"  case 6u: return value <= ref;\n"
		"  case 7u: return value < ref;\n"
		"  default: return true;\n"
		"  }\n"
		"}\n"
		"bool colorFail(vec3 color) {\n"
		"  if (COLOR_ZERO) {\n");
	shader_write(p, "    if (COLOR_FUNC == 3u) return color.r + color.g + color.b < 0.002;\n"
		"    if (COLOR_FUNC != 0u) return color.r + color.g + color.b > 0.002;\n"
		"    return true;\n"
		"  }\n"
		"  uvec3 c = uvec3(floor(color * 255.0 + 0.5));\n"
		"  uint v = (c.r | (c.g << 8u) | (c.b << 16u)) & u_alphacolormask;\n"
		"  uint ref = (u_alphacolorref & u_alphacolormask) & 0xFFFFFFu;\n"
		"  if (COLOR_FUNC == 2u) return v != ref;\n"
		"  if (COLOR_FUNC == 3u) return v == ref;\n"
		"  return true;\n"
		"}\n");
	if (palette)
		shader_write(p, "uint depalIndex(vec4 t) {\n"
						"  uvec4 c;\n"
						"  switch (DEPAL_FORMAT) {\n"
						"  case 0u: c=uvec4(t.rgb*vec3(31.99,63.99,31.99),0); return (c.b<<11u)|(c.g<<5u)|c.r;\n"
						"  case 1u: c=uvec4(t*vec4(31.99,31.99,31.99,1.0)); return (c.a<<15u)|(c.b<<10u)|(c.g<<5u)|c.r;\n"
						"  case 2u: c=uvec4(t*15.99); return (c.a<<12u)|(c.b<<8u)|(c.g<<4u)|c.r;\n"
						"  case 3u: c=uvec4(t*255.99); return (c.a<<24u)|(c.b<<16u)|(c.g<<8u)|c.r;\n"
						"  case 4u: return uint(t.r*65535.99);\n"
						"  case 5u: return uint(t.r*255.99);\n"
						"  default: return 0u;\n"
						"  }\n"
						"}\n");
	shader_write(p, "void main() {\n  vec4 destColor = vec4(0.0);\n");
	if (framebuffer)
		shader_writef(p, "  destColor = texelFetch(fbotex, ivec3(gl_FragCoord.xy, %s), 0);\n", stereo ? "gl_ViewIndex" : "0");
	shader_write(p, "  vec4 v = v_color0;\n  if (!CLEAR) {\n    vec4 secondary = LMODE ? vec4(v_color1, 0.0) : vec4(0.0);\n");
	if (textureKind)
	{
		shader_write(p, "    highp vec3 tc = v_texcoord;\n"
			"    bool project = PROJECTION;\n"
			"    if ((psp_spec_222 & 1u) != 0u) {\n"
			"      vec2 uv = project ? tc.xy / tc.z : tc.xy;\n"
			"      float u = CLAMP_S ? clamp(uv.x, u_texclamp.z, u_texclamp.x-u_texclamp.z) : uv.x-u_texclamp.x*floor(uv.x/u_texclamp.x);\n"
			"      float w = CLAMP_T ? clamp(uv.y, u_texclamp.w, u_texclamp.y-u_texclamp.w) : uv.y-u_texclamp.y*floor(uv.y/u_texclamp.y);\n"
			"      if ((psp_spec_222 & 2u) == 0u) {\n"
			"        if (!CLAMP_S) u=mod(uv.x,u_texclamp.x);\n");
		shader_write(p, "        if (!CLAMP_T) w=mod(uv.y,u_texclamp.y);\n"
			"      }\n"
			"      tc = vec3(vec2(u,w)+u_texclampoff,1.0);\n"
			"      project=false;\n"
			"    }\n"
			"    vec4 t;\n");
		if (textureKind == 2)
		{
			shader_write(p, "    if (project) t=textureProj(tex,vec4(tc.xy,u_mipBias,tc.z));\n    else t=texture(tex,vec3(tc.xy,u_mipBias));\n");
		}
		else
		{
			const char *layer = stereo ? "float(gl_ViewIndex)" : "0.0";

			if (textureKind == 3)
			{
				shader_write(p, "    vec2 uv=project ? tc.xy/tc.z : tc.xy;\n");
				if (!palette)
					shader_writef(p, "    t=texture(tex,vec3(uv,%s));\n", layer);
			}
			else
			{
				if (!palette)
					shader_write(p, "    if (project) t=textureProj(tex,tc);\n    else t=texture(tex,tc.xy);\n");
				shader_write(p, "    vec2 uv=project ? tc.xy/tc.z : tc.xy;\n");
			}
			if (palette)
			{
				shader_write(p, "    if (DEPAL == 2u) {\n");
				if (textureKind == 3)
					shader_writef(p, "      t=texture(tex,vec3(uv,%s));\n", layer);
				else
					shader_write(p, "      t=texture(tex,uv);\n");
				shader_write(p, "\n"
					"      uint shift=(u_depal_mask_shift_off_fmt>>8u)&255u;\n"
					"      uint offset=((u_depal_mask_shift_off_fmt>>16u)&255u)<<4u;\n"
					"      uint fmt=(u_depal_mask_shift_off_fmt>>24u)&3u;\n"
					"      float index=t.r, factor=31.0/256.0;\n"
					"      if (fmt==0u) {\n"
					"        if (shift==5u) { index=t.g; factor=63.0/256.0; }\n"
					"        else if (shift==11u) index=t.b;\n"
					"      } else {\n"
					"        if (shift==5u) index=t.g;\n"
					"        else if (shift==10u) index=t.b;\n"
					"      }\n");
				shader_write(p, "      t=texture(pal,vec2((index*factor+float(offset)/256.0)*0.5+0.5/512.0,0.0));\n"
					"    } else if (DEPAL == 1u) {\n"
					"      vec2 size=vec2(textureSize(tex,0).xy);\n"
					"      bool linear=(u_depal_mask_shift_off_fmt>>31u)!=0u;\n"
					"      vec2 fraction=vec2(0.0);\n"
					"      vec2 point=uv;\n"
					"      if (linear) {\n"
					"        point=uv*size-vec2(0.5);\n"
					"        fraction=fract(point);\n"
					"        point=(point-fraction+vec2(0.5))/size;\n"
					"      }\n");
				if (textureKind == 3)
					shader_writef(p, "      vec3 samplePoint=vec3(point,%s);\n", layer);
				else
					shader_write(p, "      vec2 samplePoint=point;\n");
				shader_write(p, "      t=texture(tex,samplePoint);\n"
					"      vec4 t1=textureOffset(tex,samplePoint,ivec2(1,0));\n"
					"      vec4 t2=textureOffset(tex,samplePoint,ivec2(0,1));\n"
					"      vec4 t3=textureOffset(tex,samplePoint,ivec2(1,1));\n"
					"      uint i0=depalIndex(t),i1=0u,i2=0u,i3=0u;\n"
					"      if (linear) { i1=depalIndex(t1); i2=depalIndex(t2); i3=depalIndex(t3); }\n"
					"      uint mask=u_depal_mask_shift_off_fmt&255u;\n"
					"      uint shift=(u_depal_mask_shift_off_fmt>>8u)&255u;\n"
					"      uint offset=((u_depal_mask_shift_off_fmt>>16u)&255u)<<4u;\n");
				shader_write(p, "      i0=((i0>>shift)&mask)|offset;\n"
					"      t=texelFetch(pal,ivec2(i0,0),0);\n"
					"      if (linear) {\n"
					"        i1=((i1>>shift)&mask)|offset; i2=((i2>>shift)&mask)|offset; i3=((i3>>shift)&mask)|offset;\n"
					"      }\n"
					"      if (linear && !(i0==i1 && i1==i2 && i2==i3)) {\n"
					"        t1=texelFetch(pal,ivec2(i1,0),0); t2=texelFetch(pal,ivec2(i2,0),0); t3=texelFetch(pal,ivec2(i3,0),0);\n"
					"        t=mix(t,t1,fraction.x); t2=mix(t2,t3,fraction.x); t=mix(t,t2,fraction.y);\n"
					"      }\n"
					"    } else if (DEPAL == 3u) {\n");
				shader_write(p, "      vec2 size=vec2(textureSize(tex,0).xy);\n"
					"      vec2 point=floor(uv*size);\n"
					"      int component=int(point.x)&3;\n"
					"      point.x*=0.25; point/=size;\n");
				if (textureKind == 3)
					shader_writef(p, "      t=texture(tex,vec3(point,%s));\n", layer);
				else
					shader_write(p, "      t=texture(tex,point);\n");
				shader_write(p, "      int index=int(t[component]*255.99);\n      t=texelFetch(pal,ivec2(index,0),0);\n    }\n");
			}
		}
		shader_write(p, "    vec4 primary=v_color0;\n"
			"    if (TEXFUNC!=3u) t.a=max(t.a,u_texNoAlphaMul.x);\n"
			"    switch (TEXFUNC) {\n"
			"    case 0u: v=primary*t+secondary; break;\n"
			"    case 1u: v=vec4(mix(primary.rgb,t.rgb,t.a),primary.a)+secondary; break;\n"
			"    case 2u: v=vec4(mix(primary.rgb,u_texenv.rgb,t.rgb),primary.a*t.a)+secondary; break;\n"
			"    case 3u: t.a=mix(t.a,primary.a,u_texNoAlphaMul.x); v=t+secondary; break;\n"
			"    default: v=vec4(primary.rgb+t.rgb,primary.a*t.a)+secondary; break;\n"
			"    }\n");
		shader_write(p, "    if (any(bvec4(FOG,COLOR_TEST,BLEND!=0u,SIMULATE_LOGIC!=0u)) || COLOR_MASK) {\n"
			"      v.rgb=clamp(v.rgb*u_texNoAlphaMul.y,0.0,1.0);\n"
			"    } else v.rgb*=u_texNoAlphaMul.y;\n");
	}
	else
	{
		shader_write(p, "    v=v_color0+secondary;\n");
	}
	shader_write(p, "    if (FOG) v.rgb=mix(u_fogcolor,v.rgb,clamp(v_fogdepth,0.0,1.0));\n"
		"    if (ALPHA_TEST && alphaFail(v.a)) {\n"
		"      if (TEST_ZERO) v.a=0.0; else discard;\n"
		"    }\n"
		"    if (COLOR_TEST && colorFail(v.rgb)) {\n"
		"      if (TEST_ZERO) v.a=0.0; else discard;\n"
		"    }\n"
		"    if (BLEND==5u) v.rgb*=2.0;\n"
		"    if (((1u << BLEND) & 140u) != 0u) {\n"
		"      vec3 factor;\n"
		"      switch (SRC_FACTOR) {\n"
		"      case 2u: factor=vec3(v.a); break;\n"
		"      case 3u: factor=vec3(1.0-v.a); break;\n"
		"      case 6u: factor=vec3(v.a*2.0); break;\n");
	shader_write(p, "      case 7u: factor=vec3(1.0-v.a*2.0); break;\n"
		"      case 8u: factor=vec3(2.0); break;\n"
		"      default: factor=u_blendFixA; break;\n"
		"      }\n"
		"      v.rgb*=factor;\n"
		"    }\n"
		"    if (BLEND==6u) {\n"
		"      vec3 a=blendFactor(SRC_FACTOR,v,destColor,true);\n"
		"      vec3 b=blendFactor(DST_FACTOR,v,destColor,false);\n"
		"      switch (BLEND_EQ) {\n"
		"      case 0u: v.rgb=v.rgb*a+destColor.rgb*b; break;\n"
		"      case 1u: v.rgb=v.rgb*a-destColor.rgb*b; break;\n"
		"      case 2u: v.rgb=destColor.rgb*b-v.rgb*a; break;\n");
	shader_write(p, "      case 3u: v.rgb=min(v.rgb,destColor.rgb); break;\n"
		"      case 4u: v.rgb=max(v.rgb,destColor.rgb); break;\n"
		"      case 5u: v.rgb=abs(v.rgb-destColor.rgb); break;\n"
		"      }\n"
		"    }\n"
		"    if (BLEND==3u || BLEND==4u) v.a*=2.0;\n"
		"  }\n"
		"  float replacedAlpha=0.0;\n"
		"  switch (STENCIL_VALUE) {\n"
		"  case 0u: replacedAlpha=u_stencilReplaceValue; break;\n"
		"  case 2u: case 4u: replacedAlpha=1.0; break;\n"
		"  case 5u: case 7u: replacedAlpha=0.066667; break;\n"
		"  case 6u: case 8u: replacedAlpha=0.003922; break;\n"
		"  }\n");
	shader_write(p, "  fragColor0=STENCIL==0u ? v : vec4(v.rgb,replacedAlpha);\n");
	if (dualSource)
		shader_write(p, "  fragColor1=vec4(0.0,0.0,0.0,v.a);\n");
	shader_write(p, "  if (SIMULATE_LOGIC==1u) fragColor0.rgb=vec3(1.0);\n"
		"  if (SIMULATE_LOGIC==2u) fragColor0.rgb=vec3(1.0)-fragColor0.rgb;\n"
		"  if (COLOR_MASK || LOGIC!=3u) {\n"
		"    uint s=packUnorm4x8(fragColor0),d=packUnorm4x8(destColor);\n"
		"    uint rgb;\n"
		"    switch (LOGIC) {\n"
		"    case 0u: rgb=0u; break;\n"
		"    case 1u: rgb=s&d; break;\n"
		"    case 2u: rgb=s&~d; break;\n"
		"    case 3u: rgb=s; break;\n"
		"    case 4u: rgb=~s&d; break;\n"
		"    case 5u: rgb=d; break;\n"
		"    case 6u: rgb=s^d; break;\n"
		"    case 7u: rgb=s|d; break;\n");
	shader_write(p, "    case 8u: rgb=~(s|d); break;\n"
		"    case 9u: rgb=~(s^d); break;\n"
		"    case 10u: rgb=~d; break;\n"
		"    case 11u: rgb=s|~d; break;\n"
		"    case 12u: rgb=~s; break;\n"
		"    case 13u: rgb=~s|d; break;\n"
		"    case 14u: rgb=~(s&d); break;\n"
		"    default: rgb=0xFFFFFFu; break;\n"
		"    }\n"
		"    s=(rgb&0xFFFFFFu)|(s&0xFF000000u);\n"
		"    if (COLOR_MASK) {\n"
		"      if (STENCIL!=0u) s=(s&u_colorWriteMask)|(d&~u_colorWriteMask);\n"
		"      else s=(s&u_colorWriteMask&0xFFFFFFu)|(d&(~u_colorWriteMask|0xFF000000u));\n"
		"    }\n");
	shader_write(p, "    fragColor0=unpackUnorm4x8(s);\n"
		"  }\n"
		"  if (BLEND==7u) fragColor0=vec4(0.0,0.0,0.0,fragColor0.z);\n"
		"  highp float projZ=v_zw.x/v_zw.y;\n"
		"  if (MINMAX) {\n"
		"    float nearZ=floor(projZ*0.5+0.5)*2.0,farZ=floor(projZ*0.5)*2.0;\n"
		"    if (u_minZmaxZ.x>0.0 && nearZ<u_minZmaxZ.x) discard;\n"
		"    if (u_minZmaxZ.y<65535.0 && farZ>u_minZmaxZ.y) discard;\n"
		"  }\n");
	if (depth == 1)
		shader_write(p, "  if ((psp_spec_222 & 4u)!=0u) {\n"
						"    if (DEPTH_CLAMP) gl_FragDepth=clamp(floor(projZ),0.0,65535.0)/65535.0;\n"
						"    else gl_FragDepth=floor(gl_FragCoord.z*65535.0)/65535.0;\n"
						"  } else gl_FragDepth=clamp(projZ,0.0,65535.0)/65535.0;\n");
	else if (depth == 2)
		shader_write(p, "  gl_FragDepth=gl_FragCoord.z;\n");
	shader_write(p, "}\n");
}
