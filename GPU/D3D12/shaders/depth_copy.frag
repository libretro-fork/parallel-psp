#version 450
#extension GL_EXT_samplerless_texture_functions : require
// Texel for texel: no sampler.
layout(set = 0, binding = 1) uniform texture2D t_depth;
layout(location = 0) flat in vec2 v_origin;

void main() {
	gl_FragDepth = texelFetch(t_depth, ivec2(gl_FragCoord.xy + v_origin), 0).x;
}
