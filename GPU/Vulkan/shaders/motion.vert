#version 450
// The temporal upscaler's motion vector pass (GPU/Common/TemporalUpscaler.h).
// A vertex is placed where the colour pass placed it, so the depth test
// against the depth that pass left finds the same surface; where it was the
// frame before goes to the fragment shader. Both matrices take a position to
// homogeneous clip space; a software-transformed vertex carries its w, which
// a hardware one (three floats) reads as 1.
layout(push_constant) uniform Matrices {
	mat4 cur;
	mat4 prev;
} u;
layout(location = 0) in vec4 a_cur;
layout(location = 1) in vec4 a_prev;
layout(location = 0) out vec3 v_cur;
layout(location = 1) out vec3 v_prev;

void main() {
	vec4 c = (u.cur * vec4(a_cur.xyz, 1.0)) * a_cur.w;
	vec4 p = (u.prev * vec4(a_prev.xyz, 1.0)) * a_prev.w;
	// Behind the eye either time, or further than anything moves in a frame
	// (a quarter of the screen): not the same thing, it stands still.
	if (c.w <= 0.0 || p.w <= 0.0 || any(greaterThan(abs(p.xy * c.w - c.xy * p.w), vec2(0.5 * c.w * p.w)))) {
		p = c;
	}
	v_cur = c.xyw;
	v_prev = p.xyw;
	gl_Position = c;
}
