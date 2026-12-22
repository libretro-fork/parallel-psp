#version 450
// The temporal upscaler's motion vector pass on Direct3D 12
// (GPU/D3D12/psp_d3d12_motion.h): the depth the displayed frame left, into
// an image as large as the picture, where Direct3D 12 cannot copy a part of
// a depth texture. One triangle over the target; zw is where the picture
// starts in the framebuffer, in pixels.
layout(location = 0) in vec4 a_pos;
layout(location = 0) flat out vec2 v_origin;

void main() {
	v_origin = a_pos.zw;
	gl_Position = vec4(a_pos.xy, 0.0, 1.0);
}
