// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
// The temporal upscaler's request, jitter and motion vector matching
// (GPU/Common/TemporalUpscaler.h), without a renderer.
#include <cmath>
#include <cstring>

#include "GPU/Common/TemporalUpscaler.h"
#include "unittest/UnitTest.h"

namespace {
retro_hw_upscaler_request g_request;
bool g_requested;
retro_hw_upscaler_inputs g_inputs;
int g_inputCalls;

bool GetRequest(void *, retro_hw_upscaler_request *request) {
	if (g_requested)
		*request = g_request;
	return g_requested;
}

void SetInputs(void *, const retro_hw_upscaler_inputs *inputs) {
	g_inputs = *inputs;
	g_inputCalls++;
}

// A triangle on the PSP's screen, moved right by x.
MotionDrawDesc Triangle(const float *positions, float x, uint64_t signature) {
	MotionDrawDesc d{};
	d.positions = positions;
	d.stride = 3 * sizeof(float);
	d.vertexCount = 3;
	d.toScreen[0] = d.toScreen[5] = d.toScreen[10] = d.toScreen[15] = 1.0f;
	d.toScreen[12] = x;
	d.scaleX = 2.0f / 480.0f;
	d.scaleY = 2.0f / 272.0f;
	d.viewport[2] = 960.0f;
	d.viewport[3] = 544.0f;
	d.scissor[2] = 960;
	d.scissor[3] = 544;
	d.signature = signature;
	d.depth = MOTION_DEPTH_GEQUAL;
	return d;
}

// Where a position lands, in pixels of a 960x544 frame.
void ToPixels(const float m[16], const float *p, float *x, float *y) {
	const float cx = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12];
	const float cy = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13];
	const float cw = m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15];
	*x = (cx / cw * 0.5f + 0.5f) * 960.0f;
	*y = (cy / cw * 0.5f + 0.5f) * 544.0f;
}
}  // namespace

bool TestTemporalUpscaler() {
	TemporalUpscaler up;
	retro_hw_render_upscaler_interface iface{};
	iface.interface_version = RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION;
	iface.get_request = GetRequest;
	iface.set_inputs = SetInputs;
	g_request = {};
	g_request.output_width = 1920;
	g_request.output_height = 1088;
	g_request.render_width = 960;
	g_request.render_height = 540;
	g_request.min_render_width = 480;
	g_request.min_render_height = 270;
	g_request.max_render_width = 1920;
	g_request.max_render_height = 1088;
	g_requested = true;
	g_inputCalls = 0;

	// No interface, or a renderer that draws no vectors: no request is taken.
	EXPECT_EQ_INT(up.PollFactor(10), 0);
	up.SetInterface(&iface);
	EXPECT_EQ_INT(up.PollFactor(10), 0);
	up.SetSupported(true);
	// 960 wide is asked for: twice the PSP's 480.
	EXPECT_EQ_INT(up.PollFactor(10), 2);
	EXPECT_TRUE(up.Active());
	// A request no scale fits.
	g_request.min_render_width = 500;
	g_request.max_render_width = 900;
	EXPECT_EQ_INT(up.PollFactor(10), 0);
	g_request.min_render_width = 480;
	g_request.max_render_width = 1920;
	g_request.render_width = 1500;
	EXPECT_EQ_INT(up.PollFactor(10), 3);
	g_request.render_width = 960;
	EXPECT_EQ_INT(up.PollFactor(10), 2);

	const uint32_t fb = 0x04000000;
	const float first[9] = { 100, 100, 1000, 200, 100, 1000, 100, 200, 1000 };
	const float second[9] = { 100, 110, 1000, 200, 110, 1000, 100, 210, 1000 };
	MotionFrame frame;

	// A framebuffer not displayed yet, or at another scale, is not jittered or kept.
	up.BeginDraw(fb, false, 2);
	EXPECT_FALSE(up.Recording());
	up.BeginDraw(fb, true, 1);
	EXPECT_FALSE(up.Recording());
	EXPECT_FALSE(up.Resolve(fb, 2, 0, 0, 960, 544, &frame));

	// The first frame: nothing to match, everything stands still, history starts over.
	up.BeginDraw(fb, true, 2);
	EXPECT_TRUE(up.Recording());
	float jitterX, jitterY;
	up.Jitter(&jitterX, &jitterY);
	EXPECT_TRUE(fabsf(jitterX) <= 0.25f && fabsf(jitterY) <= 0.25f);
	up.Record(Triangle(first, 0.0f, 1));
	EXPECT_TRUE(up.Resolve(fb, 2, 0, 0, 960, 544, &frame));
	EXPECT_EQ_INT(frame.numDraws, 1);
	EXPECT_EQ_INT(frame.numVertices, 3);
	EXPECT_TRUE(frame.reset);
	EXPECT_TRUE(frame.depthInverted);
	EXPECT_APPROX_EQ_FLOAT(frame.jitterX, jitterX * 2.0f);
	EXPECT_APPROX_EQ_FLOAT(frame.jitterY, jitterY * 2.0f);
	EXPECT_APPROX_EQ_FLOAT(frame.scaleX, 480.0f);
	EXPECT_APPROX_EQ_FLOAT(frame.scaleY, 272.0f);
	float x, y, px, py;
	ToPixels(frame.draws[0].cur, first, &x, &y);
	ToPixels(frame.draws[0].prev, first, &px, &py);
	EXPECT_TRUE(px == x && py == y);
	// PSP (100, 100) at twice the size, moved by the jitter.
	EXPECT_TRUE(fabsf(x - (200.0f + frame.jitterX)) < 0.01f && fabsf(y - (200.0f + frame.jitterY)) < 0.01f);
	up.Submit(retro_hw_upscaler_image{}, retro_hw_upscaler_image{}, frame);
	EXPECT_EQ_INT(g_inputCalls, 1);
	EXPECT_TRUE((g_inputs.flags & RETRO_HW_UPSCALER_RESET) != 0);
	EXPECT_TRUE((g_inputs.flags & RETRO_HW_UPSCALER_DEPTH_INVERTED) != 0);

	// The next: the same draw 3 PSP pixels right by its matrix and 10 down by its
	// vertices, and one never seen. The jitter differs and is in neither vector.
	up.BeginDraw(fb, true, 2);
	float nextJitterX, nextJitterY;
	up.Jitter(&nextJitterX, &nextJitterY);
	EXPECT_TRUE(nextJitterX != jitterX || nextJitterY != jitterY);
	up.Record(Triangle(second, 3.0f, 1));
	up.Record(Triangle(first, 50.0f, 2));
	EXPECT_TRUE(up.Resolve(fb, 2, 0, 0, 960, 544, &frame));
	EXPECT_EQ_INT(frame.numDraws, 2);
	EXPECT_FALSE(frame.reset);
	ToPixels(frame.draws[0].cur, frame.positions, &x, &y);
	ToPixels(frame.draws[0].prev, frame.prevPositions, &px, &py);
	EXPECT_TRUE(fabsf((px - x) + 6.0f) < 0.01f && fabsf((py - y) + 20.0f) < 0.01f);
	ToPixels(frame.draws[1].cur, frame.positions + 12, &x, &y);
	ToPixels(frame.draws[1].prev, frame.prevPositions + 12, &px, &py);
	EXPECT_TRUE(fabsf(px - x) < 0.001f && fabsf(py - y) < 0.001f);

	// Shown again with nothing drawn: the same jitter, no motion.
	const float shownJitterX = frame.jitterX;
	EXPECT_TRUE(up.Resolve(fb, 2, 0, 0, 960, 544, &frame));
	EXPECT_EQ_INT(frame.numDraws, 0);
	EXPECT_APPROX_EQ_FLOAT(frame.jitterX, shownJitterX);

	// Two draws sent alike are matched in the order sent.
	up.BeginDraw(fb, true, 2);
	up.Record(Triangle(first, 0.0f, 7));
	up.Record(Triangle(first, 100.0f, 7));
	EXPECT_TRUE(up.Resolve(fb, 2, 0, 0, 960, 544, &frame));
	up.BeginDraw(fb, true, 2);
	up.Record(Triangle(first, 1.0f, 7));
	up.Record(Triangle(first, 102.0f, 7));
	EXPECT_TRUE(up.Resolve(fb, 2, 0, 0, 960, 544, &frame));
	EXPECT_EQ_INT(frame.numDraws, 2);
	ToPixels(frame.draws[0].cur, first, &x, &y);
	ToPixels(frame.draws[0].prev, first, &px, &py);
	EXPECT_TRUE(fabsf((px - x) + 2.0f) < 0.01f);
	ToPixels(frame.draws[1].cur, first, &x, &y);
	ToPixels(frame.draws[1].prev, first, &px, &py);
	EXPECT_TRUE(fabsf((px - x) + 4.0f) < 0.01f);

	// A reset starts the history over; a frame shown from an offset moves its scissor.
	up.Reset();
	up.BeginDraw(fb, true, 2);
	up.Record(Triangle(first, 0.0f, 7));
	EXPECT_TRUE(up.Resolve(fb, 2, 32, 0, 960, 544, &frame));
	EXPECT_TRUE(frame.reset);
	EXPECT_EQ_INT(frame.draws[0].scissor[2], 928);
	EXPECT_APPROX_EQ_FLOAT(frame.draws[0].viewport[0], -32.0f);

	// The request gone, frames are drawn as ever.
	g_requested = false;
	EXPECT_EQ_INT(up.PollFactor(10), 0);
	EXPECT_FALSE(up.BeginDraw(fb, true, 2));
	EXPECT_FALSE(up.Recording());
	up.SetInterface(nullptr);
	return true;
}
