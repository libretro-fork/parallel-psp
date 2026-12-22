#version 450
// From each pixel to where its surface was the frame before, in clip space
// units (half the viewport a unit): the jitter is in both and cancels.
layout(location = 0) in vec3 v_cur;
layout(location = 1) in vec3 v_prev;
layout(location = 0) out vec2 o_motion;

void main() {
	o_motion = v_prev.xy / v_prev.z - v_cur.xy / v_cur.z;
}
